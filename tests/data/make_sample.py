#!/usr/bin/env python3
"""Generates sample.itch50, the small ITCH 5.0 capture used by CI.

The real test is a full trading day from emi.nasdaq.com, which is gigabytes
and cannot live in the repository. This file is the stand-in: a few hundred
messages in the same framing (2-byte big-endian length before each message)
covering every message type the parser decodes (S R H A F E C X D U), the
types it deliberately skips (P Q), and the awkward cases — executions that
empty an order, replaces of replaces, a mid-session halt, odd lots, and ids
that stay live at the close. itch_replay must exit 0 on it.

Deterministic on purpose: a fixed seed, so regenerating the file produces
identical bytes and an accidental regeneration never shows up as a diff.

Usage: python3 make_sample.py   (writes sample.itch50 next to itself)
"""

import pathlib
import random
import struct

OUT = pathlib.Path(__file__).with_name("sample.itch50")

STOCKS = [(1, b"AAPL"), (2, b"MSFT"), (3, b"ZVZZT")]  # (locate, ticker)

rng = random.Random(20191230)
frames = []
clock_ns = 9 * 3600 * 10**9  # pretend the day starts at 09:00


def emit(body: bytes) -> None:
    frames.append(struct.pack(">H", len(body)) + body)


def header(msg_type: bytes, locate: int) -> bytes:
    """type (1) | stock locate (2) | tracking number (2) | timestamp (6)"""
    global clock_ns
    clock_ns += rng.randint(1, 1_000_000)
    return msg_type + struct.pack(">HH", locate, 0) + clock_ns.to_bytes(6, "big")


def stock_field(ticker: bytes) -> bytes:
    return ticker.ljust(8)


def system_event(code: bytes) -> None:
    emit(header(b"S", 0) + code)


def trading_action(locate: int, ticker: bytes, state: bytes) -> None:
    emit(
        header(b"H", locate)
        + stock_field(ticker)
        + state
        + b" "       # reserved
        + b"    "    # reason
    )


def stock_directory(locate: int, ticker: bytes) -> None:
    emit(
        header(b"R", locate)
        + stock_field(ticker)
        + b"Q"                        # market category: Nasdaq Global Select
        + b"N"                        # financial status: normal
        + struct.pack(">I", 100)      # round lot size
        + b"N"                        # round lots only
        + b"C"                        # issue classification: common stock
        + b"Z "                       # issue subtype
        + b"P"                        # authenticity: production
        + b"N" + b" " + b"1" + b"N"   # short sale threshold, IPO, LULD tier, ETP
        + struct.pack(">I", 0)        # ETP leverage factor
        + b"N"                        # inverse indicator
    )


# Orders the book is currently holding: id -> remaining shares. The generator
# tracks them for the same reason Market does: every E/C/X/D/U it emits must
# name a live id, or the file would fail its own replay.
next_id = 1
live = {}
match_number = 1


def new_id() -> int:
    global next_id
    i = next_id
    next_id += 1
    return i


def add(locate: int, ticker: bytes, attributed: bool) -> int:
    oid = new_id()
    shares = rng.choice([7, 100, 200, 500, 1000])  # 7: an odd lot
    price = rng.randrange(1_000_000, 3_000_000, 100)  # $100 to $300
    side = rng.choice([b"B", b"S"])
    body = (
        header(b"F" if attributed else b"A", locate)
        + struct.pack(">Q", oid)
        + side
        + struct.pack(">I", shares)
        + stock_field(ticker)
        + struct.pack(">I", price)
    )
    if attributed:
        body += b"MPID"  # market participant id, only on 'F'
    emit(body)
    live[oid] = (locate, ticker, shares, price)
    return oid


def execute(oid: int, shares: int, with_price: bool) -> None:
    global match_number
    locate, ticker, remaining, price = live[oid]
    body = header(b"C" if with_price else b"E", locate) + struct.pack(
        ">QIQ", oid, shares, match_number
    )
    if with_price:
        body += b"Y" + struct.pack(">I", price - 100)  # printable, improved price
    emit(body)
    match_number += 1
    reduce(oid, shares)


def cancel(oid: int, shares: int) -> None:
    locate, _, _, _ = live[oid]
    emit(header(b"X", locate) + struct.pack(">QI", oid, shares))
    reduce(oid, shares)


def delete(oid: int) -> None:
    locate, _, _, _ = live[oid]
    emit(header(b"D", locate) + struct.pack(">Q", oid))
    del live[oid]


def replace(oid: int) -> int:
    locate, ticker, _, price = live[oid]
    new = new_id()
    shares = rng.choice([100, 300])
    price += rng.choice([-500, 500])
    emit(header(b"U", locate) + struct.pack(">QQII", oid, new, shares, price))
    del live[oid]
    live[new] = (locate, ticker, shares, price)
    return new


def reduce(oid: int, shares: int) -> None:
    locate, ticker, remaining, price = live[oid]
    if shares >= remaining:
        del live[oid]
    else:
        live[oid] = (locate, ticker, remaining - shares, price)


def trade(locate: int, ticker: bytes) -> None:
    """'P', a trade against hidden liquidity. The book must skip it."""
    global match_number
    emit(
        header(b"P", locate)
        + struct.pack(">Q", 0)  # order id 0: non-displayable orders have none
        + b"B"
        + struct.pack(">I", 100)
        + stock_field(ticker)
        + struct.pack(">I", 1_500_000)
        + struct.pack(">Q", match_number)
    )
    match_number += 1


def cross(locate: int, ticker: bytes) -> None:
    """'Q', the opening cross. The book must skip it too."""
    global match_number
    emit(
        header(b"Q", locate)
        + struct.pack(">Q", 50_000)  # shares: 8 bytes in this message, not 4
        + stock_field(ticker)
        + struct.pack(">I", 1_500_000)
        + struct.pack(">Q", match_number)
        + b"O"
    )
    match_number += 1


# --- The trading day ---

system_event(b"O")  # start of messages
for locate, ticker in STOCKS:
    stock_directory(locate, ticker)
for locate, ticker in STOCKS:
    trading_action(locate, ticker, b"T")
system_event(b"S")  # start of system hours

for locate, ticker in STOCKS:  # pre-open book building, then the opening cross
    for _ in range(5):
        add(locate, ticker, attributed=rng.random() < 0.2)
    cross(locate, ticker)
system_event(b"Q")  # start of market hours

for i in range(300):  # continuous trading
    if i == 150:  # a volatility halt and its resumption, mid-session
        trading_action(*STOCKS[2], b"H")
        trading_action(*STOCKS[2], b"T")
    locate, ticker = rng.choice(STOCKS)
    action = rng.random()
    if action < 0.35 or not live:
        add(locate, ticker, attributed=rng.random() < 0.2)
    else:
        oid = rng.choice(sorted(live))
        remaining = live[oid][2]
        if action < 0.50:
            execute(oid, remaining, with_price=False)  # full fill, order gone
        elif action < 0.60:
            execute(oid, max(1, remaining // 2), with_price=rng.random() < 0.3)
        elif action < 0.70 and remaining > 1:
            cancel(oid, rng.randrange(1, remaining))  # partial cancel
        elif action < 0.85:
            delete(oid)
        else:
            replace(replace(oid)) if action < 0.90 else replace(oid)
    if rng.random() < 0.05:
        trade(locate, ticker)

system_event(b"M")  # end of market hours. Some orders stay live past the
system_event(b"E")  # close, as they do in real captures; replay must not
system_event(b"C")  # require an empty book at end of file.

OUT.write_bytes(b"".join(frames))
print(f"{OUT.name}: {len(frames)} messages, {OUT.stat().st_size} bytes, "
      f"{len(live)} orders live at close")
