#!/usr/bin/env python3
"""Summarize cache-line and page geometry in an ordered address trace."""

import argparse
import csv
import json
import sys
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Blocks:
    size: int
    intervals: list[tuple[int, int]] = field(default_factory=list)
    touches: int = 0
    crossing_accesses: int = 0
    transitions: int = 0
    previous_block: int | None = None

    def add(self, address: int, size: int) -> None:
        first = address // self.size
        last = (address + size - 1) // self.size
        self.intervals.append((first, last))
        self.touches += last - first + 1
        self.crossing_accesses += int(first != last)
        self.transitions += last - first
        if self.previous_block is not None and self.previous_block != first:
            self.transitions += 1
        self.previous_block = last

    def summary(self) -> dict[str, int]:
        distinct = 0
        last_counted = -1
        for first, last in sorted(self.intervals):
            first_new = max(first, last_counted + 1)
            if first_new <= last:
                distinct += last - first_new + 1
                last_counted = last
        return {
            "block_bytes": self.size,
            "unique_blocks": distinct,
            "block_touches": self.touches,
            "crossing_accesses": self.crossing_accesses,
            "block_transitions": self.transitions,
        }


def positive_bytes(value: str) -> int:
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("expected a positive byte count")
    return number


def summarize(stream, line_bytes: int, page_bytes: int) -> dict:
    reader = csv.reader(stream, strict=True)
    if next(reader, None) != ["address", "size", "operation"]:
        raise ValueError("expected the CSV header address,size,operation")

    lines = Blocks(line_bytes)
    pages = Blocks(page_bytes)
    totals = {"R": 0, "W": 0}
    accesses = 0
    for row in reader:
        try:
            address_text, size_text, operation = row
            base = 16 if address_text.lower().startswith("0x") else 10
            address = int(address_text, base)
            size = int(size_text)
        except ValueError as error:
            raise ValueError(f"line {reader.line_num}: invalid address or size") from error
        if address < 0 or size <= 0 or operation not in totals:
            raise ValueError(f"line {reader.line_num}: expected a nonnegative address, positive size and R or W")
        lines.add(address, size)
        pages.add(address, size)
        accesses += 1
        totals[operation] += size

    return {
        "scope": "ordered-address-trace",
        "accesses": accesses,
        "read_bytes": totals["R"],
        "written_bytes": totals["W"],
        "cache_lines": lines.summary(),
        "pages": pages.summary(),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache-line-bytes", required=True, type=positive_bytes)
    parser.add_argument("--page-bytes", required=True, type=positive_bytes)
    parser.add_argument("trace", help="CSV file or - for standard input")
    args = parser.parse_args()
    try:
        if args.trace == "-":
            result = summarize(sys.stdin, args.cache_line_bytes, args.page_bytes)
        else:
            with Path(args.trace).open(encoding="utf-8", newline="") as stream:
                result = summarize(stream, args.cache_line_bytes, args.page_bytes)
    except (OSError, ValueError, csv.Error) as error:
        parser.exit(1, f"{parser.prog}: {error}\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
