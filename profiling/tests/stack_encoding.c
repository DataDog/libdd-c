/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>

#include "../src/profile_aggregation.c"
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      exit(1);                                                \
    }                                                         \
  } while (0)

static void check_payload(
    ddc_profile *p, const uint32_t *ids, size_t count, bool cached
) {
  ddc_profile_id id, again;
  CHECK(intern(p, STACK, ids, count * sizeof(*ids), &id) == DDC_PROFILE_OK);
  CHECK(
      intern(p, STACK, ids, count * sizeof(*ids), &again) == DDC_PROFILE_OK &&
      id == again
  );
  entry *stack = lookup(p, id, STACK);
  CHECK((stack->packed_stack_size <= stack->k.size) == cached);
  uint8_t actual[128], expected[128];
  pb_ostream_t output = pb_ostream_from_buffer(actual, sizeof(actual));
  CHECK(emit_stack(&output, stack));
  pb_ostream_t reference = pb_ostream_from_buffer(expected, sizeof(expected));
  if (count) {
    CHECK(pb_encode_tag(&reference, PB_WT_STRING, 1));
    CHECK(pb_encode_varint(&reference, packed_stack_size(ids, count)));
    for (size_t i = 0; i < count; i++) CHECK(pb_encode_varint(&reference, ids[i]));
  }
  CHECK(output.bytes_written == reference.bytes_written);
  CHECK(!memcmp(actual, expected, output.bytes_written));
}
static ddc_profile_status discard(void *context, const uint8_t *bytes, size_t size) {
  (void)bytes;
  *(size_t *)context += size;
  return DDC_PROFILE_OK;
}
static void configuration_growth(void) {
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  CHECK(ddc_profile_create(&type, 1, 1, NULL, &p) == DDC_PROFILE_OK);
  ddc_profile_location location = {0};
  ddc_profile_id frame, stack, labels, other;
  CHECK(ddc_profile_intern_location(p, &location, &frame) == DDC_PROFILE_OK);
  CHECK(ddc_profile_intern_stack(p, &frame, 1, &stack) == DDC_PROFILE_OK);
  CHECK(ddc_profile_intern_labels(p, NULL, 0, &labels) == DDC_PROFILE_OK);
  int64_t value = 1;
  CHECK(ddc_profile_record(p, stack, labels, &value, 1, 1, 0) == DDC_PROFILE_OK);
  while (p->entry_count < p->entry_capacity - 1) {
    ++location.address;
    CHECK(ddc_profile_intern_location(p, &location, &other) == DDC_PROFILE_OK);
  }
  size_t capacity = p->entry_capacity, bytes = 0;
  CHECK(ddc_profile_serialize(p, 0, 1, discard, &bytes) == DDC_PROFILE_OK);
  CHECK(p->entry_capacity > capacity && bytes > 0);
  CHECK(lookup(p, frame, LOCATION)->wire == 1);
  entry *cached = lookup(p, stack, STACK);
  CHECK(cached->packed_stack_size == 1);
  CHECK(*((const uint8_t *)cached->k.data + cached->k.size) == 1);
  ++location.address;
  CHECK(ddc_profile_intern_location(p, &location, &other) == DDC_PROFILE_OK);
  CHECK(ddc_profile_intern_stack(p, &other, 1, &other) == DDC_PROFILE_OK);
  CHECK(ddc_profile_record(p, other, labels, &value, 1, 1, 1) == DDC_PROFILE_OK);
  CHECK(ddc_profile_serialize(p, 0, 1, discard, &bytes) == DDC_PROFILE_OK);
  CHECK(lookup(p, frame, LOCATION)->wire == 1);
  ddc_profile_destroy(p);
}
int main(void) {
  configuration_growth();
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  CHECK(ddc_profile_create(&type, 1, 1, NULL, &p) == DDC_PROFILE_OK);
  /* Synthetic wire IDs cover all widths without millions of metadata entries. */
  uint32_t ids[] = {
      1, 127, 128, 16383, 16384, 2097151, 2097152, 268435455, 268435456, UINT32_MAX - 1
  };
  uint8_t encoded[64], expected[64];
  pack_stack(encoded, ids, sizeof(ids) / sizeof(*ids));
  pb_ostream_t reference = pb_ostream_from_buffer(expected, sizeof(expected));
  for (size_t i = 0; i < sizeof(ids) / sizeof(*ids); i++)
    CHECK(pb_encode_varint(&reference, ids[i]));
  CHECK(reference.bytes_written == packed_stack_size(ids, sizeof(ids) / sizeof(*ids)));
  CHECK(!memcmp(encoded, expected, reference.bytes_written));
  check_payload(p, ids, sizeof(ids) / sizeof(*ids), true);
  check_payload(p, NULL, 0, true);
  uint32_t wide[] = {UINT32_MAX - 1, 268435456};
  check_payload(p, wide, 2, false);
  ddc_profile_destroy(p);
  puts("stack encoding: widths, compact keys, cached and uncached emission passed");
  return 0;
}
