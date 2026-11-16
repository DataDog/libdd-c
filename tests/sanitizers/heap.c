// SPDX-License-Identifier: Apache-2.0
// Copyright 2026-Present Datadog, Inc.
#include <stdlib.h>
int main(int argc, char **argv) {
  (void)argv;
  volatile char *memory = (volatile char *)malloc(8);
  if (!memory) return 2;
  memory[argc + 7] = 42;
  free((void *)memory);
  return 0;
}
