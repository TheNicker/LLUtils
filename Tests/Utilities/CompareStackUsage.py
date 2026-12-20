#!/usr/bin/env python3
"""Compare stack-watermark CSV output from the source-info and baseline benchmarks."""

import csv
import re
import statistics
import sys
from pathlib import Path


def read_metadata(path: Path) -> tuple[str, str, str, str]:
    with path.open(encoding="utf-8") as stream:
        first_line = stream.readline().strip()
    match = re.fullmatch(r"# mode=(\S+) compiler=(.*?) pointer_bytes=(\d+) stack_bytes=(\d+)", first_line)
    if match is None:
        raise ValueError(f"{path}: missing or invalid benchmark metadata")
    return match.groups()


def read_results(path: Path) -> dict[tuple[int, int], dict[str, int]]:
    with path.open(encoding="utf-8", newline="") as stream:
        rows = [line for line in stream if not line.startswith("#")]
    return {
        (int(row["frame_bytes"]), int(row["recursive_depth"])): {
            "median": int(row["median_high_water"]),
            "source_resolved": int(row["source_resolved"]),
        }
        for row in csv.DictReader(rows)
    }


def linear_slope(points: list[tuple[int, int]]) -> float:
    mean_x = statistics.fmean(x for x, _ in points)
    mean_y = statistics.fmean(y for _, y in points)
    denominator = sum((x - mean_x) ** 2 for x, _ in points)
    if denominator == 0:
        return 0.0
    return sum((x - mean_x) * (y - mean_y) for x, y in points) / denominator


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: CompareStackUsage.py baseline.csv source-info.csv", file=sys.stderr)
        return 2

    baseline = read_results(Path(sys.argv[1]))
    source_info = read_results(Path(sys.argv[2]))
    baseline_metadata = read_metadata(Path(sys.argv[1]))
    source_metadata = read_metadata(Path(sys.argv[2]))
    if baseline_metadata[0] != "without-source-info" or source_metadata[0] != "with-source-info":
        print("pass the without-source-info file first and the with-source-info file second", file=sys.stderr)
        return 1
    if baseline_metadata[1:] != source_metadata[1:]:
        print("benchmark outputs have different compiler, pointer-size, or stack-size metadata", file=sys.stderr)
        return 1
    if not baseline or baseline.keys() != source_info.keys():
        print("benchmark outputs have different or empty frame/depth matrices", file=sys.stderr)
        return 1

    if any(row["source_resolved"] != 0 for row in baseline.values()):
        print("baseline unexpectedly resolved source locations", file=sys.stderr)
        return 1
    if any(row["source_resolved"] != 1 for row in source_info.values()):
        print("source-info benchmark failed to resolve a source location", file=sys.stderr)
        return 1

    print("frame_bytes,depth,baseline_median,source_median,dwarf_increment")
    increments = []
    for key in sorted(baseline):
        base = baseline[key]["median"]
        enriched = source_info[key]["median"]
        increment = enriched - base
        increments.append(increment)
        print(f"{key[0]},{key[1]},{base},{enriched},{increment}")

    print(f"overall median DWARF increment: {statistics.median(increments):.0f} bytes")
    for frame_bytes in sorted({frame for frame, _ in baseline}):
        base_points = sorted((depth, row["median"]) for (frame, depth), row in baseline.items() if frame == frame_bytes)
        enriched_points = sorted(
            (depth, row["median"]) for (frame, depth), row in source_info.items() if frame == frame_bytes
        )
        delta_points = sorted(
            (depth, source_info[(frame, depth)]["median"] - baseline[(frame, depth)]["median"])
            for frame, depth in baseline
            if frame == frame_bytes
        )
        print(
            f"{frame_bytes}-byte frame slope: baseline={linear_slope(base_points):.1f}, "
            f"with-DWARF={linear_slope(enriched_points):.1f}, "
            f"DWARF-increment={linear_slope(delta_points):.1f} bytes per added frame"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
