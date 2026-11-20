# SPDX-License-Identifier: Apache-2.0
# Copyright 2026-Present Datadog, Inc.
"""Independent pprof wire decoder using system libzstd, not either encoder."""

import ctypes
import ctypes.util
import hashlib
import json
import struct
from collections import Counter
from pathlib import Path


def varint(data, pos):
    n = shift = 0
    while True:
        assert pos < len(data), "truncated varint"
        byte = data[pos]
        pos += 1
        n |= (byte & 127) << shift
        if byte < 128:
            return n, pos
        shift += 7
        assert shift < 70, "oversized varint"


def fields(data):
    result, pos = [], 0
    while pos < len(data):
        key, pos = varint(data, pos)
        tag, wire = key >> 3, key & 7
        assert tag, "zero field tag"
        if wire == 0:
            value, pos = varint(data, pos)
        elif wire == 2:
            length, pos = varint(data, pos)
            assert pos + length <= len(data), "truncated field"
            value, pos = data[pos : pos + length], pos + length
        else:
            raise AssertionError(f"unexpected wire type: {wire}")
        result.append((tag, wire, value))
    return result


def items(data, tag):
    return [v for t, _, v in fields(data) if t == tag]


def one(data, tag, default=0):
    values = items(data, tag)
    assert len(values) <= 1, "duplicate singular field"
    return values[0] if values else default


def integers(data, tag):
    result = []
    for t, wire, value in fields(data):
        if t != tag:
            continue
        if wire == 0:
            result.append(value)
        else:
            pos = 0
            while pos < len(value):
                n, pos = varint(value, pos)
                result.append(n)
    return tuple(result)


# Independent system libzstd, not either linked backend encoder/vendor copy.
Z = ctypes.CDLL(ctypes.util.find_library("zstd"))
Z.ZSTD_decompressBound.argtypes = [ctypes.c_void_p, ctypes.c_size_t]
Z.ZSTD_decompressBound.restype = ctypes.c_ulonglong
Z.ZSTD_decompress.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t]
Z.ZSTD_decompress.restype = ctypes.c_size_t
Z.ZSTD_isError.argtypes = [ctypes.c_size_t]
Z.ZSTD_isError.restype = ctypes.c_uint
Z.ZSTD_compressBound.argtypes = [ctypes.c_size_t]
Z.ZSTD_compressBound.restype = ctypes.c_size_t
Z.ZSTD_compress.argtypes = [
    ctypes.c_void_p,
    ctypes.c_size_t,
    ctypes.c_void_p,
    ctypes.c_size_t,
    ctypes.c_int,
]
Z.ZSTD_compress.restype = ctypes.c_size_t


def decompress(path):
    data = path.read_bytes()
    assert data.startswith(bytes.fromhex("28b52ffd")), "not Zstandard"
    bound = Z.ZSTD_decompressBound(data, len(data))
    assert bound < 2000000000
    out = ctypes.create_string_buffer(bound)
    n = Z.ZSTD_decompress(out, bound, data, len(data))
    assert not Z.ZSTD_isError(n), "Zstd decode failed"
    return out.raw[:n]


def decode(path):
    return decode_raw(decompress(path))


def decode_raw(data):
    strings = [s.decode("utf-8") for s in items(data, 6)]
    assert strings and strings[0] == ""

    def value_type(b):
        return strings[one(b, 1)], strings[one(b, 2)]

    assert [value_type(t) for t in items(data, 1)] == [
        ("cpu-time", "nanoseconds"),
        ("wall-time", "nanoseconds"),
    ]
    assert value_type(one(data, 11)) == ("cpu-time", "nanoseconds")
    assert one(data, 12) == 10000000
    assert one(data, 9) == 0
    assert not items(data, 3), "no mapping in this shared workload"
    functions = {}
    for f in items(data, 5):
        ident = one(f, 1)
        assert ident and ident not in functions
        functions[ident] = tuple(strings[one(f, tag)] for tag in (2, 3, 4))
        assert functions[ident] == ("", "", "") and one(f, 5) == 0
    locations = {}
    for loc in items(data, 4):
        ident = one(loc, 1)
        assert ident and ident not in locations and one(loc, 2) == 0
        lines = items(loc, 4)
        assert len(lines) == 1, "recipe locations require exactly one line"
        line = lines[0]
        assert functions[one(line, 1)] == ("", "", "") and one(line, 2) == 0
        locations[ident] = one(loc, 3)
    samples = Counter()
    for sample in items(data, 2):
        stack = tuple(locations[i] for i in integers(sample, 1))
        labels = []
        for label in items(sample, 3):
            key = strings[one(label, 1)]
            if items(label, 2):
                assert not items(label, 3) and not items(label, 4)
                value = strings[one(label, 2)]
            else:
                value = one(label, 3)
                assert strings[one(label, 4)] == ""
            labels.append((key, value))
        samples[(stack, integers(sample, 2), tuple(sorted(labels)))] += 1
    return samples, one(data, 10), len(data)


def expected(c, count, begin):
    samples = Counter()
    depth = c["depth"]
    base = tuple(range(depth))
    if not c["timestamped"] and c["workload"] == "repeated":
        return Counter({(base, (10000000 * count, 20000000 * count), ()): 1})
    for i in range(begin, begin + count):
        stack = (i + 256,) + base[1:] if c["workload"] in ("unique", "churn") else base
        labels = []
        if c["timestamped"]:
            labels.append(("end_timestamp_ns", i + 1))
        if c["workload"] == "labels":
            labels.append(("thread_name", f"worker-{i}"))
        samples[(stack, (10000000, 20000000), tuple(sorted(labels)))] += 1
    return samples


def normalized_digest(samples):
    hashes = []
    for (stack, values, labels), multiplicity in samples.items():
        data = (
            struct.pack(f"<{len(stack)}Q", *stack)
            + struct.pack("<2q", *values)
            + json.dumps(labels, separators=(",", ":")).encode()
        )
        hashes.append(hashlib.sha256(data).digest() + struct.pack("<Q", multiplicity))
    return hashlib.sha256(b"".join(sorted(hashes))).hexdigest()


def main():
    import os

    root = Path(__file__).resolve().parent.parent
    os.chdir(root)
    manifest = json.load(open("gate-manifest.json"))
    assert len(manifest) == 28
    report = []
    groups = {}
    requested = set()
    for row in manifest:
        assert row["exit_status"] == 0
        c = row["recipe"]
        cycles = 100 if c["workload"] == "churn" else 1
        stem = Path(row["output_prefix"]).name
        assert len(list(Path("fixtures").glob(stem + "-*.pprof"))) == cycles
        for cycle in range(cycles):
            p = Path("fixtures") / f"{stem}-{cycle}.pprof"
            requested.add(p)
            begin = cycle * c["flush_every"] if cycles > 1 else 0
            count = min(c["flush_every"], c["samples"] - begin) if cycles > 1 else c["samples"]
            actual, duration, raw_size = decode(p)
            want = expected(c, count, begin)
            assert actual == want, f"semantic mismatch: {p}"
            assert duration == begin + count, "profile duration mismatch"
            assert sum(v[1][0] * n for v, n in actual.items()) == 10000000 * count
            assert sum(v[1][1] * n for v, n in actual.items()) == 20000000 * count
            h = normalized_digest(actual)
            key = (c["case"], c["timestamped"], cycle)
            groups.setdefault(key, {})[row["backend"]] = (p, h)
            report.append(
                dict(
                    file=str(p),
                    case=c["case"],
                    timestamped=c["timestamped"],
                    backend=row["backend"],
                    cycle=cycle,
                    input_records=count,
                    output_samples=sum(actual.values()),
                    protobuf_bytes=raw_size,
                    compressed_bytes=p.stat().st_size,
                    sha256=hashlib.sha256(p.read_bytes()).hexdigest(),
                    semantic_sha256=h,
                )
            )
        print("PASS semantic", stem, cycles, flush=True)
    assert set(Path("fixtures").glob("*.pprof")) == requested
    for key, backends in groups.items():
        assert set(backends) == {"c", "v47"}, ("missing backend", key)
        assert len({h for _, h in backends.values()}) == 1, ("normalized semantics differ", key)
    # Mutate actual serialized pprof's sample definition without changing field lengths.
    source = Path(report[0]["file"])
    raw = decompress(source)
    assert b"cpu-time" in raw
    wrong = raw.replace(b"cpu-time", b"cPu-time", 1)
    neg = Path("negative-control")
    neg.mkdir(exist_ok=True)
    buf = ctypes.create_string_buffer(Z.ZSTD_compressBound(len(wrong)))
    n = Z.ZSTD_compress(buf, len(buf), wrong, len(wrong), 1)
    assert not Z.ZSTD_isError(n)
    mutated = neg / "mutated-sample-definition.pprof"
    mutated.write_bytes(buf.raw[:n])
    rejected = False
    try:
        decode(mutated)
    except AssertionError:
        rejected = True
    assert rejected, "independent checker accepted mutated fixture"
    # A fixture valid for one workload must not pass under an unrelated recipe.
    wrong_recipe = dict(manifest[0]["recipe"], workload="unique")
    actual, _, _ = decode(source)
    assert actual != expected(wrong_recipe, 100000, 0), "wrong-workload fixture accepted"
    assert len(groups) == 212 and len(report) == 424
    result = dict(
        result="PASS",
        baseline="v47.0.0",
        groups=len(groups),
        fixture_count=len(report),
        files=report,
        negative_controls=[
            "mutated sample definition rejected by independent decoder",
            "wrong-workload recipe rejected",
        ],
    )
    Path("semantic-report.json").write_text(json.dumps(result, indent=2) + "\n")
    print(
        "PASS",
        len(groups),
        "groups",
        len(report),
        "fixtures; mutated fixture and wrong workload rejected",
    )


if __name__ == "__main__":
    main()
