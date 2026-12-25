#!/usr/bin/env python3
"""Independent oracle for the scenario profile's AvgPx (M1.1, F-M10).

Writes tests/data/avg6_vectors.txt. Exact rational arithmetic (fractions),
no floating point and no reuse of the C++ algorithm: AvgPx at 6 decimals is
the exact weighted mean sum(qty*px)/sum(qty), rounded half up.

Run by hand when the vectors change; CTest only reads the generated file:
    python3 -I tests/tools/avg6_oracle.py > tests/data/avg6_vectors.txt
Each line: fills as qty@px separated by spaces, '=>', then the AvgPx with six
decimals, or 'overflow' when a value leaves the profile's int64 range.
"""
from decimal import Decimal
from fractions import Fraction
import math

INT64_MAX = 2**63 - 1
MAX_QTY = 10**12

VECTORS = [
    # Mandatory vectors of the contract.
    [(40, "100.00"), (60, "101.00")],          # 100.600000 (S03)
    [(1, "100.00"), (1, "100.01")],            # 100.005000
    [(1, "100.00"), (2, "101.00")],            # 100.666667: rounds up
    [(2, "100.00"), (1, "101.00")],            # 100.333333: rounds down
    # Order independence.
    [(60, "101.00"), (40, "100.00")],
    [(2, "101.00"), (1, "100.00")],
    # Exact halves at the seventh decimal: half up.
    [(19999, "1.00"), (1, "1.01")],            # 1.0000005 -> 1.000001
    [(1, "1.01"), (19999, "1.00")],
    # Carry through every digit into the integral part.
    [(19999, "2.00"), (1, "1.99")],            # 1.9999995 -> 2.000000
    # Several partials.
    [(3, "0.01"), (5, "0.02"), (8, "0.03")],
    [(10, "99.99"), (20, "100.01"), (30, "100.02")],
    [(7, "10.00"), (11, "10.01"), (13, "10.03")],
    [(3, "33.33"), (3, "33.34"), (3, "33.33")],
    [(1, "0.01"), (7, "0.02")],
    [(1, "0.01"), (63, "0.02")],               # 0.01984375 -> 0.019844
    # Minimum and maximum values.
    [(1, "0.01")],
    [(MAX_QTY, "0.01")],
    [(MAX_QTY - 1, "0.01"), (1, "0.02")],
    [(MAX_QTY, "92233.72")],                    # notional just inside int64
    # Out of range.
    [(MAX_QTY, "92233.73")],                    # notional overflow
    [(MAX_QTY, "0.01"), (1, "0.01")],           # cumulative qty above 10^12
    [(1, "9223372036854.77")],                  # largest price whose 6-decimal value fits
    [(1, "9223372036854.78")],                  # overflow at the 6-decimal conversion
    [(1, "92233720368547.75")],                 # notional fits, 6-decimal value does not
]


def cents(px: str) -> int:
    value = Decimal(px) * 100
    assert value == value.to_integral_value()
    return int(value)


def avg6(fills):
    qty = sum(q for q, _ in fills)
    if qty > MAX_QTY:
        return "overflow"
    notional = 0
    for q, p in fills:
        notional += q * cents(p)
        if notional > INT64_MAX:
            return "overflow"
    exact = Fraction(notional, qty * 100)          # price units
    micro = math.floor(exact * 10**6 + Fraction(1, 2))
    if micro > INT64_MAX:
        return "overflow"
    return f"{micro // 10**6}.{micro % 10**6:06d}"


def main():
    for fills in VECTORS:
        print(" ".join(f"{q}@{p}" for q, p in fills), "=>", avg6(fills))


if __name__ == "__main__":
    main()
