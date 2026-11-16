#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Independently decode the stack benchmark's paired validation fixtures."""
import hashlib
import importlib
import io
import json
from pathlib import Path
import sys
import tempfile
from grpc_tools import protoc
import zstandard


def main():
    directory = Path(sys.argv[1])
    schema = Path(__file__).resolve().parents[1] / 'schema'
    with tempfile.TemporaryDirectory() as generated:
        assert protoc.main(['protoc', f'-I{schema}', f'--python_out={generated}', str(schema / 'profile.proto')]) == 0
        sys.path.insert(0, generated)
        module = importlib.import_module('profile_pb2')
        print(f'Independent upstream python-zstandard {zstandard.__version__}, Zstd {zstandard.ZSTD_VERSION}; generated profile.proto')
        total = 0
        for case in json.loads((directory / 'cases.json').read_text()):
            for cycle in range(6 if case['recovery'] else 1):
                mode = 'repeat' if cycle else case['mode']
                count = 100 if cycle else case['count']
                cardinality = (1 if cycle else case['stacks']) if mode == 'repeat' else count
                expected = 0 if mode == 'unused' else (count if case['timed'] or mode != 'repeat' else min(count, cardinality))
                for export in range(case['exports']):
                    previous = None
                    for side in ['baseline', 'candidate']:
                        path = directory / f"{case['name']}-{side}-{cycle}-{export}.pprof.zst"
                        compressed = path.read_bytes()
                        with zstandard.ZstdDecompressor().stream_reader(io.BytesIO(compressed)) as stream:
                            wire = stream.read()
                        profile = module.Profile()
                        profile.ParseFromString(wire)
                        if previous:
                            assert compressed == previous[0], f'compressed bytes differ: {path}'
                            assert wire == previous[1] and profile == previous[2], f'protobuf differs: {path}'
                        previous = compressed, wire, profile
                        strings = profile.string_table
                        assert [(strings[t.type], strings[t.unit]) for t in profile.sample_type] == [('cpu-time', 'nanoseconds'), ('wall-time', 'nanoseconds')]
                        assert profile.time_nanos == 0 and profile.duration_nanos == 1000000000 and profile.period == 10000000
                        assert len(profile.sample) == expected
                        locations = {loc.id: loc.address for loc in profile.location}
                        assert len(locations) == case['depth'] + cardinality
                        for i, sample in enumerate(profile.sample):
                            assert len(sample.location_id) == case['depth']
                            if case['depth']:
                                k = i if mode != 'repeat' else i % cardinality
                                assert locations[sample.location_id[0]] == case['depth'] + k
                                assert [locations[x] for x in sample.location_id[1:]] == list(range(1, case['depth']))
                            hits = 1 if case['timed'] or mode != 'repeat' else (count - 1 - i) // cardinality + 1
                            assert list(sample.value) == [7 * hits, 11 * hits]
                            labels = [label.num for label in sample.label if strings[label.key] == 'end_timestamp_ns']
                            assert labels == ([i] if case['timed'] else [])
                    total += 1
                    print(f"{case['name']} cycle={cycle} export={export}: samples={expected} protobuf={len(wire)} compressed={len(compressed)} sha256={hashlib.sha256(compressed).hexdigest()} identical bytes and semantics")
        print(f'{total} baseline/candidate pairs validated')


if __name__ == '__main__':
    main()
