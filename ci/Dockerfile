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

ARG GITLEAKS_VERSION=8.30.1
RUN curl -fsSL "https://github.com/gitleaks/gitleaks/releases/download/v${GITLEAKS_VERSION}/gitleaks_${GITLEAKS_VERSION}_linux_x64.tar.gz" \
        -o /tmp/gitleaks.tar.gz \
    && echo "551f6fc83ea457d62a0d98237cbad105af8d557003051f41f3e7ca7b3f2470eb  /tmp/gitleaks.tar.gz" \
        | sha256sum --check \
    && tar -xzf /tmp/gitleaks.tar.gz -C /usr/local/bin gitleaks \
    && mkdir -p /usr/share/doc/gitleaks \
    && tar -xzf /tmp/gitleaks.tar.gz -C /usr/share/doc/gitleaks LICENSE \
    && gitleaks version | grep -Fx "${GITLEAKS_VERSION}" \
    && rm /tmp/gitleaks.tar.gz

ENV PATH="/opt/llvm/bin:${PATH}"
ENV CC=clang CXX=clang++

USER dog
