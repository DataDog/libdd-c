/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ddc/profiling.h"

static size_t live;
static void *allocate(void *context, size_t size) {
  (void)context;
  void *p = malloc(size);
  if (p) live += size;
  return p;
}
static void release(void *context, void *p, size_t size) {
  (void)context;
  live -= size;
  free(p);
}
static ddc_profile_status discard(void *context, const uint8_t *p, size_t size) {
  (void)context;
  (void)p;
  (void)size;
  return DDC_PROFILE_OK;
}
#define OK(call) do { if ((call) != DDC_PROFILE_OK) return 2; } while (0)
int main(void) {
  ddc_profile_allocator allocator = {NULL, allocate, release};
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  ddc_profile *profile = NULL;
  OK(ddc_profile_create(&type, 1, 1, &allocator, &profile));
  char payload[70000];
  memset(payload, 'x', sizeof(payload));
  ddc_profile_id id;
  OK(ddc_profile_intern_string(profile, payload, sizeof(payload), &id));
  OK(ddc_profile_serialize(profile, 0, 1, discard, NULL));
  OK(ddc_profile_reset(profile));
  size_t retained = live;
  for (unsigned cycle = 1; cycle <= 10; ++cycle) {
    OK(ddc_profile_serialize(profile, 0, 1, discard, NULL));
    OK(ddc_profile_reset(profile));
    if (live < retained) {
      fprintf(stderr, "String retention regressed at cycle %u: %zu -> %zu requested bytes\n", cycle, retained, live);
      ddc_profile_destroy(profile);
      return 3;
    }
  }
  ddc_profile_destroy(profile);
  if (live) return 4;
  puts("Strings retained through 10 unused completed exports; destruction released all allocations");
  return 0;
}
