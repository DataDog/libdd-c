/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <stdlib.h>

#include "ddc/profiling_helpers.h"

#define CHECK(x)                                              \
  do {                                                        \
    if (!(x)) {                                               \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
      exit(1);                                                \
    }                                                         \
  } while (0)
#define OK(x) CHECK((x) == DDC_PROFILE_OK)

static ddc_profile_id str(ddc_profile *p, const char *s) {
  ddc_profile_id id;
  OK(ddc_profile_intern_string(p, ddc_profile_string_view_from_cstr(s), &id));
  return id;
}

static void record(
    ddc_profile *p,
    ddc_profile_id stack,
    const ddc_profile_label *labels,
    size_t n,
    int64_t a,
    int64_t b,
    int timestamped,
    int64_t timestamp
) {
  ddc_profile_id id;
  OK(ddc_profile_intern_labels(p, labels, n, &id));
  const int64_t values[] = {a, b};
  OK(ddc_profile_record(p, stack, id, values, 2, timestamped, timestamp));
}

static void labels(ddc_profile *p) {
  ddc_profile_id stack;
  OK(ddc_profile_intern_stack(p, NULL, 0, &stack));
  ddc_profile_id key = str(p, "key"), unit = str(p, "bytes");
  ddc_profile_label cases[][5] = {
      {{0}},
      {{.key = key, .str = str(p, "")}},
      {{.key = key, .is_numeric = 1}},
      {{.key = key, .is_numeric = 1, .num_unit = str(p, "")}},
      {{.key = key, .is_numeric = 1, .num_unit = unit}},
      {{.key = key, .is_numeric = 1, .num = 7}},
      {{.key = key, .is_numeric = 1, .num = -9, .num_unit = unit}},
      {{.key = key},
       {.key = key, .str = str(p, "text")},
       {.key = key, .is_numeric = 1},
       {.key = key, .is_numeric = 1, .num = 5, .num_unit = unit}},
  };
  const size_t counts[] = {0, 1, 1, 1, 1, 1, 1, 4};
  const char *names[] = {
      "missing",
      "empty string",
      "unitless zero",
      "empty-unit zero",
      "unitful zero",
      "positive",
      "negative",
      "repeated mixed key"
  };
  for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
    cases[i][counts[i]] =
        (ddc_profile_label){.key = str(p, "case"), .str = str(p, names[i])};
    record(
        p, stack, cases[i], counts[i] + 1, (int64_t)i + 1, -10 * ((int64_t)i + 1), 0, 0
    );
  }
  record(p, stack, cases[0], 1, 20, 200, 0, 0);
  const int64_t timestamps[] = {0, 0, 42, 42};
  for (size_t i = 0; i < 4; ++i) record(p, stack, NULL, 0, 100, 1000, 1, timestamps[i]);
  ddc_profile_label aggregation[][2] = {
      {{0}}, {{0}, {.key = key}}, {{0}, {.key = key, .is_numeric = 1}}
  };
  for (size_t i = 0; i < 3; ++i) {
    aggregation[i][0] =
        (ddc_profile_label){.key = str(p, "case"), .str = str(p, "aggregation")};
    int64_t value = (int64_t)i + 1;
    record(p, stack, aggregation[i], i ? 2 : 1, value, 10 * value, 0, 0);
    record(p, stack, aggregation[i], i ? 2 : 1, 2 * value, 20 * value, 0, 0);
  }
}

static void mappings(ddc_profile *p) {
  const char *names[] = {"none", "name", "file", "line", "full", "mixed", "dangling"};
  for (size_t i = 0; i < 7; ++i) {
    ddc_profile_mapping m = {
        .memory_start = 4096 * (i + 1),
        .memory_limit = 4096 * (i + 2),
        .file_offset = 17,
        .filename = str(p, names[i]),
        .build_id = str(p, "build")
    };
    ddc_profile_id mapping;
    OK(ddc_profile_intern_mapping(p, &m, &mapping));
    if (i == 6) continue;
    ddc_profile_id function = 0;
    if (i != 0) {
      ddc_profile_function f = {
          .name = (i == 1 || i >= 4) ? str(p, "supplied") : 0,
          .filename = (i == 2 || i >= 4) ? str(p, "source.c") : 0,
          .start_line = 3
      };
      OK(ddc_profile_intern_function(p, &f, &function));
    }
    ddc_profile_location l = {
        .mapping = mapping,
        .function = function,
        .address = m.memory_start + 1,
        .line = i >= 3 ? 31 : 0
    };
    ddc_profile_id locations[2], stack;
    OK(ddc_profile_intern_location(p, &l, &locations[0]));
    if (i == 5) {
      l.function = 0;
      l.line = 0;
      ++l.address;
      OK(ddc_profile_intern_location(p, &l, &locations[1]));
    }
    OK(ddc_profile_intern_stack(p, locations, i == 5 ? 2 : 1, &stack));
    record(p, stack, NULL, 0, (int64_t)i + 1, 10 * ((int64_t)i + 1), 0, 0);
  }
}

typedef struct {
  FILE *file;
  int fail;
  size_t accepted;
} output;

static ddc_profile_status sink(void *ctx, const uint8_t *bytes, size_t n) {
  output *out = ctx;
  size_t amount = out->fail ? 1 : n;
  out->accepted += fwrite(bytes, 1, amount, out->file);
  return out->fail || ferror(out->file) ? DDC_PROFILE_OUTPUT : DDC_PROFILE_OK;
}

static void save(
    ddc_profile *p,
    const char *dir,
    const char *kind,
    const char *phase,
    const char *variant,
    int fail
) {
  char path[4096];
  int n = snprintf(
      path,
      sizeof(path),
      "%s/%s-%s-%s.%s",
      dir,
      kind,
      phase,
      variant,
      fail ? "partial" : "pprof.zst"
  );
  CHECK(n > 0 && (size_t)n < sizeof(path));
  output out = {.file = fopen(path, "wb"), .fail = fail};
  CHECK(out.file);
  ddc_profile_status status = ddc_profile_serialize(p, 100, 200, sink, &out);
  CHECK(fclose(out.file) == 0);
  CHECK(status == (fail ? DDC_PROFILE_OUTPUT : DDC_PROFILE_OK));
  CHECK(out.accepted > 0);
  if (fail) CHECK(remove(path) == 0);
}

int main(int argc, char **argv) {
  CHECK(argc == 2);
  const ddc_profile_value_type types[] = {
      {ddc_profile_string_view_from_cstr("samples"),
       ddc_profile_string_view_from_cstr("count")},
      {ddc_profile_string_view_from_cstr("cpu"),
       ddc_profile_string_view_from_cstr("nanoseconds")}
  };
  const char *phases[] = {"initial", "reset", "cleared"};
  const char *kinds[] = {"labels", "mappings"};
  void (*populate[])(ddc_profile *) = {labels, mappings};
  for (size_t k = 0; k < 2; ++k) {
    ddc_profile *p;
    OK(ddc_profile_create(types, 2, NULL, 10, NULL, &p));
    for (size_t phase = 0; phase < 3; ++phase) {
      if (phase) OK(ddc_profile_reset(p));
      if (phase == 2) OK(ddc_profile_clear_strings(p));
      populate[k](p);
      save(p, argv[1], kinds[k], phases[phase], "base", 0);
      str(p, "added after serialization");
      str(p, "another alias-index change");
      save(p, argv[1], kinds[k], phases[phase], "strings", 0);
      save(p, argv[1], kinds[k], phases[phase], "failed", 1);
      save(p, argv[1], kinds[k], phases[phase], "retry", 0);
    }
    ddc_profile_destroy(p);
  }
  return 0;
}
