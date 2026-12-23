#!/usr/bin/env python3
"""Compares two PerfReport files and reports a performance regression.

Docs/design/13-Testing.md section 13.8.4 job 4 runs this against the previous
nightly's artifact: a regression of more than 10% in CPU frame time, or in any
pass's GPU time, is worth an issue. The report it reads is what
`BasaltEditor --benchmark <frames> --benchmark-report <path>` writes, in the
`PerfReport` format of 10-Editor.md section 10.1.4.

Usage: python3 Tools/ci/compare_perf.py <baseline.json> <candidate.json> [--threshold 10]

Exit codes:
  0  no regression: every figure the two share is within the threshold
  1  a regression: printed as a table, one line per figure that grew too much
  2  the two files cannot be compared: either is not a PerfReport, or they were
     taken on different GPUs, at different sizes, or at different frame counts,
     and the numbers would not mean the same thing

A pass that only one of the two has is reported as missing rather than compared:
a pass that appeared or disappeared between two runs changes what the run does,
and quietly scoring it as "no change" would hide exactly the kind of change that
moves a number.
"""

import argparse
import json
import sys

# 13-Testing.md section 13.8.4's threshold, in percent.
DEFAULT_THRESHOLD = 10.0

# The CPU figures compared. P95 is the one section 13.9's target is written
# against; the mean moves with it in practice and catches a run that got slower
# across the board without pushing its tail out yet.
CPU_FIELDS = ("P95", "Mean")


def load_report(path):
    with open(path, "r", encoding="utf-8") as handle:
        report = json.load(handle)
    if not isinstance(report, dict) or report.get("Format") != "PerfReport":
        raise ValueError(f"{path} is not a PerfReport")
    return report


def compare_identical(baseline, candidate):
    """The two reports have to describe the same measurement, or the numbers are not
    the same measurement. Returns the reasons they cannot be compared."""
    problems = []
    if baseline.get("Gpu") != candidate.get("Gpu"):
        problems.append(f"different GPUs: {baseline.get('Gpu')!r} and {candidate.get('Gpu')!r}")
    if baseline.get("Size") != candidate.get("Size"):
        problems.append(f"different sizes: {baseline.get('Size')} and {candidate.get('Size')}")
    if baseline.get("Quality") != candidate.get("Quality"):
        problems.append(f"different quality: {baseline.get('Quality')!r} and {candidate.get('Quality')!r}")
    for key in ("Frames", "WarmupFrames"):
        if baseline.get(key) != candidate.get(key):
            problems.append(f"different {key}: {baseline.get(key)} and {candidate.get(key)}")
    return problems


def regression(before, after, threshold):
    """The percent `after` grew over `before`, or None when there is nothing to
    compare: a figure that was not measured, or was measured as zero, has no
    percentage -- a software renderer reports every pass as 0.0 and calling 0 to 0
    an improvement would be a lie either way."""
    if before is None or after is None:
        return None
    if before <= 0.0:
        return None
    return (after - before) / before * 100.0


def compare_reports(baseline, candidate, threshold):
    """Returns (regressions, notices). A regression is (name, before, after, percent);
    a notice is a line about something that changed shape rather than speed."""
    regressions = []
    notices = []

    cpuBefore = baseline.get("CpuFrameMs") or {}
    cpuAfter = candidate.get("CpuFrameMs") or {}
    for field in CPU_FIELDS:
        percent = regression(cpuBefore.get(field), cpuAfter.get(field), threshold)
        if percent is not None and percent > threshold:
            regressions.append((f"cpu {field}", cpuBefore[field], cpuAfter[field], percent))

    gpuBefore = baseline.get("GpuFrameMs") or {}
    gpuAfter = candidate.get("GpuFrameMs") or {}
    percent = regression(gpuBefore.get("P95"), gpuAfter.get("P95"), threshold)
    if percent is not None and percent > threshold:
        regressions.append(("gpu P95", gpuBefore["P95"], gpuAfter["P95"], percent))

    passesBefore = {entry["Name"]: entry.get("Mean") for entry in baseline.get("GpuPassMs") or []}
    passesAfter = {entry["Name"]: entry.get("Mean") for entry in candidate.get("GpuPassMs") or []}
    for name in passesBefore:
        if name not in passesAfter:
            notices.append(f"pass {name} is gone")
    for name in passesAfter:
        if name not in passesBefore:
            notices.append(f"pass {name} is new")
            continue
        percent = regression(passesBefore[name], passesAfter[name], threshold)
        if percent is not None and percent > threshold:
            regressions.append((f"pass {name}", passesBefore[name], passesAfter[name], percent))
        elif percent is None and (passesBefore[name] or 0.0) <= 0.0 and (passesAfter[name] or 0.0) > 0.0:
            # Nothing to compare it against: a device that reports no timer has every
            # pass at 0.0, and a pass that starts costing time on a device that used
            # to report nothing is worth a line rather than silence.
            notices.append(f"pass {name} went from 0.00 ms to {passesAfter[name]:.3f} ms")

    return regressions, notices


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("baseline", help="the PerfReport to compare against")
    parser.add_argument("candidate", help="the PerfReport just produced")
    parser.add_argument("--threshold", type=float, default=DEFAULT_THRESHOLD, help="percent that counts as a regression")
    arguments = parser.parse_args(argv)

    try:
        baseline = load_report(arguments.baseline)
        candidate = load_report(arguments.candidate)
    except (OSError, ValueError, json.JSONDecodeError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 2

    problems = compare_identical(baseline, candidate)
    if problems:
        for problem in problems:
            print(f"error: the two runs are not comparable: {problem}", file=sys.stderr)
        return 2

    regressions, notices = compare_reports(baseline, candidate, arguments.threshold)
    for notice in notices:
        print(f"note: {notice}")

    if not regressions:
        print(
            "OK: no figure grew by more than {:.1f}% (cpu P95 {:.2f} ms, gpu P95 {:.2f} ms)".format(
                arguments.threshold,
                (candidate.get("CpuFrameMs") or {}).get("P95", 0.0),
                (candidate.get("GpuFrameMs") or {}).get("P95", 0.0),
            )
        )
        return 0

    print(f"error: {len(regressions)} regression(s) over {arguments.threshold:.1f}%:", file=sys.stderr)
    for name, before, after, percent in regressions:
        print(f"  {name}: {before:.3f} ms -> {after:.3f} ms (+{percent:.1f}%)", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())