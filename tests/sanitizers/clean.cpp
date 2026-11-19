// SPDX-License-Identifier: Apache-2.0
// Copyright 2026-Present Datadog, Inc.
#include <string>
int main() {
  const std::string value = "sanitizer runtime";
  return value.size() == 17 ? 0 : 1;
}
