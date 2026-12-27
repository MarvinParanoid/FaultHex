# Testing a FIX client with FaultHex

Two small applications and their tests: [go](go) uses QuickFIX/Go, [python](python)
uses asyncfix. Both use the scenarios in [scenarios](scenarios) and the
[helpers](../../helpers).

```bash
export FAULTHEX_BIN=/path/to/faulthex

cd go && go test ./...

cd python && pip install -r requirements.txt && python -m pytest   # Python 3.11+
```

`trader.go` and `trader.py` are the applications; they do not know FaultHex.
`trader_test.go` and `test_trader.py` are the examples to copy from: order state
after a fill, partial fills, a cancel and a reject, an order the scenario does
not accept, an application with its own fixed configuration, parallel tests.
`expect_test.go` and `test_expectations.py` test the application's own cancel:
FaultHex waits for it (`scenarios/cancel-expected.json`), and a missing cancel,
a replace instead of it, or a lost connection is told apart by its verdict and
reason. The `acceptance` files check what a failing test prints.
