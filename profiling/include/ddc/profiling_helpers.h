/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#ifndef DDC_PROFILING_HELPERS_H
#define DDC_PROFILING_HELPERS_H
#include <string.h>

#include "ddc/profiling.h"

/* Requires a non-NULL, NUL-terminated string. Borrows through the first NUL. */
static inline ddc_profile_string_view ddc_profile_string_view_from_cstr(const char *s) {
  ddc_profile_string_view view = {s, strlen(s)};
  return view;
}
#endif
