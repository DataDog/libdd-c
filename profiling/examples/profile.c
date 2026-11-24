/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>

#include "ddc/profiling_helpers.h"

static ddc_profile_status write_bytes(
    void *context, const uint8_t *bytes, size_t size
) {
  FILE *file = (FILE *)context;
  return fwrite(bytes, 1, size, file) == size ? DDC_PROFILE_OK : DDC_PROFILE_OUTPUT;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: %s output.pprof.zst\n", argv[0]);
    return 1;
  }
  const ddc_profile_value_type types[] = {
      {ddc_profile_string_view_from_cstr("cpu"),
       ddc_profile_string_view_from_cstr("nanoseconds")}
  };
  ddc_profile *profile = NULL;
  ddc_profile_status status =
      ddc_profile_create(types, 1, NULL, 1000000, NULL, &profile);
  ddc_profile_id name = 0, function = 0, location = 0, stack = 0, labels = 0;
  if (status == DDC_PROFILE_OK)
    status = ddc_profile_intern_string(
        profile, ddc_profile_string_view_from_cstr("work"), &name
    );
  ddc_profile_function fn = {name, 0, 0, 0};
  if (status == DDC_PROFILE_OK)
    status = ddc_profile_intern_function(profile, &fn, &function);
  ddc_profile_location loc = {0, function, 0x1234, 0};
  if (status == DDC_PROFILE_OK)
    status = ddc_profile_intern_location(profile, &loc, &location);
  if (status == DDC_PROFILE_OK)
    status = ddc_profile_intern_stack(profile, &location, 1, &stack);
  if (status == DDC_PROFILE_OK)
    status = ddc_profile_intern_labels(profile, NULL, 0, &labels);
  const int64_t value = 1000000;
  for (int i = 0; i < 100 && status == DDC_PROFILE_OK; ++i)
    status = ddc_profile_record(profile, stack, labels, &value, 1, 0, 0);
  FILE *file = status == DDC_PROFILE_OK ? fopen(argv[1], "wb") : NULL;
  if (status == DDC_PROFILE_OK) {
    if (!file)
      status = DDC_PROFILE_OUTPUT;
    else
      status = ddc_profile_serialize(
          profile, 1700000000000000000LL, 1700000000100000000LL, write_bytes, file
      );
  }
  int opened = file != NULL;
  if (file && fclose(file) != 0) status = DDC_PROFILE_OUTPUT;
  if (status != DDC_PROFILE_OK) {
    if (opened) remove(argv[1]);
    fprintf(stderr, "profiling failed: status %d\n", (int)status);
  }
  ddc_profile_destroy(profile);
  return status == DDC_PROFILE_OK ? 0 : 1;
}
