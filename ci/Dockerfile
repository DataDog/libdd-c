# Unless explicitly stated otherwise all files in this repository are licensed under the Apache License, Version 2.0.
# This product includes software developed at Datadog (https://www.datadoghq.com/). Copyright 2026-Present Datadog, Inc.

FROM registry.ddbuild.io/images/base/gbi-ubuntu_2404:release

USER root
ARG LLVM_VERSION

SHELL ["/bin/bash", "-o", "pipefail", "-c"]

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        build-essential ca-certificates cmake curl git gnupg ninja-build \
    && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key \
        | gpg --dearmor -o /usr/share/keyrings/llvm.gpg \
    && llvm_major="${LLVM_VERSION%%.*}" \
    && echo "deb [signed-by=/usr/share/keyrings/llvm.gpg] https://apt.llvm.org/noble/ llvm-toolchain-noble-${llvm_major} main" \
        > /etc/apt/sources.list.d/llvm.list \
    && apt-get update \
    && apt-get install -y --no-install-recommends \
        "clang-${llvm_major}=1:${LLVM_VERSION}*" \
        "clang-format-${llvm_major}=1:${LLVM_VERSION}*" \
        "clang-tidy-${llvm_major}=1:${LLVM_VERSION}*" \
        "libclang-rt-${llvm_major}-dev=1:${LLVM_VERSION}*" \
        "llvm-${llvm_major}=1:${LLVM_VERSION}*" \
    && ln -s "/usr/lib/llvm-${llvm_major}" /opt/llvm \
    && /opt/llvm/bin/clang --version | grep -F "clang version ${LLVM_VERSION}" \
    && /opt/llvm/bin/clang-format --version | grep -F "clang-format version ${LLVM_VERSION}" \
    && /opt/llvm/bin/clang-tidy --version | grep -F "LLVM version ${LLVM_VERSION}" \
    && rm -rf /var/lib/apt/lists/*

ARG RUFF_VERSION=0.17.5
RUN apt-get update \
    && apt-get install -y --no-install-recommends python3-venv \
    && python3 -m venv /opt/python-tools \
    && /opt/python-tools/bin/pip install --disable-pip-version-check --no-cache-dir --no-deps "ruff==${RUFF_VERSION}" \
    && /opt/python-tools/bin/ruff --version | grep -Fx "ruff ${RUFF_VERSION}" \
    && rm -rf /var/lib/apt/lists/*

COPY --from=registry.ddbuild.io/images/mirror/golang:1.27.0@sha256:4013ae0f9e7994f8535c58c811f8f863fbed38b72e0d51e6592156f758d66146 /usr/local/go /opt/go
ENV GOMODCACHE=/opt/go-mod
COPY profiling/tests/consumer/go.mod profiling/tests/consumer/go.sum /tmp/consumer-deps/
RUN cd /tmp/consumer-deps \
    && GO111MODULE=on GOTOOLCHAIN=local /opt/go/bin/go mod download \
    && chmod -R a+rX /opt/go-mod \
    && rm -rf /tmp/consumer-deps

ENV PATH="/opt/go/bin:/opt/llvm/bin:/opt/python-tools/bin:${PATH}"
ENV CC=clang CXX=clang++

USER dog
