#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Unprofiled Linux C/v47 comparison with a full-size semantic gate."""

import argparse
import csv
import datetime
import hashlib
import itertools
import json
import os
import pathlib
import platform
import random
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parent.parent
BACKENDS = ["c", "v47"]
CASES = [
    dict(
        case=name,
        workload=workload,
        depth=depth,
        preinterned=pre,
        timestamped=ts,
        samples=100000,
        flush_every=1000,
    )
    for name, workload, depth, pre in [
        ("shared16", "repeated", 16, 0),
        ("shared256", "repeated", 256, 0),
        ("unique16", "unique", 16, 0),
        ("unique256", "unique", 256, 0),
        ("labels", "labels", 16, 0),
        ("churn", "churn", 16, 0),
        ("shared256_preinterned", "repeated", 256, 1),
    ]
    for ts in [0, 1]
]
SEED = 1645547
CPU = 2
V47_SHA256 = "6a2c4c96993a29d6d4ef5cfb1c80715e32691a3441b8679936feaefd9b40d098"


def validate_inputs():
    config = json.loads((ROOT / "run-config.json").read_text())
    assert (
        config["v47_sha256"]
        == V47_SHA256
        == digest(ROOT / "libdatadog-x86_64-unknown-linux-gnu.tar.gz")
    )
    for name, expected in config["input_sha256"].items():
        assert digest(ROOT / name) == expected, ("input hash mismatch", name)
    assert config["binary_sha256"] == {b: digest(ROOT / "bin" / b) for b in BACKENDS}
    return config


def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def readcsv(path):
    return list(csv.DictReader(open(path)))


def validate(row):
    c = row["recipe"]
    prefix = ROOT / row["output_prefix"]
    build_hashes = {
        parts[1]: parts[0]
        for line in (ROOT / "logs/binary-header-sha256.txt").read_text().splitlines()
        if len(parts := line.split()) == 2
    }
    binary = "bin/" + row["backend"]
    assert row["binary_sha256"] == digest(ROOT / binary) == build_hashes[binary], (
        "binary/build hash mismatch",
        row["output_prefix"],
    )
    command = ["taskset", "-c", str(CPU), binary, "--output", row["output_prefix"]]
    for key in ["workload", "depth", "preinterned", "timestamped", "samples", "flush_every"]:
        command += ["--" + key.replace("_", "-"), str(c[key])]
    if row["output_prefix"].startswith("gate/"):
        command += ["--fixture", "fixtures/" + pathlib.Path(row["output_prefix"]).name]
    assert row["command"] == command, ("command/recipe/affinity mismatch", row["output_prefix"])
    data = readcsv(str(prefix) + "-summary.csv")
    assert len(data) == 1
    obs = data[0]
    for key in ["workload", "depth", "preinterned", "timestamped", "samples"]:
        assert str(c[key]) == obs[key], ("requested/observed recipe mismatch", key, c, obs)
    assert obs["backend"] == row["backend"] and obs["allocator_instrumented"] == "0"
    cycles = (
        (c["samples"] + c["flush_every"] - 1) // c["flush_every"] if c["workload"] == "churn" else 1
    )
    assert int(obs["flushes"]) == cycles
    stages = readcsv(str(prefix) + "-stages.csv")
    phase_names = [
        "create",
        "seed",
        "ingest",
        "serialize",
        "required_reset",
        "output_free",
        "destroy",
    ]
    assert len(stages) == 2 + cycles * 5
    expected = [(0, "create", 0)]
    for cycle in range(cycles):
        n = (
            min(c["flush_every"], c["samples"] - cycle * c["flush_every"])
            if c["workload"] == "churn"
            else c["samples"]
        )
        expected += [(cycle, p, n) for p in phase_names[1:-1]]
    expected += [(cycles, "destroy", 0)]
    assert [(int(s["cycle"]), s["phase"], int(s["samples"])) for s in stages] == expected
    assert int(obs["combined_ns"]) == sum(int(s["ns"]) for s in stages)
    mapping = {
        "create": "create_ns",
        "seed": "seed_ns",
        "ingest": "ingest_ns",
        "serialize": "serialize_ns",
        "required_reset": "required_reset_ns",
        "output_free": "output_free_ns",
        "destroy": "destroy_ns",
    }
    for phase, key in mapping.items():
        assert int(obs[key]) == sum(int(s["ns"]) for s in stages if s["phase"] == phase)
    if row["backend"] == "v47":
        assert int(obs["required_reset_ns"]) == 0
    assert obs["compatibility_reset_ns"] == "0"
    memory = readcsv(str(prefix) + "-memory.csv")
    assert len(memory) == 2 + cycles * 5
    memory_expected = [(0, "initial", 0)]
    for cycle in range(cycles):
        n = (
            min(c["flush_every"], c["samples"] - cycle * c["flush_every"])
            if c["workload"] == "churn"
            else c["samples"]
        )
        memory_expected += [
            (cycle, p, n)
            for p in [
                "after_seed",
                "before_serialize",
                "after_serialize_with_output",
                "after_required_reset_with_output",
                "after_reset_output_free",
            ]
        ]
    memory_expected += [(cycles, "after_destroy", 0)]
    assert [(int(m["cycle"]), m["stage"], int(m["samples"])) for m in memory] == memory_expected
    for m in memory:
        assert all(
            int(m[k]) > 0
            for k in [
                "rss_bytes",
                "pss_bytes",
                "private_resident_bytes",
                "lifetime_peak_rss_bytes",
                "launcher_inclusive_ru_maxrss_bytes",
            ]
        )
    assert sum(int(s["compressed_bytes"]) for s in stages if s["phase"] == "serialize") == int(
        obs["compressed_bytes"]
    )
    if "observed" in row:
        assert row["observed"] == obs, (
            "stored observation differs from validated CSV",
            row["output_prefix"],
        )
    row["observed"] = obs
    row["files_sha256"] = {
        str(prefix.relative_to(ROOT)) + suffix: digest(str(prefix) + suffix)
        for suffix in ["-summary.csv", "-stages.csv", "-memory.csv", ".log"]
    }
    return row


def certify_semantics(write=False):
    report = json.load(open(ROOT / "semantic-report.json"))
    assert report["result"] == "PASS"
    gate = json.load(open(ROOT / "gate-manifest.json"))
    desired = schedule("gate")
    assert len(gate) == len(desired) == len(CASES) * len(BACKENDS)
    files = {f["file"]: f for f in report["files"]}
    assert len(files) == len(report["files"])
    expected = set()
    for row, (rep, c, b) in zip(gate, desired):
        assert (
            row["recipe"] == c
            and row["backend"] == b
            and row["repetition"] == rep
            and row["exit_status"] == 0
        )
        old = row["files_sha256"].copy()
        validate(row)
        assert old == row["files_sha256"]
        cycles = int(row["observed"]["flushes"])
        size = 0
        for cycle in range(cycles):
            path = (
                "fixtures/" + pathlib.Path(row["output_prefix"]).name + "-" + str(cycle) + ".pprof"
            )
            expected.add(path)
            f = files[path]
            count = (
                min(c["flush_every"], c["samples"] - cycle * c["flush_every"])
                if c["workload"] == "churn"
                else c["samples"]
            )
            assert (
                f["case"] == c["case"]
                and f["timestamped"] == c["timestamped"]
                and f["backend"] == b
                and f["cycle"] == cycle
                and f["input_records"] == count
            )
            assert (
                f["sha256"] == digest(ROOT / path)
                and f["compressed_bytes"] == (ROOT / path).stat().st_size
            )
            size += f["compressed_bytes"]
        assert size == int(row["observed"]["compressed_bytes"])
    assert (
        expected
        == set(files)
        == {str(p.relative_to(ROOT)) for p in (ROOT / "fixtures").glob("*.pprof")}
    )
    assert report["fixture_count"] == len(expected) == 424 and report["groups"] == 212
    certificate = dict(
        result="PASS",
        config_sha256=digest(ROOT / "run-config.json"),
        gate_manifest_sha256=digest(ROOT / "gate-manifest.json"),
        gate_schedule_sha256=digest(ROOT / "gate-schedule.json"),
        semantic_report_sha256=digest(ROOT / "semantic-report.json"),
        normalizer_sha256=digest(ROOT / "harness/check.py"),
        backend_binary_sha256={b: digest(ROOT / "bin" / b) for b in BACKENDS},
        fixture_count=len(expected),
    )
    if write:
        (ROOT / "semantic-certificate.json").write_text(json.dumps(certificate, indent=2) + "\n")
    else:
        assert json.load(open(ROOT / "semantic-certificate.json")) == certificate, (
            "semantic certificate binding changed"
        )
    return certificate


def schedule(mode):
    if mode == "gate":
        return [
            (0, c, b)
            for i, c in enumerate(CASES)
            for b in BACKENDS[i % len(BACKENDS) :] + BACKENDS[: i % len(BACKENDS)]
        ]
    rng = random.Random(SEED)
    result = []
    permutations = list(itertools.permutations(BACKENDS))
    rng.shuffle(permutations)
    for rep in range(7):
        cases = CASES[:]
        rng.shuffle(cases)
        for c in cases:
            offset = CASES.index(c) % len(permutations)
            for b in permutations[(rep + offset) % len(permutations)]:
                result.append((rep, c, b))
    return result


def main():
    global CPU
    mode = sys.argv[1]
    assert mode in ["gate", "timing", "validate"]
    os.chdir(ROOT)
    config = validate_inputs()
    CPU = config["cpu"]
    assert CPU in os.sched_getaffinity(0), "requested CPU is not allowed"
    if mode == "validate":
        campaign_hashes = {}
        for run_mode in ["gate", "timing"]:
            manifest = json.load(open(run_mode + "-manifest.json"))
            campaign_hashes[run_mode] = {
                b: {r["binary_sha256"] for r in manifest if r["backend"] == b} for b in BACKENDS
            }
            desired = schedule(run_mode)
            assert len(manifest) == len(desired)
            stored_schedule = json.load(open(run_mode + "-schedule.json"))
            assert stored_schedule == [
                dict(repetition=r, recipe=c, backend=b) for r, c, b in desired
            ]
            for ordinal, (row, (rep, c, b)) in enumerate(zip(manifest, desired)):
                assert (
                    row["ordinal"] == ordinal
                    and row["recipe"] == c
                    and row["backend"] == b
                    and row["repetition"] == rep
                    and row["exit_status"] == 0
                )
                old = row["files_sha256"].copy()
                validate(row)
                assert old == row["files_sha256"]
        assert campaign_hashes["gate"] == campaign_hashes["timing"]
        assert all(len(hashes) == 1 for hashes in campaign_hashes["gate"].values())
        certify_semantics()
        # Prove validator rejects wrong workload, an unbound binary, and stale observations.
        bad = json.loads(json.dumps(manifest[0]))
        bad["recipe"]["workload"] = (
            "repeated" if bad["recipe"]["workload"] == "unique" else "unique"
        )
        try:
            validate(bad)
        except AssertionError:
            pass
        else:
            raise AssertionError("recipe negative control accepted")
        bad = json.loads(json.dumps(manifest[0]))
        bad["binary_sha256"] = "0" * 64
        try:
            validate(bad)
        except AssertionError:
            pass
        else:
            raise AssertionError("binary hash negative control accepted")
        bad = json.loads(json.dumps(manifest[0]))
        bad["observed"]["combined_ns"] = str(int(bad["observed"]["combined_ns"]) + 1)
        try:
            validate(bad)
        except AssertionError:
            pass
        else:
            raise AssertionError("stale observation negative control accepted")
        print(
            "PASS complete 28 gate + 196 timing rows; requested/observed recipe, phase sums, memory checkpoints; build/actual/gate/timing binary identity; semantic certificate binds inputs and all fixture hashes; wrong-workload, mismatched-binary, and stale-observed rejected"
        )
        return
    if mode == "timing":
        certify_semantics(write=True)
    pathlib.Path(mode).mkdir(exist_ok=False)
    if mode == "gate":
        pathlib.Path("fixtures").mkdir(exist_ok=False)
    desired = schedule(mode)
    pathlib.Path(mode + "-schedule.json").write_text(
        json.dumps([dict(repetition=r, recipe=c, backend=b) for r, c, b in desired], indent=2)
        + "\n"
    )
    manifest = []
    for ordinal, (rep, c, b) in enumerate(desired):
        stem = f"{c['case']}-t{c['timestamped']}-{b}-r{rep}"
        prefix = mode + "/" + stem
        cmd = ["taskset", "-c", str(CPU), "bin/" + b, "--output", prefix]
        for key in ["workload", "depth", "preinterned", "timestamped", "samples", "flush_every"]:
            cmd += ["--" + key.replace("_", "-"), str(c[key])]
        if mode == "gate":
            cmd += ["--fixture", "fixtures/" + stem]
        row = dict(
            ordinal=ordinal,
            backend=b,
            repetition=rep,
            recipe=c,
            command=cmd,
            output_prefix=prefix,
            binary_sha256=digest("bin/" + b),
            started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
            load_before=open("/proc/loadavg").read().strip(),
        )
        begin = time.monotonic()
        with open(prefix + ".log", "w") as out:
            p = subprocess.run(cmd, stdout=out, stderr=subprocess.STDOUT)
        row.update(
            exit_status=p.returncode,
            wall_seconds=time.monotonic() - begin,
            load_after=open("/proc/loadavg").read().strip(),
        )
        manifest.append(row)
        pathlib.Path(mode + "-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        assert p.returncode == 0, (cmd, p.returncode)
        validate(row)
        pathlib.Path(mode + "-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        print(f"{mode} {ordinal + 1}/{len(desired)} {stem} {row['wall_seconds']:.3f}s", flush=True)
    print("PASS", mode, len(manifest), flush=True)


def campaign():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate", default="HEAD", help="committed C revision (default: HEAD)")
    parser.add_argument(
        "--v47-archive",
        required=True,
        type=pathlib.Path,
        help="cached official Linux x86_64 glibc archive; never downloaded",
    )
    parser.add_argument(
        "--cpu", required=True, type=int, help="allowed logical CPU for every benchmark child"
    )
    parser.add_argument("--output", required=True, type=pathlib.Path, help="new artifact directory")
    args = parser.parse_args()
    if (
        platform.system() != "Linux"
        or platform.machine() != "x86_64"
        or platform.libc_ver()[0] != "glibc"
    ):
        parser.error("requires Linux x86_64 glibc")
    if args.cpu not in os.sched_getaffinity(0):
        parser.error("requested CPU is not allowed")
    overrides = {
        k: v
        for k, v in os.environ.items()
        if v
        and (k.startswith("MALLOC_") or k in ["LD_PRELOAD", "LD_LIBRARY_PATH", "GLIBC_TUNABLES"])
    }
    if overrides:
        parser.error("remove allocator/loader overrides: " + ", ".join(sorted(overrides)))
    archive = args.v47_archive.resolve()
    if not archive.is_file() or digest(archive) != V47_SHA256:
        parser.error("missing or checksum-mismatched v47 archive; no download attempted")
    harness = pathlib.Path(__file__).resolve().parent
    repo = pathlib.Path(
        subprocess.check_output(
            ["git", "-C", str(harness), "rev-parse", "--show-toplevel"], text=True
        ).strip()
    )
    commit = subprocess.check_output(
        [
            "git",
            "-C",
            str(repo),
            "rev-parse",
            "--verify",
            "--end-of-options",
            args.candidate + "^{commit}",
        ],
        text=True,
    ).strip()
    output = args.output.resolve()
    output.mkdir(exist_ok=False)
    print("Artifacts:", output, flush=True)
    (output / "logs").mkdir()
    (output / "source").mkdir()
    shutil.copytree(harness, output / "harness", ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copyfile(archive, output / "libdatadog-x86_64-unknown-linux-gnu.tar.gz")
    with (output / "logs/commands.jsonl").open("w") as commands:

        def run(command, log):
            commands.write(json.dumps(command) + "\n")
            commands.flush()
            with (output / "logs" / log).open("w") as stream:
                subprocess.run(
                    command, cwd=output, stdout=stream, stderr=subprocess.STDOUT, check=True
                )

        commands.write(json.dumps(["git", "archive", commit]) + "\n")
        commands.flush()
        with tempfile.TemporaryFile() as source_archive:
            subprocess.run(
                ["git", "-C", str(repo), "archive", commit], stdout=source_archive, check=True
            )
            source_archive.seek(0)
            subprocess.run(
                ["tar", "-xf", "-", "-C", str(output / "source")], stdin=source_archive, check=True
            )
        run(["tar", "-xzf", "libdatadog-x86_64-unknown-linux-gnu.tar.gz"], "extract.log")
        machine_commands = [
            ["uname", "-a"],
            ["lscpu"],
            ["gcc", "--version"],
            ["g++", "--version"],
            ["cmake", "--version"],
            ["ldd", "--version"],
            ["taskset", "-pc", str(os.getpid())],
        ]
        with (output / "logs/machine.txt").open("w") as stream:
            stream.write(
                json.dumps(
                    dict(
                        started_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                        python=sys.version,
                        platform=platform.platform(),
                        cpu=args.cpu,
                        allowed_cpus=sorted(os.sched_getaffinity(0)),
                        environment={
                            k: v
                            for k, v in os.environ.items()
                            if k in ["CC", "CXX", "CFLAGS", "CXXFLAGS", "LDFLAGS"]
                        },
                    )
                )
                + "\n"
            )
            stream.flush()
            for command in machine_commands:
                commands.write(json.dumps(command) + "\n")
                commands.flush()
                subprocess.run(command, stdout=stream, stderr=subprocess.STDOUT, check=True)
        run(["bash", "harness/build.sh", str(output)], "build.log")
        config = dict(
            candidate_commit=commit,
            cpu=args.cpu,
            v47_sha256=V47_SHA256,
            binary_sha256={b: digest(output / "bin" / b) for b in BACKENDS},
            input_sha256={
                str(p.relative_to(output)): digest(p)
                for directory in ["source", "harness"]
                for p in sorted((output / directory).rglob("*"))
                if p.is_file()
            },
        )
        (output / "run-config.json").write_text(json.dumps(config, indent=2) + "\n")
        for command, log in [
            ([sys.executable, "harness/run.py", "gate"], "gate.log"),
            ([sys.executable, "harness/check.py"], "semantic.log"),
            ([sys.executable, "harness/run.py", "timing"], "timing.log"),
            ([sys.executable, "harness/run.py", "validate"], "validation.log"),
            ([sys.executable, "harness/summarize.py"], "summary.log"),
        ]:
            print("Running", log, "in", output, flush=True)
            run(command, log)
    print("PASS: results in", output / "summary.json")


if __name__ == "__main__":
    if sys.flags.optimize:
        raise SystemExit("Python assertions must be enabled; do not use -O or PYTHONOPTIMIZE")
    if len(sys.argv) == 2 and sys.argv[1] in ["gate", "timing", "validate"]:
        main()
    else:
        campaign()
