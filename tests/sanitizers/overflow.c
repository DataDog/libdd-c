// SPDX-License-Identifier: Apache-2.0
// Copyright 2026-Present Datadog, Inc.
#include <limits.h>
int main(void) {
  volatile int value = INT_MAX;
  volatile int increment = 1;
  volatile int result = value + increment;
  (void)result;
  return 0;
}
