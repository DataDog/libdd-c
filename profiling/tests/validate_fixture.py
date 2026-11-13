#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Decode test.c's semantic fixture with upstream Zstd and generated protobuf."""
import argparse
import importlib
import io
from pathlib import Path
import sys
import tempfile

from grpc_tools import protoc
import zstandard


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profiles", type=Path, nargs="+")
    args = parser.parse_args()
    schema = Path(__file__).resolve().parents[1] / "schema"
    with tempfile.TemporaryDirectory() as directory:
        if protoc.main(["protoc", f"-I{schema}", f"--python_out={directory}",
                        str(schema / "profile.proto")]):
            raise SystemExit("schema generation failed")
        sys.path.insert(0, directory)
        module = importlib.import_module("profile_pb2")
        previous = None
        for path in args.profiles:
            with zstandard.ZstdDecompressor().stream_reader(io.BytesIO(path.read_bytes())) as stream:
                data = stream.read()
            profile = module.Profile()
            profile.ParseFromString(data)
            strings = profile.string_table
            assert [(strings[t.type], strings[t.unit]) for t in profile.sample_type] == [
                ("cpu-time", "nanoseconds"), ("wall-time", "nanoseconds")]
            assert profile.period == 10000000
            assert strings[profile.period_type.type] == "cpu-time"
            assert profile.time_nanos == 1000000000 and profile.duration_nanos == 1000000000
            assert len(profile.sample) == 4
            assert [list(s.value) for s in profile.sample] == [[7, 11], [7, 11], [7, 11], [21, 33]]
            mappings = {m.id: m for m in profile.mapping}
            functions = {f.id: f for f in profile.function}
            locations = {loc.id: loc for loc in profile.location}
            for index, sample in enumerate(profile.sample):
                assert len(sample.location_id) == 2
                for identifier in sample.location_id:
                    location = locations[identifier]
                    assert location.address == 0x123456789
                    assert strings[mappings[location.mapping_id].filename] == "native.dll"
                    assert strings[functions[location.line[0].function_id].name] == "Worker"
                    assert location.line[0].line == 43
                timestamp = [label.num for label in sample.label
                             if strings[label.key] == "end_timestamp_ns"]
                assert timestamp == ([0 if index == 0 else 1234567890123456789] if index < 3 else [])
                numeric = [label for label in sample.label if strings[label.key] == "thread id"]
                assert len(numeric) == 1 and numeric[0].num == 0
                assert strings[numeric[0].num_unit] == "count"
            if previous is not None:
                assert profile == previous, "before/after semantic fixtures differ"
            previous = profile
            print(f"{path}: generated-schema semantics/references/timestamps/order valid ({len(data)} protobuf bytes)")


if __name__ == "__main__":
    main()
