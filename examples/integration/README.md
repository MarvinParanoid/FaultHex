# Testing a FIX client with FaultHex

Two small applications and their tests: [go](go) uses QuickFIX/Go, [python](python)
uses asyncfix. Both use the scenarios in [scenarios](scenarios) and the
[helpers](../../helpers).

[Download or build FaultHex](../../docs/quickstart.md#1-get-the-program) first, and set
`FAULTHEX_BIN` to the absolute path of the program. The published Linux archive is
enough; you need no C++ compiler. These projects are not in the archive. Get those of
the same version:

```bash
git clone --branch v0.2.0-alpha.1 https://github.com/MarvinParanoid/FaultHex.git
cd FaultHex
```

Then, from that directory, with Go 1.23 or later:

```bash
(cd examples/integration/go && go test -count=1 ./...)
```

and with Python 3.11 or later:

```bash
python3 -m venv ~/faulthex-venv
~/faulthex-venv/bin/python -m pip install -r examples/integration/python/requirements.txt
(cd examples/integration/python && ~/faulthex-venv/bin/python -m pytest)
```

The parentheses keep the change of directory to that one line. `-count=1` makes
Go run the tests again: it keeps the result of a passing test and does not notice
a changed scenario file, which FaultHex reads, not the test.

`trader.go` and `trader.py` are the applications; they do not know FaultHex.
`trader_test.go` and `test_trader.py` are the examples to copy from. Every test
checks what the application booked, not only the broker's PASS: order state
after a fill, partial fills, a cancel and a reject, an order the scenario does
not accept, an application with its own fixed configuration, parallel tests.
`expect_test.go` and `test_expectations.py` test the application's own cancel.
After a partial fill FaultHex waits for it (`scenarios/partial-then-cancel-expected.json`),
and the test checks what the application booked: Canceled, 40 executed at 100.
With `scenarios/cancel-expected.json`, a missing cancel, a replace instead of it,
or a lost connection is told apart by its verdict and reason.

`book_test.go` and `test_broker_book.py` compare the application's order with the
broker's own book instead of with numbers worked out by hand: a replace between two
fills, two orders at once, a run that is expected to fail, and in Python a fill
reported twice. Both applications skip a report whose ExecID they have already
booked.

The `acceptance` files check what a failing test prints, also when the application
loses an execution, invents one, or keeps a replaced ClOrdID while the broker's
verdict is PASS.

`repeat_test.go` receives the same fill twice (`scenarios/duplicate-partial-fill.json`
here, not the file of that name in `examples/scenarios`):
the application books it once, by its ExecID. Run it with `DOUBLE_COUNT=1` to see an
application that books it twice fail the test while the broker's run passes; see
[Application replay](../../docs/application-replay.md).
