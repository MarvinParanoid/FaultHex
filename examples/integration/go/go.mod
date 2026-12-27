module example.com/trader

go 1.23

require (
	github.com/MarvinParanoid/FaultHex/helpers/go v0.0.0
	github.com/quickfixgo/enum v0.1.0
	github.com/quickfixgo/field v0.1.0
	github.com/quickfixgo/fix44 v0.1.0
	github.com/quickfixgo/quickfix v0.9.13
	github.com/shopspring/decimal v1.4.0
)

require (
	github.com/pires/go-proxyproto v0.7.0 // indirect
	github.com/pkg/errors v0.9.1 // indirect
	github.com/quagmt/udecimal v1.8.0 // indirect
	github.com/quickfixgo/tag v0.1.0 // indirect
	golang.org/x/net v0.24.0 // indirect
)

// In your project, copy faulthex.go instead.
replace github.com/MarvinParanoid/FaultHex/helpers/go => ../../../helpers/go
