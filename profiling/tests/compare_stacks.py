#!/usr/bin/env python3
# Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0
"""Build one POSIX driver against two sources; alternate fresh-process trials."""
import argparse
import csv
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import time


def cases(samples):
    def case(name, depth=16, stacks=1, timed=1, reintern=1, mode='repeat', exports=1, recovery=0, count=None):
        return dict(name=name, mode=mode, count=samples if count is None else count,
                    depth=depth, stacks=stacks, timed=timed, reintern=reintern,
                    exports=exports, recovery=recovery)
    return [case('shallow-id', reintern=0), case('shallow-reintern'),
            case('deep-id', depth=256, reintern=0), case('deep-reintern', depth=256),
            case('multi-deep', depth=256, stacks=16),
            case('unique-shallow', mode='unique'), case('unique-deep', depth=256, mode='unique'),
            case('untimed-shallow', timed=0), case('untimed-deep', depth=256, timed=0),
            case('unique-untimed', mode='unique', timed=0),
            case('depth-257-reintern', depth=257),
            case('untimed-257', depth=257, timed=0),
            case('very-deep-reintern', depth=4096, count=min(samples, 10000)),
            case('untimed-very-deep', depth=4096, timed=0, count=min(samples, 10000)),
            case('unused-deep', depth=256, mode='unused', count=min(samples, 10000)),
            case('repeated-exports', depth=256, exports=2),
            case('recovery', mode='unique', recovery=1), case('empty', depth=0)]


def run(command, log=None):
    p = subprocess.run([str(x) for x in command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if log:
        Path(log).write_text(p.stdout)
    if p.returncode:
        raise RuntimeError(f'{command}: exit {p.returncode}\n{p.stdout[-5000:]}')
    return p.stdout


def arguments(c):
    return [str(c[k]) for k in ['mode', 'count', 'depth', 'stacks', 'timed', 'reintern', 'exports', 'recovery']]


def hashes(root):
    files = [root / 'CMakeLists.txt', root / 'profiling/CMakeLists.txt', root / 'profiling/include/ddc/profiling.h', root / 'profiling/src/profile_aggregation.c', root / 'profiling/vendor/symbols.cmake']
    files += sorted(p for p in (root / 'profiling/vendor').rglob('*') if p.suffix in ['.c', '.h'])
    return {str(p.relative_to(root)): hashlib.sha256(p.read_bytes()).hexdigest() for p in files}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--baseline', required=True, type=Path)
    p.add_argument('--candidate', type=Path, default=Path(__file__).resolve().parents[2])
    p.add_argument('--build-dir', required=True, type=Path)
    p.add_argument('--output-dir', required=True, type=Path)
    p.add_argument('--cc', default='clang')
    p.add_argument('--cxx', default='clang++')
    p.add_argument('--repetitions', type=int, default=9)
    p.add_argument('--samples', type=int, default=100000)
    p.add_argument('--max-stack-depth', type=int, default=256)
    p.add_argument('--baseline-revision', default='7c3bd7ce1301f5cb1ff108d9715d6f32d2f7c1be')
    p.add_argument('--decoder-python', type=Path)
    p.add_argument('--validation-samples', type=int, default=256)
    args = p.parse_args()
    assert args.samples > 0 and args.repetitions > 0 and args.validation_samples > 0
    for key in ['baseline', 'candidate', 'build_dir', 'output_dir']:
        setattr(args, key, getattr(args, key).resolve())
    args.output_dir.mkdir(parents=True, exist_ok=True)
    if (args.output_dir / 'raw.csv').exists():
        raise FileExistsError('Use a fresh output directory to preserve existing results')
    args.build_dir.mkdir(parents=True, exist_ok=True)
    driver = Path(__file__).resolve().with_name('bench_stacks.cpp')
    all_cases = cases(args.samples)
    matrix = [c for c in all_cases if c['depth'] <= args.max_stack_depth]
    metadata = dict(max_stack_depth=args.max_stack_depth,
                    excluded_cases=[c for c in all_cases if c not in matrix],baseline_revision=args.baseline_revision, platform=platform.platform(), machine=platform.machine(),
                    python=sys.version, started_at=time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
                    driver_sha256=hashlib.sha256(driver.read_bytes()).hexdigest(),
                    compiler=run([args.cc, '--version']), cxx=run([args.cxx, '--version']),
                    cmake=run(['cmake', '--version']), repetitions=args.repetitions,
                    cases=matrix, sources={}, commands={}, warmup='one generation of the same case, min(count,1000); full reset; excluded from timings',
                    order='case order fixed; baseline/candidate order alternates with repetition+case index; every execution a fresh process',
                    flags='Release: -O3 -g -DNDEBUG; C11 PIC/hidden production library; C++11 driver',
                    profiling='none; POSIX local wall and getrusage user+system CPU')
    binaries = {}
    for side in ['baseline', 'candidate']:
        source = getattr(args, side)
        directory = args.build_dir / side
        wrapper = args.build_dir / (side + '-wrapper')
        wrapper.mkdir(exist_ok=True)
        (wrapper / 'CMakeLists.txt').write_text(f'''cmake_minimum_required(VERSION 3.21)
project(stack_comparison LANGUAGES C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_EXTENSIONS OFF)
add_subdirectory("{source.as_posix()}" core)
add_executable(stack_bench "{driver.as_posix()}")
target_compile_features(stack_bench PRIVATE cxx_std_11)
target_link_libraries(stack_bench PRIVATE ddc::profiling)
''')
        command = ['cmake', '-S', wrapper, '-B', directory, '-G', 'Unix Makefiles',
                   '-DCMAKE_AR=/usr/bin/ar', '-DCMAKE_RANLIB=/usr/bin/ranlib',
                   '-DCMAKE_C_COMPILER=' + args.cc, '-DCMAKE_CXX_COMPILER=' + args.cxx,
                   '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_C_FLAGS_RELEASE=-O3 -g -DNDEBUG',
                   '-DCMAKE_CXX_FLAGS_RELEASE=-O3 -g -DNDEBUG', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON']
        metadata['commands'][side] = [[str(x) for x in command], ['cmake', '--build', str(directory), '--parallel', '4']]
        run(command, args.build_dir / (side + '-configure.log'))
        run(metadata['commands'][side][1], args.build_dir / (side + '-build.log'))
        binaries[side] = directory / 'stack_bench'
        metadata['sources'][side] = dict(path=str(source), inputs_sha256=hashes(source), binary_sha256=hashlib.sha256(binaries[side].read_bytes()).hexdigest())
    raw = args.output_dir / 'raw.csv'
    with raw.open('w', newline='') as f:
        writer = None
        for rep in range(args.repetitions):
            for index, c in enumerate(matrix):
                order = ['baseline', 'candidate'] if (rep + index) % 2 == 0 else ['candidate', 'baseline']
                for position, side in enumerate(order):
                    result = list(csv.DictReader(io.StringIO(run([binaries[side], *arguments(c)]))))
                    assert len(result) == 1 and None not in result[0], result
                    row = dict(case=c['name'], repetition=rep, position=position, side=side, **result[0])
                    if writer is None:
                        writer = csv.DictWriter(f, fieldnames=list(row), lineterminator='\n'); writer.writeheader()
                    writer.writerow(row); f.flush()
            print(f'completed repetition {rep + 1}/{args.repetitions}', flush=True)
    if args.decoder_python:
        validation = args.build_dir / 'validation'
        validation.mkdir(exist_ok=True)
        small = [c for c in cases(min(args.samples, args.validation_samples)) if c['depth'] <= args.max_stack_depth]
        (validation / 'cases.json').write_text(json.dumps(small, indent=2) + '\n')
        for c in small:
            for side in ['baseline', 'candidate']:
                run([binaries[side], *arguments(c), validation / (c['name'] + '-' + side)])
        validator = driver.with_name('validate_stack_profiles.py')
        metadata['independent_decode'] = run([args.decoder_python, validator, validation])
        (args.output_dir / 'independent-decode.txt').write_text(metadata['independent_decode'])
    metadata['finished_at'] = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    metadata['raw_sha256'] = hashlib.sha256(raw.read_bytes()).hexdigest()
    (args.output_dir / 'metadata.json').write_text(json.dumps(metadata, indent=2) + '\n')
    print(raw)


if __name__ == '__main__':
    main()
