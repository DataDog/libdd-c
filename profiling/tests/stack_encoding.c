/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>

#include "../src/profile_aggregation.c"
#include "pb_encode.h"
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      exit(1);                                                \
    }                                                         \
  } while (0)

static bool ref_field(pb_ostream_t *s, uint32_t tag, uint64_t v) {
  return pb_encode_tag(s, PB_WT_VARINT, tag) && pb_encode_varint(s, v);
}
static bool ref_label(pb_ostream_t *s, const stored_label *l, uint32_t empty) {
  uint8_t body[64];
  pb_ostream_t sub = pb_ostream_from_buffer(body, sizeof(body));
  uint32_t unit = l->num_unit || l->num ? l->num_unit : empty;
  bool ok = ref_field(&sub, 1, l->key) &&
            (l->is_numeric
                 ? (ref_field(&sub, 3, (uint64_t)l->num) && ref_field(&sub, 4, unit))
                 : ref_field(&sub, 2, l->str ? l->str : empty));
  return ok && pb_encode_tag(s, PB_WT_STRING, 3) &&
         pb_encode_string(s, body, sub.bytes_written);
}
static void check_payload(ddc_profile *p, const uint32_t *ids, size_t count) {
  uint8_t packed[128], *end = packed;
  for (size_t i = 0; i < count; i++) end = pack_frame(end, ids[i]);
  size_t size = (size_t)(end - packed);
  ddc_profile_id id, again;
  CHECK(intern(p, STACK, packed, size, &id) == DDC_PROFILE_OK);
  CHECK(intern(p, STACK, packed, size, &again) == DDC_PROFILE_OK && id == again);
  entry *stack = lookup(p, id, STACK);
  CHECK(stack->k.size == size && !memcmp(stack->k.data, packed, size));
  uint8_t actual[128], expected[128];
  size_t actual_len = (size_t)(encode_stack_wire(actual, stack) - actual);
  pb_ostream_t reference = pb_ostream_from_buffer(expected, sizeof(expected));
  if (count) {
    CHECK(pb_encode_tag(&reference, PB_WT_STRING, 1));
    CHECK(pb_encode_varint(&reference, size));
    for (size_t i = 0; i < count; i++) CHECK(pb_encode_varint(&reference, ids[i]));
  }
  CHECK(actual_len == reference.bytes_written);
  CHECK(!memcmp(actual, expected, actual_len));
}
static void differential_metadata_and_labels(void) {
  /* Differential byte-for-byte checks against nanopb at worst-case widths. */
  {
    const uint64_t vals[] = {
        0,
        1,
        127,
        128,
        16383,
        16384,
        (1ULL << 21) - 1,
        1ULL << 21,
        (1ULL << 28) - 1,
        1ULL << 28,
        (1ULL << 35) - 1,
        1ULL << 35,
        (1ULL << 42) - 1,
        1ULL << 42,
        (1ULL << 49) - 1,
        1ULL << 49,
        (1ULL << 56) - 1,
        1ULL << 56,
        (1ULL << 63) - 1,
        1ULL << 63,
        UINT64_MAX
    };
    for (size_t i = 0; i < sizeof(vals) / sizeof(*vals); ++i) {
      uint8_t actual[MAX_VARINT64_BYTES], expected[16];
      size_t alen = (size_t)(put_varint64(actual, vals[i]) - actual);
      CHECK(alen == varint64_size(vals[i]));
      pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
      CHECK(pb_encode_varint(&ref, vals[i]));
      CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
    }
  }
  {
    const uint32_t tags[] = {1, 15, 16, 2047, 2048, 262143, 262144, 33554431, 33554432};
    for (size_t i = 0; i < sizeof(tags) / sizeof(*tags); ++i) {
      uint8_t actual[MAX_VARINT64_BYTES], expected[16];
      size_t alen = (size_t)(put_tag(actual, tags[i], 2) - actual);
      pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
      CHECK(pb_encode_tag(&ref, PB_WT_STRING, tags[i]));
      CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
      CHECK(alen == DDC_PB_TAG_BYTES(tags[i]));
    }
  }
  {
    ddc_profile *p = NULL;
    ddc_profile_value_type vt = {{"cpu", 3}, {"ns", 2}};
    CHECK(ddc_profile_create(&vt, 1, NULL, &p) == DDC_PROFILE_OK);
    CHECK(
        ddc_profile_intern_string(
            p, (ddc_profile_string_view){"cpu", 3}, &p->types[0].type
        ) == DDC_PROFILE_OK
    );
    CHECK(
        ddc_profile_intern_string(
            p, (ddc_profile_string_view){"ns", 2}, &p->types[0].unit
        ) == DDC_PROFILE_OK
    );
    lookup(p, p->types[0].type, STRING)->wire = UINT32_MAX - 1;
    lookup(p, p->types[0].unit, STRING)->wire = UINT32_MAX - 2;
    uint8_t actual[MAX_TYPE_BODY_BYTES], expected[64];
    size_t alen = encode_type_body(actual, p, &p->types[0]);
    CHECK(alen <= sizeof(actual));
    pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
    CHECK(ref_field(&ref, 1, UINT32_MAX - 1) && ref_field(&ref, 2, UINT32_MAX - 2));
    CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
    ddc_profile_destroy(p);
  }
  for (uint32_t flags = 0; flags < 8; ++flags) {
    stored_mapping sm = {
        UINT64_MAX - 1, UINT64_MAX, UINT64_MAX - 2, UINT32_MAX - 1, UINT32_MAX - 2
    };
    entry e = {{&sm, sizeof(sm), MAPPING}, UINT32_MAX - 1, flags};
    uint8_t actual[MAX_MAPPING_BODY_BYTES], expected[128];
    size_t alen = encode_mapping_body(actual, &e);
    CHECK(alen <= sizeof(actual));
    pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
    CHECK(ref_field(&ref, 1, e.wire));
    CHECK(ref_field(&ref, 2, sm.memory_start));
    CHECK(ref_field(&ref, 3, sm.memory_limit));
    CHECK(ref_field(&ref, 4, sm.file_offset));
    CHECK(ref_field(&ref, 5, sm.filename));
    CHECK(ref_field(&ref, 6, sm.build_id));
    if (flags & MAPPING_HAS_FUNCTIONS) CHECK(ref_field(&ref, 7, 1));
    if (flags & MAPPING_HAS_FILENAMES) CHECK(ref_field(&ref, 8, 1));
    if (flags & MAPPING_HAS_LINE_NUMBERS) CHECK(ref_field(&ref, 9, 1));
    CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
  }
  {
    stored_function sf = {UINT32_MAX - 1, UINT32_MAX - 2, UINT32_MAX - 3, 0, INT64_MIN};
    entry e = {{&sf, sizeof(sf), FUNCTION}, UINT32_MAX - 1, 0};
    uint8_t actual[MAX_FUNCTION_BODY_BYTES], expected[128];
    size_t alen = encode_function_body(actual, &e);
    CHECK(alen <= sizeof(actual));
    pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
    CHECK(
        ref_field(&ref, 1, e.wire) && ref_field(&ref, 2, sf.name) &&
        ref_field(&ref, 3, sf.system_name) && ref_field(&ref, 4, sf.filename) &&
        ref_field(&ref, 5, (uint64_t)sf.start_line)
    );
    CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
  }
  for (int with_fn = 0; with_fn < 2; ++with_fn) {
    stored_location sl = {
        UINT32_MAX - 1, with_fn ? UINT32_MAX - 2 : 0, UINT64_MAX, INT64_MIN
    };
    entry e = {{&sl, sizeof(sl), LOCATION}, UINT32_MAX - 1, 0};
    uint8_t actual[MAX_LOCATION_BODY_BYTES], expected[128];
    size_t alen = encode_location_body(actual, &e);
    CHECK(alen <= sizeof(actual));
    pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
    CHECK(
        ref_field(&ref, 1, e.wire) && ref_field(&ref, 2, sl.mapping) &&
        ref_field(&ref, 3, sl.address)
    );
    if (sl.function) {
      uint8_t line[64];
      pb_ostream_t lref = pb_ostream_from_buffer(line, sizeof(line));
      CHECK(ref_field(&lref, 1, sl.function) && ref_field(&lref, 2, (uint64_t)sl.line));
      CHECK(
          pb_encode_tag(&ref, PB_WT_STRING, 4) &&
          pb_encode_string(&ref, line, lref.bytes_written)
      );
    }
    CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
  }
  const uint32_t empty = UINT32_MAX;
  stored_label labels[] = {
      {UINT32_MAX - 1, 0, 0, 0, 0},
      {UINT32_MAX - 1, UINT32_MAX - 2, 0, 0, 0},
      {UINT32_MAX - 1, 0, 0, 1, 0},
      {UINT32_MAX - 1, 0, UINT32_MAX - 2, 1, 0},
      {UINT32_MAX - 1, 0, UINT32_MAX - 2, 1, INT64_MIN},
      {UINT32_MAX - 1, 0, 0, 1, INT64_MAX}
  };
  for (size_t i = 0; i < sizeof(labels) / sizeof(*labels); ++i) {
    uint8_t actual[MAX_LABEL_WIRE_BYTES], expected[64];
    size_t alen = (size_t)(encode_label_wire(actual, &labels[i], empty) - actual);
    CHECK(alen <= sizeof(actual));
    CHECK(alen == label_wire_size(&labels[i], empty));
    pb_ostream_t ref = pb_ostream_from_buffer(expected, sizeof(expected));
    CHECK(ref_label(&ref, &labels[i], empty));
    CHECK(alen == ref.bytes_written && !memcmp(actual, expected, alen));
  }
}
static void check_sample_diff(
    size_t num_values,
    size_t num_labels,
    size_t num_frames,
    int has_timestamp,
    int expect_fast
) {
  ddc_profile_value_type *types = calloc(num_values, sizeof(*types));
  stored_label *ls = num_labels ? calloc(num_labels, sizeof(*ls)) : NULL;
  int64_t *values = calloc(num_values, sizeof(*values));
  CHECK(types && values && (!num_labels || ls));
  for (size_t i = 0; i < num_values; ++i) {
    types[i] = (ddc_profile_value_type){{"cpu", 3}, {"ns", 2}};
    values[i] = INT64_MIN;
  }
  ddc_profile *p = NULL;
  CHECK(ddc_profile_create(types, num_values, NULL, &p) == DDC_PROFILE_OK);
  uint8_t packed[MAX_VARINT32_BYTES * DDC_PROFILE_MAX_STACK_DEPTH];
  uint8_t *pend = packed;
  for (size_t i = 0; i < num_frames; ++i) pend = pack_frame(pend, UINT32_MAX - 1);
  ddc_profile_id stack_id = 0, labels_id = 0;
  CHECK(intern(p, STACK, packed, (size_t)(pend - packed), &stack_id) == DDC_PROFILE_OK);
  for (size_t i = 0; i < num_labels; ++i) {
    ls[i] = (stored_label){UINT32_MAX - 1, 0, UINT32_MAX - 2, 1, INT64_MIN};
  }
  CHECK(
      intern(p, LABELS, ls, num_labels * sizeof(stored_label), &labels_id) ==
      DDC_PROFILE_OK
  );
  CHECK(
      ddc_profile_record(
          p, stack_id, labels_id, values, num_values, has_timestamp, INT64_MIN
      ) == DDC_PROFILE_OK
  );
  const observation *o = (const observation *)p->observations;
  const uint32_t ts_wire = UINT32_MAX - 1;
  const uint32_t empty = UINT32_MAX;
  /* Build independent nanopb reference for the exact same observation first so we
   * verify the raw-staging capture stays below STAGING_SIZE (no compress_chunk call).
   */
  uint8_t ref_body[STAGING_SIZE], ref_msg[STAGING_SIZE];
  pb_ostream_t body = pb_ostream_from_buffer(ref_body, sizeof(ref_body));
  if (num_frames) {
    CHECK(
        pb_encode_tag(&body, PB_WT_STRING, 1) &&
        pb_encode_string(&body, packed, (size_t)(pend - packed))
    );
  }
  for (size_t i = 0; i < num_values; ++i)
    CHECK(ref_field(&body, 2, (uint64_t)values[i]));
  for (size_t i = 0; i < num_labels; ++i) CHECK(ref_label(&body, &ls[i], empty));
  if (has_timestamp) {
    stored_label ts = {ts_wire, 0, 0, 1, INT64_MIN};
    CHECK(ref_label(&body, &ts, empty));
  }
  pb_ostream_t msg = pb_ostream_from_buffer(ref_msg, sizeof(ref_msg));
  CHECK(
      pb_encode_tag(&msg, PB_WT_STRING, 2) &&
      pb_encode_string(&msg, ref_body, body.bytes_written)
  );
  CHECK(msg.bytes_written < STAGING_SIZE);
  uint8_t staging[STAGING_SIZE];
  compressor c = {0};
  c.input = staging;
  CHECK(write_sample(&c, p, o, ts_wire, empty));
  bool fast = sample_fits_fast_buf(
      (size_t)(pend - packed), num_values, num_labels, has_timestamp != 0
  );
  CHECK(fast == (expect_fast != 0));
  if (fast) {
    CHECK(body.bytes_written <= SAMPLE_BUF_SIZE);
  }
  CHECK(c.used == msg.bytes_written && !memcmp(staging, ref_msg, c.used));
  ddc_profile_destroy(p);
  free(values);
  free(ls);
  free(types);
}
typedef struct {
  size_t bytes;
  size_t calls;
  size_t fail_on_call;
} sink_state;
static ddc_profile_status counting_sink(
    void *context, const uint8_t *bytes, size_t size
) {
  (void)bytes;
  sink_state *st = context;
  ++st->calls;
  if (st->fail_on_call && st->calls == st->fail_on_call) {
    return DDC_PROFILE_OUTPUT;
  }
  st->bytes += size;
  return DDC_PROFILE_OK;
}
static void stream_sample_crossing_staging(void) {
  /* 9000 negative numeric labels (~153 KiB) exceed the 128 KiB Zstd windowLog=17
   * block size in a single Sample, forcing mid-sample Zstd flushes to the sink and
   * exercising mid-sample DDC_PROFILE_OUTPUT propagation + clean retry. */
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  CHECK(ddc_profile_create(&type, 1, NULL, &p) == DDC_PROFILE_OK);
  ddc_profile_id key = 0, stack = 0, labels = 0;
  CHECK(
      ddc_profile_intern_string(p, (ddc_profile_string_view){"k", 1}, &key) ==
      DDC_PROFILE_OK
  );
  const size_t count = 9000;
  ddc_profile_label *many = calloc(count, sizeof(*many));
  CHECK(many != NULL);
  for (size_t i = 0; i < count; ++i) {
    many[i] = (ddc_profile_label){
        .key = key, .num = INT64_MIN + (int64_t)(i * 2654435761ULL), .is_numeric = 1
    };
  }
  CHECK(ddc_profile_intern_labels(p, many, count, &labels) == DDC_PROFILE_OK);
  free(many);
  CHECK(ddc_profile_intern_stack(p, NULL, 0, &stack) == DDC_PROFILE_OK);
  int64_t value = 1;
  CHECK(ddc_profile_record(p, stack, labels, &value, 1, 0, 0) == DDC_PROFILE_OK);
  sink_state fail = {0, 0, 1};
  CHECK(ddc_profile_serialize(p, 0, 1, counting_sink, &fail) == DDC_PROFILE_OUTPUT);
  CHECK(fail.calls == 1);
  sink_state ok = {0, 0, 0};
  CHECK(ddc_profile_serialize(p, 0, 1, counting_sink, &ok) == DDC_PROFILE_OK);
  CHECK(ok.calls > 1 && ok.bytes > 0);
  ddc_profile_destroy(p);
}
static ddc_profile_status discard(void *context, const uint8_t *bytes, size_t size) {
  (void)bytes;
  *(size_t *)context += size;
  return DDC_PROFILE_OK;
}
static void configuration_growth(void) {
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  CHECK(ddc_profile_create(&type, 1, NULL, &p) == DDC_PROFILE_OK);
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
  CHECK(cached->k.size == 1);
  CHECK(*(const uint8_t *)cached->k.data == 1);
  ++location.address;
  CHECK(ddc_profile_intern_location(p, &location, &other) == DDC_PROFILE_OK);
  CHECK(ddc_profile_intern_stack(p, &other, 1, &other) == DDC_PROFILE_OK);
  CHECK(ddc_profile_record(p, other, labels, &value, 1, 1, 1) == DDC_PROFILE_OK);
  CHECK(ddc_profile_serialize(p, 0, 1, discard, &bytes) == DDC_PROFILE_OK);
  CHECK(lookup(p, frame, LOCATION)->wire == 1);
  ddc_profile_destroy(p);
}
int main(void) {
  differential_metadata_and_labels();
  /* Exact worst-case fast-path Sample (256 max frames, 64 INT64_MIN values, 64 labels +
   * ts). */
  check_sample_diff(64, 64, DDC_PROFILE_MAX_STACK_DEPTH, 1, 1);
  /* Empty stack, 0 labels, no timestamp (fast path). */
  check_sample_diff(1, 0, 0, 0, 1);
  /* >64 values with 0 labels: fits fast-path buffer via exact worst-case bound. */
  check_sample_diff(65, 0, DDC_PROFILE_MAX_STACK_DEPTH, 1, 1);
  /* >64 values with 0 labels exceeding SAMPLE_BUF_SIZE: streaming path, no timestamp.
   */
  check_sample_diff(250, 0, DDC_PROFILE_MAX_STACK_DEPTH, 0, 0);
  /* Oversized streaming Sample (>64 values and >64 labels), with and without ts. */
  check_sample_diff(70, 80, DDC_PROFILE_MAX_STACK_DEPTH, 1, 0);
  check_sample_diff(70, 80, DDC_PROFILE_MAX_STACK_DEPTH, 0, 0);
  stream_sample_crossing_staging();
  configuration_growth();
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  CHECK(ddc_profile_create(&type, 1, NULL, &p) == DDC_PROFILE_OK);
  /* Synthetic wire IDs cover all widths without millions of metadata entries. */
  uint32_t ids[] = {
      1, 127, 128, 16383, 16384, 2097151, 2097152, 268435455, 268435456, UINT32_MAX - 1
  };
  uint8_t encoded[64], expected[64];
  uint8_t *end = encoded;
  for (size_t i = 0; i < sizeof(ids) / sizeof(*ids); i++) end = pack_frame(end, ids[i]);
  pb_ostream_t reference = pb_ostream_from_buffer(expected, sizeof(expected));
  for (size_t i = 0; i < sizeof(ids) / sizeof(*ids); i++)
    CHECK(pb_encode_varint(&reference, ids[i]));
  CHECK(reference.bytes_written == (size_t)(end - encoded));
  CHECK(!memcmp(encoded, expected, reference.bytes_written));
  check_payload(p, ids, sizeof(ids) / sizeof(*ids));
  check_payload(p, NULL, 0);
  uint32_t wide[] = {UINT32_MAX - 1, 268435456};
  check_payload(p, wide, 2);
  ddc_profile_destroy(p);
  puts("stack and wire encoding: widths, bounds and nanopb differential checks passed");
  return 0;
}
