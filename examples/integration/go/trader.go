// Package trader is the application under test: a small FIX 4.4 initiator on
// QuickFIX/Go that sends orders and keeps their state. It knows nothing about
// FaultHex.
package trader

import (
	"errors"
	"io"
	"sync"
	"time"

	"github.com/quickfixgo/enum"
	"github.com/quickfixgo/field"
	"github.com/quickfixgo/fix44/executionreport"
	"github.com/quickfixgo/fix44/newordersingle"
	"github.com/quickfixgo/fix44/ordercancelreplacerequest"
	"github.com/quickfixgo/fix44/ordercancelrequest"
	"github.com/quickfixgo/quickfix"
	"github.com/shopspring/decimal"
)

// Order is what the application believes about one of its orders.
type Order struct {
	Status  enum.OrdStatus
	Filled  decimal.Decimal // the sum of its executions
	Cost    decimal.Decimal // the sum of quantity times price
	Trades  []Trade         // its executions
	ClOrdID string          // the one in force: a cancel's or replace's from its acceptance on
	Text    string
}

// Trade is one execution.
type Trade struct {
	ClOrdID    string
	Qty, Price decimal.Decimal
}

// AvgPx is the average price of the executions, 0 without any.
func (o Order) AvgPx() decimal.Decimal {
	if o.Filled.IsZero() {
		return decimal.Zero
	}
	return o.Cost.DivRound(o.Filled, 6)
}

// Done says whether nothing more can happen to the order.
func (o Order) Done() bool {
	switch o.Status {
	case enum.OrdStatus_FILLED, enum.OrdStatus_CANCELED, enum.OrdStatus_REJECTED:
		return true
	}
	return false
}

// Trader implements quickfix.Application.
type Trader struct {
	initiator *quickfix.Initiator
	session   quickfix.SessionID
	loggedOn  chan struct{}
	once      sync.Once

	mu      sync.Mutex
	orders  map[string]Order
	aliases map[string]string // the ClOrdID of a cancel or replace -> the order's own
	booked  map[string]bool   // the ExecIDs of the reports already booked
	changed chan struct{}     // closed and replaced at every change

	bookRepeats bool // see BookRepeatedReports
}

// Connect starts the session the QuickFIX settings describe and waits for its Logon.
func Connect(settings io.Reader, timeout time.Duration) (*Trader, error) {
	t := newTrader()
	return t.connect(t, settings, timeout)
}

func newTrader() *Trader {
	return &Trader{loggedOn: make(chan struct{}), orders: map[string]Order{}, aliases: map[string]string{},
		booked: map[string]bool{}, changed: make(chan struct{})}
}

func (t *Trader) connect(app quickfix.Application, settings io.Reader, timeout time.Duration) (*Trader, error) {
	parsed, err := quickfix.ParseSettings(settings)
	if err != nil {
		return nil, err
	}
	t.initiator, err = quickfix.NewInitiator(app, quickfix.NewMemoryStoreFactory(), parsed, quickfix.NewNullLogFactory())
	if err != nil {
		return nil, err
	}
	if err := t.initiator.Start(); err != nil {
		return nil, err
	}
	select {
	case <-t.loggedOn:
		return t, nil
	case <-time.After(timeout):
		t.initiator.Stop()
		return nil, errors.New("no Logon")
	}
}

// BookRepeatedReports turns off the ExecID check in FromApp: a report that
// arrives twice is then booked twice. This is a deliberate defect, for the
// demonstration in repeat_test.go.
func (t *Trader) BookRepeatedReports() {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.bookRepeats = true
}

// Close logs out.
func (t *Trader) Close() { t.initiator.Stop() }

// Buy sends a market order.
func (t *Trader) Buy(id, symbol string, quantity decimal.Decimal) error {
	m := newordersingle.New(field.NewClOrdID(id), field.NewSide(enum.Side_BUY),
		field.NewTransactTime(time.Now().UTC()), field.NewOrdType(enum.OrdType_MARKET))
	m.SetSymbol(symbol)
	m.SetOrderQty(quantity, -quantity.Exponent())
	return quickfix.SendToTarget(m, t.session)
}

// Cancel asks the broker to cancel the rest of a buy order. The reports that
// answer it carry the new id; the order stays under its own.
func (t *Trader) Cancel(orig, id, symbol string, quantity decimal.Decimal) error {
	t.alias(id, orig)
	m := ordercancelrequest.New(field.NewOrigClOrdID(orig), field.NewClOrdID(id), field.NewSide(enum.Side_BUY),
		field.NewTransactTime(time.Now().UTC()))
	m.SetSymbol(symbol)
	m.SetOrderQty(quantity, -quantity.Exponent())
	return quickfix.SendToTarget(m, t.session)
}

func (t *Trader) alias(id, orig string) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if own, ok := t.aliases[orig]; ok {
		orig = own
	}
	t.aliases[id] = orig
}

// Replace asks the broker to change the quantity of a market order.
func (t *Trader) Replace(orig, id, symbol string, quantity decimal.Decimal) error {
	t.alias(id, orig)
	m := ordercancelreplacerequest.New(field.NewOrigClOrdID(orig), field.NewClOrdID(id), field.NewSide(enum.Side_BUY),
		field.NewTransactTime(time.Now().UTC()), field.NewOrdType(enum.OrdType_MARKET))
	m.SetHandlInst(enum.HandlInst_AUTOMATED_EXECUTION_ORDER_PRIVATE_NO_BROKER_INTERVENTION)
	m.SetSymbol(symbol)
	m.SetOrderQty(quantity, -quantity.Exponent())
	return quickfix.SendToTarget(m, t.session)
}

// WaitStatus returns the order once it has the status, or as it is after the timeout.
func (t *Trader) WaitStatus(id string, status enum.OrdStatus, timeout time.Duration) Order {
	deadline := time.After(timeout)
	for {
		t.mu.Lock()
		order, changed := t.orders[id], t.changed
		t.mu.Unlock()
		if order.Status == status {
			return order
		}
		select {
		case <-changed:
		case <-deadline:
			return order
		}
	}
}

// WaitDone returns the order once it is done, or as it is after the timeout.
func (t *Trader) WaitDone(id string, timeout time.Duration) Order {
	deadline := time.After(timeout)
	for {
		t.mu.Lock()
		order, changed := t.orders[id], t.changed
		t.mu.Unlock()
		if order.Done() {
			return order
		}
		select {
		case <-changed:
		case <-deadline:
			return order
		}
	}
}

// FromApp books an ExecutionReport.
func (t *Trader) FromApp(m *quickfix.Message, _ quickfix.SessionID) quickfix.MessageRejectError {
	if !m.IsMsgTypeOf(string(enum.MsgType_EXECUTION_REPORT)) {
		return quickfix.UnsupportedMessageType()
	}
	report := executionreport.FromMessage(m)
	id, err := report.GetClOrdID()
	if err != nil {
		return err
	}
	status, err := report.GetOrdStatus()
	if err != nil {
		return err
	}
	kind, err := report.GetExecType()
	if err != nil {
		return err
	}
	execID, err := report.GetExecID()
	if err != nil {
		return err
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	// ExecID names the report. One that arrives again is not a new execution
	// or a new status: it was booked the first time.
	if t.booked[execID] && !t.bookRepeats {
		return nil
	}
	t.booked[execID] = true
	own := id
	if first, ok := t.aliases[id]; ok {
		own = first
	}
	order := t.orders[own]
	if kind == enum.ExecType_TRADE {
		quantity, err := report.GetLastQty()
		if err != nil {
			return err
		}
		price, err := report.GetLastPx()
		if err != nil {
			return err
		}
		order.Filled = order.Filled.Add(quantity)
		order.Cost = order.Cost.Add(quantity.Mul(price))
		order.Trades = append(order.Trades, Trade{id, quantity, price})
	}
	if kind != enum.ExecType_PENDING_CANCEL && kind != enum.ExecType_PENDING_REPLACE {
		order.ClOrdID = id
	}
	order.Status = status
	if report.HasText() {
		order.Text, _ = report.GetText()
	}
	t.orders[own] = order
	close(t.changed)
	t.changed = make(chan struct{})
	return nil
}

func (t *Trader) OnCreate(id quickfix.SessionID)                    { t.session = id }
func (t *Trader) OnLogon(quickfix.SessionID)                        { t.once.Do(func() { close(t.loggedOn) }) }
func (t *Trader) OnLogout(quickfix.SessionID)                       {}
func (t *Trader) ToAdmin(*quickfix.Message, quickfix.SessionID)     {}
func (t *Trader) ToApp(*quickfix.Message, quickfix.SessionID) error { return nil }
func (t *Trader) FromAdmin(*quickfix.Message, quickfix.SessionID) quickfix.MessageRejectError {
	return nil
}
