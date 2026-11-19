// SPDX-License-Identifier: Apache-2.0
// Copyright 2026-Present Datadog, Inc.
#include <stdlib.h>
#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void
leak(void) {
  volatile char *memory = (volatile char *)malloc(4096);
  if (memory) memory[0] = 42;
}
int main(void) {
  leak();
  return 0;
}
