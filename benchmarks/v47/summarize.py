#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Recompute only from validated, hash-bound fresh-process rows and fixture sizes."""

import csv
import json
import pathlib
import statistics
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent


def rows(path):
    return list(csv.DictReader(open(path)))


def csvwrite(path, data):
    with open(path, "w") as f:
        w = csv.DictWriter(f, fieldnames=list(data[0]))
        w.writeheader()
        w.writerows(data)


def main():
    subprocess.run([sys.executable, str(ROOT / "harness/run.py"), "validate"], cwd=ROOT, check=True)
    manifest = json.load(open(ROOT / "timing-manifest.json"))
    semantic = json.load(open(ROOT / "semantic-report.json"))
    assert semantic["result"] == "PASS"
    combined = []
    grouped = {}
    memories = []
    for r in manifest:
        # Always aggregate the validated CSV itself, never a cached manifest copy.
        csv_rows = rows(ROOT / (r["output_prefix"] + "-summary.csv"))
        assert len(csv_rows) == 1
        obs = dict(csv_rows[0])
        assert obs == r["observed"]
        obs.update(
            case=r["recipe"]["case"],
            repetition=r["repetition"],
            ordinal=r["ordinal"],
            output_prefix=r["output_prefix"],
        )
        combined.append(obs)
        key = (obs["case"], int(obs["timestamped"]), obs["backend"])
        grouped.setdefault(key, []).append(obs)
        for m in rows(ROOT / (r["output_prefix"] + "-memory.csv")):
            memories.append(
                dict(
                    case=obs["case"],
                    timestamped=obs["timestamped"],
                    backend=obs["backend"],
                    repetition=obs["repetition"],
                    **m,
                )
            )
    csvwrite(ROOT / "raw-runs.csv", combined)
    csvwrite(ROOT / "raw-memory.csv", memories)
    summary = []
    phases = [
        "create_ns",
        "seed_ns",
        "ingest_ns",
        "serialize_ns",
        "required_reset_ns",
        "compatibility_reset_ns",
        "output_free_ns",
        "destroy_ns",
    ]
    for (case, ts, backend), runs in grouped.items():
        assert len(runs) == 7
        ordered = sorted(runs, key=lambda r: int(r["combined_ns"]))
        representative = ordered[3]
        size_rows = [
            f
            for f in semantic["files"]
            if f["case"] == case and f["timestamped"] == ts and f["backend"] == backend
        ]
        memory = rows(ROOT / (representative["output_prefix"] + "-memory.csv"))
        initial = memory[0]
        end = memory[-2]
        assert end["stage"] == "after_reset_output_free"
        before = max(
            (m for m in memory if m["stage"] == "before_serialize"),
            key=lambda m: int(m["rss_bytes"]),
        )
        with_output = max(
            (m for m in memory if m["stage"] == "after_serialize_with_output"),
            key=lambda m: int(m["rss_bytes"]),
        )
        reset_with_output = max(
            (m for m in memory if m["stage"] == "after_required_reset_with_output"),
            key=lambda m: int(m["rss_bytes"]),
        )
        s = dict(
            case=case,
            timestamped=ts,
            backend=backend,
            repetitions=7,
            samples=100000,
            flushes=int(representative["flushes"]),
            combined_median_ns=statistics.median(int(r["combined_ns"]) for r in runs),
            combined_min_ns=min(int(r["combined_ns"]) for r in runs),
            combined_max_ns=max(int(r["combined_ns"]) for r in runs),
        )
        s.update(
            {
                p.replace("_ns", "_median_ns"): statistics.median(int(r[p]) for r in runs)
                for p in phases
            }
        )
        s["required_reset_mean_per_export_median_ns"] = statistics.median(
            int(r["required_reset_ns"]) / int(r["flushes"]) for r in runs
        )
        s.update(
            protobuf_bytes=sum(f["protobuf_bytes"] for f in size_rows),
            compressed_bytes=int(representative["compressed_bytes"]),
            memory_representative_repetition=int(representative["repetition"]),
            max_checkpoint_reported_postexec_peak_rss_bytes=max(
                int(m["lifetime_peak_rss_bytes"]) for m in memory
            ),
        )
        for name, m in [
            ("initial", initial),
            ("largest_before_serialize", before),
            ("largest_after_serialize_with_output", with_output),
            ("largest_after_required_reset_with_output", reset_with_output),
            ("final_after_reset_output_free", end),
            ("after_destroy", memory[-1]),
        ]:
            for metric in [
                "rss_bytes",
                "pss_bytes",
                "private_resident_bytes",
                "lifetime_peak_rss_bytes",
            ]:
                s[name + "_" + metric] = int(m[metric])
        summary.append(s)
    summary.sort(key=lambda r: (r["case"], r["timestamped"], r["backend"]))
    csvwrite(ROOT / "summary.csv", summary)
    lookup = {(s["case"], s["timestamped"], s["backend"]): s for s in summary}
    comparisons = []
    for case, ts in sorted({(s["case"], s["timestamped"]) for s in summary}):
        c = lookup[case, ts, "c"]
        rust = lookup[case, ts, "v47"]
        comparisons.append(
            dict(
                case=case,
                timestamped=ts,
                c_ms=c["combined_median_ns"] / 1e6,
                v47_ms=rust["combined_median_ns"] / 1e6,
                v47_over_c=rust["combined_median_ns"] / c["combined_median_ns"],
                c_over_v47=c["combined_median_ns"] / rust["combined_median_ns"],
            )
        )
    csvwrite(ROOT / "comparisons.csv", comparisons)
    result = dict(
        result="PASS",
        gate_runs=28,
        timing_runs=len(manifest),
        fixture_count=semantic["fixture_count"],
        fixture_groups=semantic["groups"],
        repetitions=7,
        summary=summary,
        comparisons=comparisons,
        combined_definition="Per-run sum(create, required seed/reseed, ingest, serialize including output collection and Rust native rotation, C required reset, output_free, destroy). Median of those 7 per-run sums. Excludes process startup, CSV/log writes, snapshots, fixture writes.",
        memory_definition="Same-checkpoint /proc/self/smaps_rollup RSS/PSS/Private_Clean+Private_Dirty. Peak is kernel /proc/self/status VmHWM for the post-exec address space, not phase-local. Summary peak is the maximum reported value over checkpoints; kernel RSS/HWM counters are approximate. Launcher-inclusive getrusage ru_maxrss remains diagnostic-only. Summary selects exact snapshots from the median-combined-cost repetition separately for each backend/case. Full exact snapshots for all repetitions in raw-memory.csv.",
        allocator_metrics={
            "c": "N/A: uninstrumented primary run",
            "v47": "N/A: opaque allocator unsupported",
        },
        all_per_run_combined_ns={
            f"{case}-t{ts}-{b}": [int(r["combined_ns"]) for r in runs]
            for (case, ts, b), runs in grouped.items()
        },
    )
    (ROOT / "summary.json").write_text(json.dumps(result, indent=2) + "\n")
    print(
        "PASS summary 28 groups, 196 per-run combined costs, 28 full-size gate runs; phase medians and exact memory snapshots retained"
    )
    for c in comparisons:
        print(
            f"{c['case']:24} t{c['timestamped']} c={c['c_ms']:8.3f}ms v47={c['v47_ms']:8.3f}ms v47/c={c['v47_over_c']:.2f}"
        )


if __name__ == "__main__":
    main()
