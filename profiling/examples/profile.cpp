/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <cstdint>
#include <memory>
#include <vector>

#include "ddc/profiling.h"

static ddc_profile_status append(void *context, const uint8_t *bytes, size_t size) {
  auto &output = *static_cast<std::vector<uint8_t> *>(context);
  try {
    output.insert(output.end(), bytes, bytes + size);
    return DDC_PROFILE_OK;
  } catch (...) {
    return DDC_PROFILE_OUTPUT;
  }
}

int main() {
  const ddc_profile_value_type types[] = {{{"samples", 7}, {"count", 5}}};
  ddc_profile *raw = nullptr;
  if (ddc_profile_create(types, 1, 1, nullptr, &raw) != DDC_PROFILE_OK) return 1;
  std::unique_ptr<ddc_profile, decltype(&ddc_profile_destroy)> profile(
      raw, ddc_profile_destroy
  );
  ddc_profile_id stack = 0, labels = 0;
  if (ddc_profile_intern_stack(raw, nullptr, 0, &stack) != DDC_PROFILE_OK ||
      ddc_profile_intern_labels(raw, nullptr, 0, &labels) != DDC_PROFILE_OK)
    return 1;
  const int64_t value = 1;
  if (ddc_profile_record(raw, stack, labels, &value, 1, 1, 0) != DDC_PROFILE_OK)
    return 1;
  std::vector<uint8_t> output;
  if (ddc_profile_serialize(raw, 0, 1, append, &output) != DDC_PROFILE_OK) return 1;
  if (ddc_profile_reset(raw) != DDC_PROFILE_OK) return 1;
  if (ddc_profile_clear_strings(raw) != DDC_PROFILE_OK) return 1;
  return output.empty() ? 1 : 0;
}
