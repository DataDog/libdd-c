/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ddc/profiling_helpers.h"
#include "zstd.h"
#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      exit(1);                                                \
    }                                                         \
  } while (0)
#define OK(x) CHECK((x) == DDC_PROFILE_OK)
typedef struct {
  size_t calls, live, peak, fail, frees, reject_below;
} allocation;
static void *test_alloc(void *ctx, size_t n) {
  allocation *a = ctx;
  ++a->calls;
  if ((a->fail && a->calls == a->fail) || n < a->reject_below) return NULL;
  void *p = malloc(n);
  if (p) {
    a->live += n;
    if (a->live > a->peak) a->peak = a->live;
  }
  return p;
}
static void test_free(void *ctx, void *p, size_t n) {
  allocation *a = ctx;
  ++a->frees;
  CHECK(a->live >= n);
  a->live -= n;
  free(p);
}
typedef struct {
  uint8_t *bytes;
  size_t n, cap, calls;
  int fail;
} buffer;
static ddc_profile_status sink(void *ctx, const uint8_t *v, size_t n) {
  buffer *b = ctx;
  ++b->calls;
  CHECK(n <= 16384);
  if (b->fail > 0 || (b->fail < 0 && b->calls == (size_t)-b->fail))
    return DDC_PROFILE_OUTPUT;
  if (b->n + n > b->cap) {
    b->cap = (b->n + n) * 2;
    b->bytes = realloc(b->bytes, b->cap);
    CHECK(b->bytes);
  }
  memcpy(b->bytes + b->n, v, n);
  b->n += n;
  return DDC_PROFILE_OK;
}
/* Independent, minimal protobuf wire decoder, not the nanopb encoder under test. */
typedef struct {
  const uint8_t *p, *end;
} view;
typedef struct {
  unsigned tag;
  uint64_t number;
  view bytes;
} field;
static uint64_t varint(view *v) {
  uint64_t n = 0;
  unsigned shift = 0;
  for (;;) {
    CHECK(v->p < v->end && shift < 70);
    uint8_t b = *v->p++;
    n |= (uint64_t)(b & 127) << shift;
    if (!(b & 128)) return n;
    shift += 7;
  }
}
static int next(view *v, field *f) {
  if (v->p == v->end) return 0;
  uint64_t t = varint(v);
  f->tag = (unsigned)(t >> 3);
  f->number = 0;
  f->bytes = (view){NULL, NULL};
  switch (t & 7) {
    case 0:
      f->number = varint(v);
      break;
    case 2: {
      uint64_t n = varint(v);
      CHECK(n <= (uint64_t)(v->end - v->p));
      f->bytes = (view){v->p, v->p + (size_t)n};
      v->p += (size_t)n;
      break;
    }
    default:
      CHECK(0);
  }
  return 1;
}
static uint64_t number(view v, unsigned tag) {
  field f;
  while (next(&v, &f))
    if (f.tag == tag) return f.number;
  return 0;
}
static view sub(view v, unsigned tag) {
  field f;
  while (next(&v, &f))
    if (f.tag == tag) return f.bytes;
  return (view){NULL, NULL};
}
static size_t fields(view v, unsigned tag) {
  size_t n = 0;
  field f;
  while (next(&v, &f)) n += f.tag == tag;
  return n;
}
static int text(view v, const char *s) {
  return (size_t)(v.end - v.p) == strlen(s) && !memcmp(v.p, s, strlen(s));
}
static view string_at(view profile, uint64_t index) {
  field f;
  while (next(&profile, &f))
    if (f.tag == 6 && index-- == 0) return f.bytes;
  CHECK(0);
  return profile;
}
static view decode(buffer *b, uint8_t **storage) {
  CHECK(b->n >= 4 && !memcmp(b->bytes, "\x28\xb5\x2f\xfd", 4));
  size_t cap = 32 * 1024 * 1024;
  *storage = malloc(cap);
  CHECK(*storage);
  size_t n = ZSTD_decompress(*storage, cap, b->bytes, b->n);
  if (ZSTD_isError(n)) fprintf(stderr, "decompress: %s\n", ZSTD_getErrorName(n));
  CHECK(!ZSTD_isError(n));
  return (view){*storage, *storage + n};
}
static ddc_profile_id str(ddc_profile *p, const char *s) {
  ddc_profile_id id = 0;
  OK(ddc_profile_intern_string(p, ddc_profile_string_view_from_cstr(s), &id));
  return id;
}
static void string_views(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {
      ddc_profile_string_view_from_cstr("cpu"), ddc_profile_string_view_from_cstr("ns")
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  char bytes[] = {'a', '\0', 'b'};
  ddc_profile_string_view prefix = ddc_profile_string_view_from_cstr(bytes);
  CHECK(prefix.ptr == bytes && prefix.len == 1);
  ddc_profile_id short_id, full_id, again;
  OK(ddc_profile_intern_string(p, prefix, &short_id));
  OK(ddc_profile_intern_string(
      p, (ddc_profile_string_view){bytes, sizeof(bytes)}, &full_id
  ));
  CHECK(short_id != full_id);
  bytes[2] = 'c';
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"a\0b", 3}, &again));
  CHECK(again == full_id);
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"a", 1}, &again));
  CHECK(again == short_id);
  size_t calls = a.calls;
  again = UINT64_MAX;
  CHECK(
      ddc_profile_intern_string(p, (ddc_profile_string_view){NULL, 1}, &again) ==
      DDC_PROFILE_INVALID
  );
  CHECK(again == UINT64_MAX && a.calls == calls);
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){NULL, 0}, &again));
  CHECK(again == 0);
  ddc_profile_string_view empty = ddc_profile_string_view_from_cstr("");
  CHECK(empty.ptr && empty.len == 0);
  OK(ddc_profile_intern_string(p, empty, &again));
  CHECK(again == 0 && a.calls == calls);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void check_mapping_flags(ddc_profile *p, unsigned expected) {
  buffer b = {0};
  OK(ddc_profile_serialize(p, 0, 0, sink, &b));
  uint8_t *storage = NULL;
  view profile = decode(&b, &storage);
  view mapping = sub(profile, 3);
  CHECK(number(mapping, 7) == ((expected & 1) != 0));
  CHECK(number(mapping, 8) == ((expected & 2) != 0));
  CHECK(number(mapping, 9) == ((expected & 4) != 0));
  CHECK(number(mapping, 10) == 0);
  free(storage);
  free(b.bytes);
}
static void mapping_flags(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 0, &allocator, &p));
  for (int generation = 0; generation < 2; ++generation) {
    ddc_profile_id name = str(p, "work"), file = str(p, "work.c");
    ddc_profile_mapping m = {0, 4096, 0, 0, 0};
    ddc_profile_id mapping, function, location;
    OK(ddc_profile_intern_mapping(p, &m, &mapping));
    check_mapping_flags(p, 0);
    ddc_profile_function f = {name, 0, file, 1};
    OK(ddc_profile_intern_function(p, &f, &function));
    ddc_profile_location l = {mapping, function, 1, 2};
    CHECK(ddc_profile_intern_location(p, &l, NULL) == DDC_PROFILE_INVALID);
    check_mapping_flags(p, 0);
    l.function = 0;
    OK(ddc_profile_intern_location(p, &l, &location));
    check_mapping_flags(p, 0);
    for (unsigned i = 0; i < 3; ++i) {
      f = (ddc_profile_function){0, i == 0 ? name : 0, i == 1 ? file : 0, 0};
      OK(ddc_profile_intern_function(p, &f, &function));
      l = (ddc_profile_location){mapping, function, i + 2, i == 2 ? 3 : 0};
      OK(ddc_profile_intern_location(p, &l, &location));
      ddc_profile_location aliased = l;
      OK(ddc_profile_intern_location(p, &aliased, &aliased.function));
      CHECK(aliased.function == location);
      check_mapping_flags(p, (1u << (i + 1)) - 1);
      ddc_profile_id again;
      OK(ddc_profile_intern_mapping(p, &m, &again));
      CHECK(again == mapping);
      check_mapping_flags(p, (1u << (i + 1)) - 1);
    }
    OK(ddc_profile_reset(p));
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void semantics(const char *output) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type types[] = {
      {{"cpu-time", sizeof("cpu-time") - 1},
       {"nanoseconds", sizeof("nanoseconds") - 1}},
      {{"wall-time", sizeof("wall-time") - 1},
       {"nanoseconds", sizeof("nanoseconds") - 1}}
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 2, NULL, 10000000, &allocator, &p));
  ddc_profile_id filename = str(p, "native.dll"), build = str(p, "ABCDEF01234567891"),
                 name = str(p, "Worker"), file = str(p, "worker.cpp");
  ddc_profile_mapping m = {0x140000000ULL, 0x140100000ULL, 4096, filename, build};
  ddc_profile_id mapping = 0;
  OK(ddc_profile_intern_mapping(p, &m, &mapping));
  ddc_profile_mapping m2 = m;
  ++m2.memory_start;
  ++m2.memory_limit;
  ddc_profile_id other = 0;
  OK(ddc_profile_intern_mapping(p, &m2, &other));
  CHECK(other != mapping);
  ddc_profile_function f = {name, name, file, 42};
  ddc_profile_id function = 0;
  OK(ddc_profile_intern_function(p, &f, &function));
  ddc_profile_location l = {mapping, function, 0x123456789ULL, 43};
  ddc_profile_id location = 0;
  OK(ddc_profile_intern_location(p, &l, &location));
  ddc_profile_id locs[] = {location, location};
  ddc_profile_id stack = 0, stack2 = 0, labels = 0;
  OK(ddc_profile_intern_stack(p, locs, 2, &stack));
  OK(ddc_profile_intern_stack(p, locs, 1, &stack2));
  CHECK(stack != stack2);
  ddc_profile_label ls[6] = {{0}};
  ls[0].key = str(p, "process_id");
  ls[0].str = str(p, "123");
  ls[1].key = str(p, "thread id");
  ls[1].num = 0;
  ls[1].is_numeric = 1;
  ls[1].num_unit = str(p, "count");
  ls[2].key = str(p, "rum.view_id");
  ls[2].str = str(p, "view-1");
  ls[3].key = str(p, "empty");
  ls[4].key = str(p, "zero");
  ls[4].is_numeric = 1;
  ls[5].key = str(p, "nonzero");
  ls[5].is_numeric = 1;
  ls[5].num = 7;
  OK(ddc_profile_intern_labels(p, ls, 6, &labels));
  ddc_profile_id again = 0;
  OK(ddc_profile_intern_labels(p, ls, 6, &again));
  CHECK(again == labels);
  int64_t values[] = {7, 11};
  OK(ddc_profile_record(p, stack, labels, values, 2, 1, 0));
  OK(ddc_profile_record(p, stack, labels, values, 2, 1, 1234567890123456789LL));
  OK(ddc_profile_record(p, stack, labels, values, 2, 1, 1234567890123456789LL));
  OK(ddc_profile_record(p, stack, labels, values, 2, 0, 0));
  OK(ddc_profile_record(p, stack, labels, values, 2, 0, 0));
  size_t calls = a.calls;
  OK(ddc_profile_record(p, stack, labels, values, 2, 0, 0));
  CHECK(calls == a.calls);
  CHECK(ddc_profile_record(p, stack, labels, values, 1, 0, 0) == DDC_PROFILE_INVALID);
  buffer b = {0};
  OK(ddc_profile_serialize(p, 1000000000, 2000000000, sink, &b));
  uint8_t *decoded = NULL;
  view profile = decode(&b, &decoded);
  CHECK(
      number(profile, 9) == 1000000000 && number(profile, 10) == 1000000000 &&
      number(profile, 12) == 10000000
  );
  CHECK(
      fields(profile, 1) == 2 && fields(profile, 2) == 4 && fields(profile, 3) == 2 &&
      fields(profile, 4) == 1 && fields(profile, 5) == 1
  );
  view mt = sub(profile, 3);
  CHECK(
      number(mt, 2) == m.memory_start && number(mt, 3) == m.memory_limit &&
      number(mt, 4) == 4096
  );
  CHECK(text(string_at(profile, number(mt, 5)), "native.dll"));
  CHECK(text(string_at(profile, number(mt, 6)), "ABCDEF01234567891"));
  CHECK(number(mt, 7) == 1 && number(mt, 8) == 1 && number(mt, 9) == 1);
  view mappings = profile;
  field mapped;
  while (next(&mappings, &mapped))
    if (mapped.tag == 3 && number(mapped.bytes, 1) != number(mt, 1)) {
      CHECK(number(mapped.bytes, 7) == 0);
      CHECK(number(mapped.bytes, 8) == 0 && number(mapped.bytes, 9) == 0);
    }
  view fn = sub(profile, 5);
  CHECK(text(string_at(profile, number(fn, 2)), "Worker"));
  CHECK(number(fn, 2) == number(fn, 3));
  CHECK(text(string_at(profile, number(fn, 4)), "worker.cpp"));
  CHECK(number(fn, 5) == 42);
  view lc = sub(profile, 4);
  CHECK(number(lc, 2) == number(mt, 1) && number(lc, 3) == l.address);
  CHECK(number(sub(lc, 4), 2) == 43);
  CHECK(text(string_at(profile, number(sub(profile, 11), 1)), "cpu-time"));
  view iter = profile;
  field sf;
  size_t sample = 0;
  while (next(&iter, &sf))
    if (sf.tag == 2) {
      CHECK(fields(sf.bytes, 1) == 1 && fields(sf.bytes, 2) == 2);
      view packed = sub(sf.bytes, 1);
      CHECK(packed.p != NULL);
      CHECK(varint(&packed) == number(lc, 1));
      CHECK(varint(&packed) == number(lc, 1) && packed.p == packed.end);
      CHECK(number(sf.bytes, 2) == (sample < 3 ? 7 : 21));
      CHECK(fields(sf.bytes, 3) == (sample < 3 ? 7 : 6));
      field label;
      view sit = sf.bytes;
      size_t timestamp_count = 0;
      while (next(&sit, &label))
        if (label.tag == 3) {
          view key = string_at(profile, number(label.bytes, 1));
          if (text(key, "end_timestamp_ns")) {
            CHECK(number(label.bytes, 3) == (sample == 0 ? 0 : 1234567890123456789ULL));
            CHECK(number(label.bytes, 3) != 0 || number(label.bytes, 4) != 0);
            CHECK(text(string_at(profile, number(label.bytes, 4)), ""));
            timestamp_count++;
          }
          if (text(key, "empty")) {
            CHECK(number(label.bytes, 2) != 0);
            CHECK(text(string_at(profile, number(label.bytes, 2)), ""));
          }
          if (text(key, "zero")) {
            CHECK(number(label.bytes, 3) == 0 && number(label.bytes, 4) != 0);
            CHECK(text(string_at(profile, number(label.bytes, 4)), ""));
          }
          if (text(key, "nonzero")) {
            CHECK(number(label.bytes, 3) == 7 && number(label.bytes, 4) == 0);
          }
          if (text(key, "thread id")) {
            CHECK(fields(label.bytes, 3) == 1 && number(label.bytes, 3) == 0);
            CHECK(text(string_at(profile, number(label.bytes, 4)), "count"));
          }
          if (text(key, "rum.view_id"))
            CHECK(text(string_at(profile, number(label.bytes, 2)), "view-1"));
        }
      CHECK(timestamp_count == (sample < 3 ? 1 : 0));
      sample++;
    }
  if (output) {
    FILE *fp = fopen(output, "wb");
    CHECK(fp);
    CHECK(fwrite(b.bytes, 1, b.n, fp) == b.n);
    fclose(fp);
  }
  free(decoded);
  // Failed output must not consume samples. Retry yields a complete frame.
  buffer failed = {0};
  failed.fail = 1;
  CHECK(ddc_profile_serialize(p, 0, 1, sink, &failed) == DDC_PROFILE_OUTPUT);
  b.n = 0;
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  profile = decode(&b, &decoded);
  CHECK(fields(profile, 2) == 4);
  free(decoded);
  size_t before = a.live;
  OK(ddc_profile_reset(p));
  CHECK(a.live == before);
  CHECK(ddc_profile_record(p, stack, labels, values, 2, 1, 0) == DDC_PROFILE_INVALID);
  CHECK(ddc_profile_intern_stack(p, &location, 1, &again) == DDC_PROFILE_INVALID);
  b.n = 0;
  OK(ddc_profile_serialize(p, 0, 0, sink, &b));
  profile = decode(&b, &decoded);
  CHECK(fields(profile, 2) == 0 && fields(profile, 4) == 0);
  CHECK(fields(profile, 6) == 4);
  free(decoded);
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  OK(ddc_profile_record(p, stack, labels, values, 2, 1, 0));
  for (int repeat = 0; repeat < 2; ++repeat) {
    b.n = 0;
    OK(ddc_profile_serialize(p, 0, 0, sink, &b));
    profile = decode(&b, &decoded);
    view timestamp = sub(sub(profile, 2), 3);
    CHECK(text(string_at(profile, number(timestamp, 1)), "end_timestamp_ns"));
    CHECK(number(timestamp, 3) == 0 && number(timestamp, 4) != 0);
    CHECK(text(string_at(profile, number(timestamp, 4)), ""));
    free(decoded);
    if (!repeat) str(p, "after-export");
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(b.bytes);
}
static void boundaries(void) {
  ddc_profile_value_type type = {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, NULL, &p));
  ddc_profile_id stack = 0, labels = 0;
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  int64_t value = INT64_MAX;
  OK(ddc_profile_record(p, stack, labels, &value, 1, 0, 0));
  value = 1;
  OK(ddc_profile_record(p, stack, labels, &value, 1, 0, 0));
  for (int i = 0; i < 10000; i++)
    OK(ddc_profile_record(p, stack, labels, &value, 1, 1, i));
  buffer b = {0};
  OK(ddc_profile_serialize(p, 0, 10000, sink, &b));
  uint8_t *bytes;
  view v = decode(&b, &bytes);
  CHECK(fields(v, 2) == 10001 && number(sub(v, 2), 2) == INT64_MAX);
  free(bytes);
  free(b.bytes);
  // Metadata much larger than the encoder/compressor staging block.
  char *long_string = malloc(100000);
  CHECK(long_string);
  for (size_t i = 0; i < 100000; i++) long_string[i] = (char)('a' + i % 26);
  ddc_profile_id id = 0;
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){long_string, 100000}, &id));
  free(long_string);
  b = (buffer){0};
  OK(ddc_profile_serialize(p, 0, 10000, sink, &b));
  v = decode(&b, &bytes);
  CHECK(fields(v, 2) == 10001);
  free(bytes);
  free(b.bytes);
  ddc_profile_destroy(p);
}
static void warmed_record_and_negative_saturation(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  ddc_profile_id stack = 0, labels = 0;
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  int64_t value = 1;
  OK(ddc_profile_record(p, stack, labels, &value, 1, 1, 0));
  size_t calls = a.calls;
  for (int i = 1; i < 16; ++i) {
    OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
    OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
    OK(ddc_profile_record(p, stack, labels, &value, 1, 1, i));
  }
  CHECK(a.calls == calls);
  OK(ddc_profile_reset(p));
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  value = INT64_MIN;
  OK(ddc_profile_record(p, stack, labels, &value, 1, 0, 0));
  value = -1;
  OK(ddc_profile_record(p, stack, labels, &value, 1, 0, 0));
  buffer b = {0};
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  uint8_t *bytes = NULL;
  view profile = decode(&b, &bytes);
  CHECK(number(sub(profile, 2), 2) == (uint64_t)INT64_MIN);
  free(bytes);
  free(b.bytes);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void failed_insert_retries(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  char large[8000];
  ddc_profile_id id, again;
  for (int i = 0; i < 2; i++) {
    memset(large, 'a' + i, sizeof(large));
    OK(ddc_profile_intern_string(
        p, (ddc_profile_string_view){large, sizeof(large)}, &id
    ));
  }
  memset(large, 'x', sizeof(large));
  size_t live = a.live;
  /* A payload allocation that repeatedly fails must not leak or alter IDs. */
  for (int i = 0; i < 100; i++) {
    a.fail = a.calls + 1;
    CHECK(
        ddc_profile_intern_string(
            p, (ddc_profile_string_view){large, sizeof(large)}, &again
        ) == DDC_PROFILE_NOMEM
    );
    CHECK(a.live == live);
  }
  a.fail = 0;
  OK(ddc_profile_intern_string(
      p, (ddc_profile_string_view){large, sizeof(large)}, &again
  ));
  ddc_profile_function f = {id, id, again, 0};
  ddc_profile_id function;
  OK(ddc_profile_intern_function(p, &f, &function));
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void rejected_table_growth(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  ddc_profile_id stable = str(p, "stable"), id;
  /* Allow fitted payloads, but reject small allocations such as table growth.
   * Fill until an insertion needs a larger map, while entry capacity is spare. */
  a.reject_below = 256 * 1024;
  for (int i = 0;; i++) {
    char value[32];
    snprintf(value, sizeof(value), "value-%d", i);
    ddc_profile_status status =
        ddc_profile_intern_string(p, ddc_profile_string_view_from_cstr(value), &id);
    if (status == DDC_PROFILE_NOMEM) break;
    CHECK(status == DDC_PROFILE_OK && i < 1024);
  }
  size_t live = a.live;
  char *large = malloc(2 * 1024 * 1024);
  CHECK(large);
  memset(large, 'x', 2 * 1024 * 1024);
  for (size_t i = 0; i < 64; i++) {
    size_t n = 512 * 1024 + i * 16384;
    CHECK(
        ddc_profile_intern_string(p, (ddc_profile_string_view){large, n}, &id) ==
        DDC_PROFILE_NOMEM
    );
    CHECK(a.live == live); /* every failed fitted block must be released */
  }
  a.reject_below = 0;
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){large, 512 * 1024}, &id));
  ddc_profile_function f = {stable, id, 0, 0};
  ddc_profile_id function;
  OK(ddc_profile_intern_function(p, &f, &function));
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(large);
}
static void failures(void) {
  // Fail each allocation in a cold fixture; all successful IDs remain usable,
  // failed calls can retry, no allocations escape destroy (including growth).
  for (size_t fail = 1; fail < 35; fail++) {
    allocation a = {0};
    a.fail = fail;
    ddc_profile_allocator allocator = {&a, test_alloc, test_free};
    ddc_profile_value_type type = {
        {"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}
    };
    ddc_profile *p = NULL;
    ddc_profile_status status = ddc_profile_create(&type, 1, NULL, 1, &allocator, &p);
    if (status == DDC_PROFILE_OK) {
      ddc_profile_id stack = 0, labels = 0, id = 0;
      for (int i = 0; i < 100; i++) {
        char text[32];
        snprintf(text, sizeof(text), "string-%d", i);
        ddc_profile_status st =
            ddc_profile_intern_string(p, ddc_profile_string_view_from_cstr(text), &id);
        CHECK(st == DDC_PROFILE_OK || st == DDC_PROFILE_NOMEM);
      }
      status = ddc_profile_intern_stack(p, NULL, 0, &stack);
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      if (status != DDC_PROFILE_OK) OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
      status = ddc_profile_intern_labels(p, NULL, 0, &labels);
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      if (status != DDC_PROFILE_OK) OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
      int64_t value = 1;
      for (int i = 0; i < 100; i++) {
        status = ddc_profile_record(p, stack, labels, &value, 1, 1, i);
        CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      }
      buffer b = {0};
      status = ddc_profile_serialize(p, 0, 1, sink, &b);
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      a.fail = 0;
      b.n = 0;
      OK(ddc_profile_serialize(p, 0, 1, sink, &b));
      free(b.bytes);
      ddc_profile_destroy(p);
    } else
      CHECK(status == DDC_PROFILE_NOMEM && p == NULL);
    CHECK(a.live == 0);
  }
}
static void packed_stacks(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {
      {"cpu-time", sizeof("cpu-time") - 1}, {"nanoseconds", sizeof("nanoseconds") - 1}
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  ddc_profile_id locations[256], ids[DDC_PROFILE_MAX_STACK_DEPTH], stack = 0,
                                                                   labels = 0;
  for (size_t i = 0; i < 256; i++) {
    ddc_profile_location location = {0};
    location.address = 1000 + i;
    OK(ddc_profile_intern_location(p, &location, &locations[i]));
  }
  for (size_t i = 0; i < DDC_PROFILE_MAX_STACK_DEPTH; i++) ids[i] = locations[i % 256];
  OK(ddc_profile_intern_stack(p, ids, DDC_PROFILE_MAX_STACK_DEPTH, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  int64_t value = -1;
  for (size_t pass = 0; pass < 2; pass++) {
    for (size_t i = 0; i < 100; i++)
      OK(ddc_profile_record(p, stack, labels, &value, 1, 1, (int64_t)(pass * 100 + i)));
    buffer b = {0};
    OK(ddc_profile_serialize(p, 0, 2, sink, &b));
    uint8_t *storage = NULL;
    view profile = decode(&b, &storage), iter = profile;
    uint64_t wire_ids[256] = {0};
    field f;
    while (next(&iter, &f)) {
      if (f.tag != 4) continue;
      uint64_t address = number(f.bytes, 3);
      if (address >= 1000 && address < 1256)
        wire_ids[address - 1000] = number(f.bytes, 1);
    }
    CHECK(wire_ids[255] >= 128);
    iter = profile;
    size_t samples = 0;
    while (next(&iter, &f)) {
      if (f.tag != 2) continue;
      CHECK(fields(f.bytes, 1) == 1 && number(f.bytes, 2) == UINT64_MAX);
      view packed = sub(f.bytes, 1);
      CHECK(
          packed.p != NULL &&
          (size_t)(packed.end - packed.p) > DDC_PROFILE_MAX_STACK_DEPTH
      );
      for (size_t i = 0; i < DDC_PROFILE_MAX_STACK_DEPTH; i++)
        CHECK(wire_ids[i % 256] && varint(&packed) == wire_ids[i % 256]);
      CHECK(packed.p == packed.end);
      ++samples;
    }
    CHECK(samples == (pass + 1) * 100);
    free(storage);
    free(b.bytes);
    for (size_t i = 0; i < 700; i++) {
      ddc_profile_location location = {0};
      location.address = 100000 + i;
      ddc_profile_id unused = 0;
      OK(ddc_profile_intern_location(p, &location, &unused));
    }
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void export_reset(ddc_profile *p, buffer *b) {
  b->n = 0;
  OK(ddc_profile_serialize(p, 0, 1, sink, b));
  OK(ddc_profile_reset(p));
}
static void normal_profile(ddc_profile *p) {
  ddc_profile_id filename = str(p, "module.dll"), name = str(p, "stable-symbol");
  ddc_profile_mapping m = {0, 1000, 0, filename, filename};
  ddc_profile_function f = {name, name, filename, 42};
  ddc_profile_id mapping, function, location, stack, labels;
  OK(ddc_profile_intern_mapping(p, &m, &mapping));
  OK(ddc_profile_intern_function(p, &f, &function));
  ddc_profile_location l = {mapping, function, 100, 43};
  OK(ddc_profile_intern_location(p, &l, &location));
  OK(ddc_profile_intern_stack(p, &location, 1, &stack));
  ddc_profile_label ls = {name, filename, 0, 0, 0};
  OK(ddc_profile_intern_labels(p, &ls, 1, &labels));
  int64_t values[] = {7, 11};
  for (int i = 0; i < 200; i++) {
    OK(ddc_profile_record(p, stack, labels, values, 2, 1, i));
    OK(ddc_profile_record(p, stack, labels, values, 2, 0, 0));
  }
}
static void warmed_cycles_and_spike(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type types[] = {
      {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}},
      {{"wall", sizeof("wall") - 1}, {"ns", sizeof("ns") - 1}}
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 2, NULL, 1, &allocator, &p));
  buffer b = {0};
  normal_profile(p);
  export_reset(p, &b);
  size_t baseline = a.live, calls = a.calls, frees = a.frees;
  for (int i = 0; i < 8; i++) {
    normal_profile(p);
    CHECK(a.calls == calls && a.frees == frees); /* ingestion */
    export_reset(p, &b);
    CHECK(a.calls == calls && a.frees == frees && a.live == baseline);
  }
  ddc_profile_id stack, labels;
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
  int64_t values[] = {1, 2};
  for (int i = 0; i < 100000; i++)
    OK(ddc_profile_record(p, stack, labels, values, 2, 1, i));
#ifndef DDC_PROFILE_TEST_COLLISIONS
  /* The all-hashes-identical table deliberately cannot model huge cardinality. */
  for (int i = 0; i < 10000; i++) {
    ddc_profile_location l = {0};
    l.address = (uint64_t)i;
    ddc_profile_id location;
    OK(ddc_profile_intern_location(p, &l, &location));
  }
#endif
  export_reset(p, &b);
  size_t spike = a.live;
  CHECK(spike > baseline + 4000000);
  for (int i = 0; i < 2; i++) {
    normal_profile(p);
    export_reset(p, &b);
    CHECK(a.live == spike);
  }
  normal_profile(p);
  export_reset(p, &b); /* third normal completed cycle retires spike demand */
  CHECK(a.live < baseline + 200000);
  normal_profile(p);
  export_reset(p, &b); /* reacquire modest floors, then no further churn */
  calls = a.calls;
  frees = a.frees;
  for (int i = 0; i < 5; i++) {
    normal_profile(p);
    export_reset(p, &b);
    CHECK(a.calls == calls && a.frees == frees);
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(b.bytes);
}
static void string_cycles(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  char payload[70000];
  memset(payload, 'x', sizeof(payload));
  ddc_profile_id old, id;
  OK(ddc_profile_intern_string(
      p, (ddc_profile_string_view){payload, sizeof(payload)}, &old
  ));
  buffer b = {0};
  export_reset(p, &b);
  size_t retained = a.live;
  for (int i = 0; i < 12; i++) {
    if (i % 3) {
      b.n = 0;
      b.fail = i % 3 == 1;
      CHECK(
          ddc_profile_serialize(p, 0, 1, sink, &b) ==
          (b.fail ? DDC_PROFILE_OUTPUT : DDC_PROFILE_OK)
      );
      if (!b.fail) {
        b.n = 0;
        OK(ddc_profile_serialize(p, 0, 1, sink, &b));
      }
    }
    size_t calls = a.calls;
    OK(ddc_profile_reset(p));
    CHECK(a.calls == calls && a.live == retained);
  }
  b.fail = 0;
  /* Retained strings are emitted only when interned in the current generation. */
  b.n = 0;
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  uint8_t *storage;
  view v = decode(&b, &storage);
  CHECK(fields(v, 6) == 3 && fields(v, 2) == 0);
  free(storage);
  OK(ddc_profile_reset(p));
  size_t calls = a.calls;
  a.fail = calls + 1;
  OK(ddc_profile_intern_string(
      p, (ddc_profile_string_view){payload, sizeof(payload)}, &id
  ));
  CHECK(a.calls == calls && id != old);
  a.fail = 0;
  ddc_profile_function stale = {old, 0, 0, 0};
  CHECK(ddc_profile_intern_function(p, &stale, &old) == DDC_PROFILE_INVALID);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(b.bytes);
}
static void clear_strings(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type types[] = {{{"cpu", 3}, {"ns", 2}}, {{"wall", 4}, {"ns", 2}}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 2, NULL, 7, &allocator, &p));
  CHECK(ddc_profile_clear_strings(NULL) == DDC_PROFILE_INVALID);
  size_t calls = a.calls, frees = a.frees, live = a.live;
  OK(ddc_profile_clear_strings(p));
  CHECK(a.calls == calls && a.frees > frees && a.live < live);
  frees = a.frees;
  live = a.live;
  OK(ddc_profile_clear_strings(p));
  CHECK(a.calls == calls && a.frees == frees && a.live == live);
  char payload[70000];
  memset(payload, 'x', sizeof(payload));
  ddc_profile_id id;
  OK(ddc_profile_intern_string(
      p, (ddc_profile_string_view){payload, sizeof(payload)}, &id
  ));
  calls = a.calls;
  frees = a.frees;
  live = a.live;
  CHECK(ddc_profile_clear_strings(p) == DDC_PROFILE_INVALID);
  CHECK(a.calls == calls && a.frees == frees && a.live == live);
  OK(ddc_profile_reset(p));
  normal_profile(p);
  ddc_profile_id old = str(p, "stable-symbol");
  buffer before = {0}, after = {0}, failed = {0};
  OK(ddc_profile_serialize(p, 0, 1, sink, &before));
  calls = a.calls;
  frees = a.frees;
  live = a.live;
  CHECK(ddc_profile_clear_strings(p) == DDC_PROFILE_INVALID);
  CHECK(a.calls == calls && a.frees == frees && a.live == live);
  failed.fail = 1;
  CHECK(ddc_profile_serialize(p, 0, 1, sink, &failed) == DDC_PROFILE_OUTPUT);
  CHECK(ddc_profile_clear_strings(p) == DDC_PROFILE_INVALID);
  OK(ddc_profile_serialize(p, 0, 1, sink, &after));
  CHECK(before.n == after.n && !memcmp(before.bytes, after.bytes, before.n));
  OK(ddc_profile_reset(p));
  calls = a.calls;
  live = a.live;
  a.fail = calls + 1;
  OK(ddc_profile_clear_strings(p));
  CHECK(a.calls == calls && a.live + sizeof(payload) < live);
  size_t cleared = a.live;
  OK(ddc_profile_clear_strings(p));
  CHECK(a.calls == calls && a.live == cleared);
  size_t sites = 0;
  for (size_t failure = 0; failure <= sites; failure++) {
    size_t start = a.calls;
    a.fail = failure ? start + failure : 0;
    id = UINT64_MAX;
    ddc_profile_status status =
        ddc_profile_intern_string(p, (ddc_profile_string_view){"retry", 5}, &id);
    if (!failure) {
      CHECK(status == DDC_PROFILE_OK);
      sites = a.calls - start;
      CHECK(sites > 0);
    } else {
      CHECK(status == DDC_PROFILE_NOMEM && id == UINT64_MAX);
      a.fail = 0;
      OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"retry", 5}, &id));
    }
    OK(ddc_profile_reset(p));
    calls = a.calls;
    OK(ddc_profile_clear_strings(p));
    CHECK(a.calls == calls && a.live == cleared);
  }
  for (int cycle = 0; cycle < 3; cycle++) {
    normal_profile(p);
    ddc_profile_function stale = {old, 0, 0, 0};
    CHECK(ddc_profile_intern_function(p, &stale, &id) == DDC_PROFILE_INVALID);
    after.n = 0;
    calls = a.calls;
    OK(ddc_profile_serialize(p, 0, 1, sink, &after));
    CHECK(a.calls == calls);
    CHECK(before.n == after.n && !memcmp(before.bytes, after.bytes, before.n));
    OK(ddc_profile_reset(p));
    calls = a.calls;
    OK(ddc_profile_clear_strings(p));
    CHECK(a.calls == calls && a.live == cleared);
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(before.bytes);
  free(after.bytes);
  free(failed.bytes);
}
#ifndef DDC_PROFILE_TEST_COLLISIONS
static void check_numeric_sums(buffer *b, size_t expected) {
  uint8_t *storage;
  view profile = decode(b, &storage), iter = profile;
  CHECK(fields(profile, 2) == expected);
  field sample;
  size_t count = 0;
  while (next(&iter, &sample)) {
    if (sample.tag != 2) continue;
    CHECK(fields(sample.bytes, 2) == 2 && fields(sample.bytes, 3) == 1);
    view values = sample.bytes;
    field value;
    size_t value_count = 0;
    while (next(&values, &value)) {
      if (value.tag != 2) continue;
      CHECK(value.number == (value_count++ ? 16 : 10));
    }
    view label = sub(sample.bytes, 3);
    CHECK(text(string_at(profile, number(label, 1)), "bucket"));
    CHECK(fields(label, 3) == 1 && number(label, 3) == ++count);
  }
  CHECK(count == expected);
  free(storage);
}
static void untimed_sum_growth_and_trim(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type types[] = {
      {{"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}},
      {{"wall", sizeof("wall") - 1}, {"ns", sizeof("ns") - 1}}
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 2, NULL, 1, &allocator, &p));
  buffer b = {0};
  int64_t first[] = {3, 5}, repeat[] = {7, 11};
  ddc_profile_id stack, labels;
  ddc_profile_label label = {0};
  label.is_numeric = 1;
  label.num = 1;
  /* Warm the same strings and normal untimed path used after the spike. */
  label.key = str(p, "bucket");
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, &label, 1, &labels));
  OK(ddc_profile_record(p, stack, labels, first, 2, 0, 0));
  OK(ddc_profile_record(p, stack, labels, repeat, 2, 0, 0));
  export_reset(p, &b);
  size_t normal = a.live;

  label.key = str(p, "bucket");
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  bool failed_growth = false;
  /* Stay within the normal observation floor: allocations during record here
   * belong to the sum map, not the observation vector or label metadata. */
  for (size_t i = 0; i < 4096; i++) {
    label.num = (int64_t)i + 1;
    OK(ddc_profile_intern_labels(p, &label, 1, &labels));
    size_t live = a.live;
    if (!failed_growth) a.fail = a.calls + 1;
    ddc_profile_status status = ddc_profile_record(p, stack, labels, first, 2, 0, 0);
    a.fail = 0; /* Never inject failure into interning or serialization. */
    if (status == DDC_PROFILE_NOMEM) {
      CHECK(!failed_growth && a.live == live);
      failed_growth = true;
      b.n = 0;
      OK(ddc_profile_serialize(p, 0, 1, sink, &b));
      check_numeric_sums(&b, i); /* no appended sample or altered old sums */
      OK(ddc_profile_record(p, stack, labels, first, 2, 0, 0));
    } else {
      CHECK(status == DDC_PROFILE_OK);
    }
    OK(ddc_profile_record(p, stack, labels, repeat, 2, 0, 0));
  }
  CHECK(failed_growth);
  b.n = 0;
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  check_numeric_sums(&b, 4096); /* includes the retried key, exactly once */
  OK(ddc_profile_reset(p));
  size_t spike = a.live;
  CHECK(spike > normal);

  for (size_t cycle = 0; cycle < 3; cycle++) {
    label.key = str(p, "bucket");
    label.num = 1;
    OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
    OK(ddc_profile_intern_labels(p, &label, 1, &labels));
    size_t calls = a.calls;
    OK(ddc_profile_record(p, stack, labels, first, 2, 0, 0));
    OK(ddc_profile_record(p, stack, labels, repeat, 2, 0, 0));
    CHECK(a.calls == calls); /* spike sum-map capacity remains reusable */
    b.n = 0;
    OK(ddc_profile_serialize(p, 0, 1, sink, &b));
    check_numeric_sums(&b, 1);
    calls = a.calls;
    OK(ddc_profile_reset(p));
    CHECK(a.calls == calls);
    if (cycle < 2) CHECK(a.live == spike);
  }
  CHECK(a.live < spike);
  /* Isolate sum-map trimming from metadata trimming: intern first, then the
   * next untimed record must reacquire its map while observations still fit. */
  label.key = str(p, "bucket");
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  OK(ddc_profile_intern_labels(p, &label, 1, &labels));
  size_t calls = a.calls;
  OK(ddc_profile_record(p, stack, labels, first, 2, 0, 0));
  CHECK(a.calls > calls);
  OK(ddc_profile_record(p, stack, labels, repeat, 2, 0, 0));
  b.n = 0;
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  check_numeric_sums(&b, 1);
  OK(ddc_profile_reset(p));
  CHECK(a.live < spike);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  free(b.bytes);
}
#endif
#ifndef DDC_PROFILE_TEST_COLLISIONS
static void growth_failures(void) {
  size_t sites = 0;
  /* First measure the successful fixture, then fail each allocation exactly
   * once. Includes map/vector growth, payload blocks and observation growth. */
  for (size_t failure = 0; failure <= sites; failure++) {
    allocation a = {0};
    ddc_profile_allocator allocator = {&a, test_alloc, test_free};
    ddc_profile_value_type type = {
        {"cpu", sizeof("cpu") - 1}, {"ns", sizeof("ns") - 1}
    };
    ddc_profile *p = NULL;
    OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
    ddc_profile_id stable = str(p, "stable"), stack, labels;
    OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
    OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
    size_t start = a.calls;
    if (failure) a.fail = start + failure;
    char payload[1000];
    for (int i = 0; i < 1400; i++) {
      memset(payload, 'x', sizeof(payload));
      snprintf(payload, 16, "%08d", i);
      payload[8] = 'x';
      ddc_profile_id id;
      ddc_profile_status status = ddc_profile_intern_string(
          p, (ddc_profile_string_view){payload, sizeof(payload)}, &id
      );
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      if (status != DDC_PROFILE_OK) {
        OK(ddc_profile_intern_string(
            p, (ddc_profile_string_view){payload, sizeof(payload)}, &id
        ));
      }
      ddc_profile_location l = {0};
      l.address = (uint64_t)i;
      status = ddc_profile_intern_location(p, &l, &id);
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      if (status != DDC_PROFILE_OK) OK(ddc_profile_intern_location(p, &l, &id));
    }
    int64_t value = 1;
    for (int i = 0; i < 10000; i++) {
      ddc_profile_status status = ddc_profile_record(p, stack, labels, &value, 1, 1, i);
      CHECK(status == DDC_PROFILE_OK || status == DDC_PROFILE_NOMEM);
      if (status != DDC_PROFILE_OK)
        OK(ddc_profile_record(p, stack, labels, &value, 1, 1, i));
    }
    if (!failure) sites = a.calls - start;
    a.fail = 0;
    ddc_profile_function f = {stable, stable, stable, 0};
    ddc_profile_id function;
    OK(
        ddc_profile_intern_function(p, &f, &function)
    ); /* old IDs survived every failure */
    buffer b = {0};
    OK(ddc_profile_serialize(p, 0, 1, sink, &b));
    uint8_t *storage;
    view v = decode(&b, &storage);
    CHECK(fields(v, 2) == 10000);
    free(storage);
    free(b.bytes);
    ddc_profile_destroy(p);
    CHECK(a.live == 0);
  }
}
#endif
static void sized_definitions(void) {
  char name[] = "wait\0time", unit[] = "nano\0seconds";
  ddc_profile_value_type types[] = {
      {{name, sizeof(name) - 1}, {unit, sizeof(unit) - 1}}
  };
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 1, NULL, 10000000, NULL, &p));
  memset(name, 'x', sizeof(name));
  memset(unit, 'x', sizeof(unit));
  for (int cycle = 0; cycle < 2; ++cycle) {
    buffer b = {0};
    OK(ddc_profile_serialize(p, 0, 1, sink, &b));
    uint8_t *storage;
    view profile = decode(&b, &storage);
    view type = sub(profile, 1), period = sub(profile, 11);
    CHECK(number(type, 1) == number(period, 1));
    CHECK(number(type, 2) == number(period, 2));
    view n = string_at(profile, number(type, 1));
    view u = string_at(profile, number(type, 2));
    CHECK(n.end - n.p == 9 && !memcmp(n.p, "wait\0time", 9));
    CHECK(u.end - u.p == 12 && !memcmp(u.p, "nano\0seconds", 12));
    free(storage);
    free(b.bytes);
    OK(ddc_profile_reset(p));
  }
  ddc_profile_destroy(p);
  const char *invalid[] = {
      "\xff", "\xc2", "\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80"
  };
  for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
    ddc_profile_value_type legacy = {
        {invalid[i], strlen(invalid[i])}, {"nanoseconds", 11}
    };
    CHECK(
        ddc_profile_create(&legacy, 1, NULL, 1, NULL, &p) == DDC_PROFILE_INVALID && !p
    );
    ddc_profile_value_type sized = {{"cpu", 3}, {invalid[i], strlen(invalid[i])}};
    CHECK(
        ddc_profile_create(&sized, 1, NULL, 1, NULL, &p) == DDC_PROFILE_INVALID && !p
    );
  }
  ddc_profile_value_type empty = {{NULL, 0}, {NULL, 0}};
  OK(ddc_profile_create(&empty, 1, NULL, 0, NULL, &p));
  ddc_profile_destroy(p);
  empty.type.len = 1;
  CHECK(ddc_profile_create(&empty, 1, NULL, 0, NULL, &p) == DDC_PROFILE_INVALID && !p);
  CHECK(ddc_profile_create(NULL, 1, NULL, 0, NULL, &p) == DDC_PROFILE_INVALID && !p);
}
static void ordered_columns_and_partial_retry(void) {
  ddc_profile_value_type types[7];
  const char *names[] = {
      "z-last", "a-first", "cpu", "wall", "alloc", "wait\0time", "\xc3\xa9"
  };
  const size_t lengths[] = {6, 7, 3, 4, 5, 9, 2};
  for (size_t i = 0; i < 7; ++i)
    types[i] = (ddc_profile_value_type){{names[i], lengths[i]}, {"ns", 2}};
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(types, 7, NULL, 12345, &allocator, &p));
  for (int cycle = 0; cycle < 2; ++cycle) {
    ddc_profile_id stack, labels, id;
    OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
    OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
    char noise[100000];
    uint32_t state = 42;
    for (size_t i = 0; i < sizeof(noise); ++i) {
      state ^= state << 13;
      state ^= state >> 17;
      state ^= state << 5;
      noise[i] = (char)(32 + state % 95);
    }
    OK(ddc_profile_intern_string(
        p, (ddc_profile_string_view){noise, sizeof(noise)}, &id
    ));
    int64_t values[] = {1, -2, 3, -4, 5, -6, 7};
    OK(ddc_profile_record(p, stack, labels, values, 7, 0, 0));
    buffer complete = {0}, partial = {0}, retry = {0};
    OK(ddc_profile_serialize(p, -1, 2, sink, &complete));
    partial.fail = -2;
    CHECK(ddc_profile_serialize(p, -1, 2, sink, &partial) == DDC_PROFILE_OUTPUT);
    CHECK(partial.calls == 2 && partial.n > 0 && partial.n < complete.n);
    OK(ddc_profile_serialize(p, -1, 2, sink, &retry));
    CHECK(retry.n == complete.n && !memcmp(retry.bytes, complete.bytes, retry.n));
    uint8_t *storage;
    view profile = decode(&retry, &storage), it = profile;
    CHECK(fields(profile, 1) == 7 && fields(profile, 2) == 1);
    CHECK(number(profile, 12) == 12345 && number(profile, 10) == 3);
    field f;
    size_t column = 0;
    while (next(&it, &f)) {
      if (f.tag != 1) continue;
      view name = string_at(profile, number(f.bytes, 1));
      CHECK((size_t)(name.end - name.p) == lengths[column]);
      CHECK(!memcmp(name.p, names[column], lengths[column]));
      CHECK(text(string_at(profile, number(f.bytes, 2)), "ns"));
      ++column;
    }
    CHECK(column == 7);
    it = sub(profile, 2);
    column = 0;
    while (next(&it, &f))
      if (f.tag == 2) CHECK(f.number == (uint64_t)values[column++]);
    CHECK(column == 7);
    free(storage);
    free(complete.bytes);
    free(partial.bytes);
    free(retry.bytes);
    OK(ddc_profile_reset(p));
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void shared_stack_payloads(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  ddc_profile_id stale = 0;
  for (size_t cycle = 0; cycle < 2; cycle++) {
    ddc_profile_id locations[131], ids[256], stacks[4], labels, again;
    for (size_t i = 0; i < 131; i++) {
      ddc_profile_location location = {0};
      location.address = i;
      OK(ddc_profile_intern_location(p, &location, &locations[i]));
    }
    if (stale) {
      ids[0] = stale;
      CHECK(ddc_profile_intern_stack(p, ids, 1, &again) == DDC_PROFILE_INVALID);
    }
    stale = locations[0];
    const size_t selected[] = {0, 126, 127, 130};
    for (size_t stack = 0; stack < 3; stack++) {
      for (size_t i = 0; i < 256; i++) ids[i] = locations[selected[(i + stack) % 4]];
      OK(ddc_profile_intern_stack(p, ids, 256, &stacks[stack]));
      size_t calls = a.calls;
      OK(ddc_profile_intern_stack(p, ids, 256, &again));
      CHECK(again == stacks[stack] && a.calls == calls);
      OK(ddc_profile_intern_stack(p, ids, 255, &again));
      CHECK(again != stacks[stack]);
    }
    OK(ddc_profile_intern_stack(p, NULL, 0, &stacks[3]));
    OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
    char noise[50000];
    uint32_t random = 42;
    for (size_t i = 0; i < sizeof(noise); i++) {
      random ^= random << 13;
      random ^= random >> 17;
      random ^= random << 5;
      noise[i] = (char)(32 + random % 95);
    }
    OK(ddc_profile_intern_string(
        p, (ddc_profile_string_view){noise, sizeof(noise)}, &again
    ));
    for (size_t i = 0; i < 600; i++) {
      int64_t value = (int64_t)i;
      OK(ddc_profile_record(p, stacks[i % 4], labels, &value, 1, 1, (int64_t)i));
    }
    buffer complete = {0}, partial = {0}, retry = {0};
    OK(ddc_profile_serialize(p, 0, 1000, sink, &complete));
    CHECK(complete.calls > 1);
    partial.fail = -(int)complete.calls;
    CHECK(ddc_profile_serialize(p, 0, 1000, sink, &partial) == DDC_PROFILE_OUTPUT);
    CHECK(partial.n > 0 && partial.n < complete.n);
    OK(ddc_profile_serialize(p, 0, 1000, sink, &retry));
    CHECK(retry.n == complete.n && !memcmp(retry.bytes, complete.bytes, retry.n));
    uint8_t *storage;
    view profile = decode(&retry, &storage), records = profile;
    field record;
    size_t sample = 0;
    while (next(&records, &record)) {
      if (record.tag != 2) continue;
      CHECK(number(record.bytes, 2) == sample);
      view packed = sub(record.bytes, 1);
      if (sample % 4 == 3) {
        CHECK(!packed.p);
      } else {
        for (size_t i = 0; i < 256; i++) {
          uint64_t expected = (uint32_t)locations[selected[(i + sample % 4) % 4]];
          CHECK(varint(&packed) == expected);
        }
        CHECK(packed.p == packed.end);
      }
      ++sample;
    }
    CHECK(sample == 600);
    free(storage);
    free(complete.bytes);
    free(partial.bytes);
    free(retry.bytes);
    size_t calls = a.calls;
    OK(ddc_profile_reset(p));
    CHECK(a.calls == calls);
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void stack_construction_failures(void) {
  size_t sites = 0;
  for (size_t failure = 0; failure <= sites; failure++) {
    allocation a = {0};
    ddc_profile_allocator allocator = {&a, test_alloc, test_free};
    ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
    ddc_profile *p = NULL;
    OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
    ddc_profile_location location = {0};
    ddc_profile_id id, frames[DDC_PROFILE_MAX_STACK_DEPTH], stack, labels,
        unchanged = UINT64_MAX;
    OK(ddc_profile_intern_location(p, &location, &id));
    OK(ddc_profile_intern_stack(p, &id, 1, &stack));
    OK(ddc_profile_intern_labels(p, NULL, 0, &labels));
    ddc_profile_label filler[678] = {{0}};
    ddc_profile_id key = str(p, "filler"), unused;
    for (size_t i = 0; i < 678; i++) {
      filler[i].key = key;
      filler[i].is_numeric = 1;
    }
    OK(ddc_profile_intern_labels(p, filler, 678, &unused));
    int64_t value = 1;
    OK(ddc_profile_record(p, stack, labels, &value, 1, 1, 0));
    buffer before = {0}, after = {0};
    OK(ddc_profile_serialize(p, 0, 1, sink, &before));
    for (size_t i = 0; i < DDC_PROFILE_MAX_STACK_DEPTH; i++) frames[i] = id;
    size_t start = a.calls, live = a.live;
    if (failure) a.fail = start + failure;
    ddc_profile_status status =
        ddc_profile_intern_stack(p, frames, DDC_PROFILE_MAX_STACK_DEPTH, &unchanged);
    if (!failure) {
      CHECK(status == DDC_PROFILE_OK);
      sites = a.calls - start;
      CHECK(sites > 0);
    } else {
      CHECK(status == DDC_PROFILE_NOMEM && unchanged == UINT64_MAX && a.live == live);
      a.fail = 0;
      OK(ddc_profile_serialize(p, 0, 1, sink, &after));
      CHECK(before.n == after.n && !memcmp(before.bytes, after.bytes, before.n));
      OK(ddc_profile_intern_stack(p, frames, DDC_PROFILE_MAX_STACK_DEPTH, &unchanged));
    }
    OK(ddc_profile_record(p, unchanged, labels, &value, 1, 1, 1));
    after.n = 0;
    OK(ddc_profile_serialize(p, 0, 1, sink, &after));
    uint8_t *storage;
    view profile = decode(&after, &storage);
    CHECK(fields(profile, 2) == 2);
    free(storage);
    free(before.bytes);
    free(after.bytes);
    ddc_profile_destroy(p);
    CHECK(a.live == 0);
  }
}
static void stack_depth_limit(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  ddc_profile_location location = {0};
  ddc_profile_id frame, frames[DDC_PROFILE_MAX_STACK_DEPTH + 1], stack,
      unchanged = UINT64_MAX;
  OK(ddc_profile_intern_location(p, &location, &frame));
  for (size_t i = 0; i <= DDC_PROFILE_MAX_STACK_DEPTH; i++) frames[i] = frame;
  OK(ddc_profile_intern_stack(p, frames, DDC_PROFILE_MAX_STACK_DEPTH, &stack));
  size_t calls = a.calls, live = a.live;
  CHECK(
      ddc_profile_intern_stack(
          p, frames, DDC_PROFILE_MAX_STACK_DEPTH + 1, &unchanged
      ) == DDC_PROFILE_LIMIT
  );
  CHECK(ddc_profile_intern_stack(p, frames, SIZE_MAX, &unchanged) == DDC_PROFILE_LIMIT);
  CHECK(unchanged == UINT64_MAX && a.calls == calls && a.live == live);
  OK(ddc_profile_intern_stack(p, frames, DDC_PROFILE_MAX_STACK_DEPTH, &unchanged));
  CHECK(unchanged == stack && a.calls == calls);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
static void utf8_and_validation(void) {
  allocation a = {0};
  ddc_profile_allocator allocator = {&a, test_alloc, test_free};
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  ddc_profile *p = NULL;
  OK(ddc_profile_create(&type, 1, NULL, 1, &allocator, &p));
  /* Valid multi-byte UTF-8 including 2/3/4-byte code points past 8-byte ASCII. */
  const char *valid_utf8[] = {
      "caf\xc3\xa9",
      "0123456789abcdef\xe2\x82\xac"
      "tail",
      "prefix-01234567-\xf0\x9f\x98\x80-suffix"
  };
  for (size_t i = 0; i < sizeof(valid_utf8) / sizeof(*valid_utf8); ++i) {
    ddc_profile_id first = 0, second = 0;
    OK(ddc_profile_intern_string(
        p, ddc_profile_string_view_from_cstr(valid_utf8[i]), &first
    ));
    OK(ddc_profile_intern_string(
        p, ddc_profile_string_view_from_cstr(valid_utf8[i]), &second
    ));
    CHECK(first != 0 && first == second);
  }
  const char *invalid_utf8[] = {
      "\xff",
      "\xc2",
      "\xc0\x80",
      "\xed\xa0\x80",
      "\xf4\x90\x80\x80",
      "0123456789abcdef\x80"
  };
  size_t calls = a.calls;
  for (size_t i = 0; i < sizeof(invalid_utf8) / sizeof(*invalid_utf8); ++i) {
    ddc_profile_id id = UINT64_MAX;
    CHECK(
        ddc_profile_intern_string(
            p, ddc_profile_string_view_from_cstr(invalid_utf8[i]), &id
        ) == DDC_PROFILE_INVALID
    );
    CHECK(id == UINT64_MAX && a.calls == calls);
  }
  /* Invalid mapping bounds, label combinations, and serialize time ranges. */
  ddc_profile_mapping bad_map = {200, 100, 0, 0, 0};
  ddc_profile_id id = UINT64_MAX;
  CHECK(ddc_profile_intern_mapping(p, &bad_map, &id) == DDC_PROFILE_INVALID);
  ddc_profile_id key_a = str(p, "a"), key_b = str(p, "b"), val = str(p, "v");
  ddc_profile_label bad_labels[] = {
      {0, val, 0, 0, 0},
      {0, 0, 0, 1, 1},
      {key_a, 0, 0, 0, 2},
      {key_a, val, 0, 1, 1},
      {key_a, 0, 0, 1, 0},
      {key_a, 0, val, 0, 0}
  };
  for (size_t i = 0; i < sizeof(bad_labels) / sizeof(*bad_labels); ++i) {
    CHECK(ddc_profile_intern_labels(p, &bad_labels[i], 1, &id) == DDC_PROFILE_INVALID);
  }
  ddc_profile_label ab[2] = {{key_a, val, 0, 0, 0}, {key_b, val, 0, 0, 0}};
  ddc_profile_label ba[2] = {{key_b, val, 0, 0, 0}, {key_a, val, 0, 0, 0}};
  ddc_profile_id id_ab = 0, id_ba = 0;
  OK(ddc_profile_intern_labels(p, ab, 2, &id_ab));
  OK(ddc_profile_intern_labels(p, ba, 2, &id_ba));
  CHECK(id_ab != id_ba);
  buffer b = {0};
  CHECK(ddc_profile_serialize(p, 10, 9, sink, &b) == DDC_PROFILE_INVALID);
  CHECK(ddc_profile_serialize(p, INT64_MIN, 0, sink, &b) == DDC_PROFILE_INVALID);
  CHECK(ddc_profile_serialize(p, 0, 1, NULL, &b) == DDC_PROFILE_INVALID);
  CHECK(ddc_profile_serialize(NULL, 0, 1, sink, &b) == DDC_PROFILE_INVALID);
  /* Oversized (>64) label set exercises the nanopb streaming fallback path. */
  ddc_profile_label many[80] = {{0}};
  for (size_t i = 0; i < 80; ++i) {
    many[i].key = key_a;
    many[i].is_numeric = 1;
    many[i].num = (int64_t)i + 1;
  }
  ddc_profile_id many_labels = 0, stack = 0;
  OK(ddc_profile_intern_labels(p, many, 80, &many_labels));
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  int64_t v = 42;
  OK(ddc_profile_record(p, stack, many_labels, &v, 1, 1, 123));
  OK(ddc_profile_serialize(p, 0, 1, sink, &b));
  uint8_t *storage = NULL;
  view profile = decode(&b, &storage);
  CHECK(fields(profile, 2) == 1 && fields(sub(profile, 2), 3) == 81);
  free(storage);
  free(b.bytes);
  /* Interleaving oversized (>16 KiB) strings must not strand partial blocks. */
  OK(ddc_profile_reset(p));
  OK(ddc_profile_clear_strings(p));
  char small[32];
  char big[20000];
  memset(big, 'z', sizeof(big));
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"seed", 4}, &id));
  size_t live_before = a.live;
  for (int i = 0; i < 16; ++i) {
    snprintf(big, 16, "%08d", i);
    big[8] = 'z';
    OK(ddc_profile_intern_string(p, (ddc_profile_string_view){big, sizeof(big)}, &id));
    snprintf(small, sizeof(small), "small-%d", i);
    OK(ddc_profile_intern_string(p, ddc_profile_string_view_from_cstr(small), &id));
  }
  /* Only the 16 fitted oversized blocks (~320 KB) should be added, not 16 extra
   * 16 KiB normal blocks from stranding the initial normal block. */
  CHECK(a.live - live_before < 16 * (sizeof(big) + 128) + 8192);
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
  /* Custom period_type distinct from types[0], surviving reset & clear_strings. */
  ddc_profile_value_type alloc_types[] = {
      {{"alloc-samples", 13}, {"count", 5}}, {{"alloc-space", 11}, {"bytes", 5}}
  };
  char pt_name[] = "space", pt_unit[] = "bytes";
  ddc_profile_value_type pt = {{pt_name, 5}, {pt_unit, 5}};
  ddc_profile_value_type bad_pt = {{"\xff", 1}, {"bytes", 5}};
  CHECK(
      ddc_profile_create(alloc_types, 2, &bad_pt, 524288, &allocator, &p) ==
          DDC_PROFILE_INVALID &&
      !p
  );
  OK(ddc_profile_create(alloc_types, 2, &pt, 524288, &allocator, &p));
  memset(pt_name, 'x', sizeof(pt_name));
  memset(pt_unit, 'x', sizeof(pt_unit));
  for (int cycle = 0; cycle < 2; ++cycle) {
    buffer pb = {0};
    OK(ddc_profile_serialize(p, 0, 1, sink, &pb));
    uint8_t *raw = NULL;
    view prof = decode(&pb, &raw);
    view st0 = sub(prof, 1), ptype = sub(prof, 11);
    CHECK(text(string_at(prof, number(st0, 1)), "alloc-samples"));
    CHECK(text(string_at(prof, number(st0, 2)), "count"));
    CHECK(text(string_at(prof, number(ptype, 1)), "space"));
    CHECK(text(string_at(prof, number(ptype, 2)), "bytes"));
    CHECK(number(prof, 12) == 524288);
    free(raw);
    free(pb.bytes);
    OK(ddc_profile_reset(p));
    OK(ddc_profile_clear_strings(p));
  }
  ddc_profile_destroy(p);
  CHECK(a.live == 0);
}
int main(int argc, char **argv) {
  string_views();
  utf8_and_validation();
  mapping_flags();
  stack_depth_limit();
  shared_stack_payloads();
  stack_construction_failures();
  ordered_columns_and_partial_retry();
#ifndef DDC_PROFILE_TEST_COLLISIONS
  growth_failures();
  untimed_sum_growth_and_trim();
#endif
  sized_definitions();
  warmed_cycles_and_spike();
  string_cycles();
  clear_strings();
  semantics(argc > 1 ? argv[1] : NULL);
  packed_stacks();
  boundaries();
  failures();
  failed_insert_retries();
  rejected_table_growth();
  warmed_record_and_negative_saturation();
  puts(
      "aggregation: semantics, timestamps, collisions, packed streaming, warmed reuse, "
      "explicit string clearing, spike recovery and OOM/output failures "
      "passed"
  );
  return 0;
}
