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
#define OK(x) CHECK((x) == DDC_PROFILE_OK)

typedef struct {
  uint8_t bytes[4096];
  size_t size;
} buffer;
static ddc_profile_status sink(void *context, const uint8_t *bytes, size_t size) {
  buffer *b = context;
  CHECK(size <= sizeof(b->bytes) - b->size);
  memcpy(b->bytes + b->size, bytes, size);
  b->size += size;
  return DDC_PROFILE_OK;
}
int main(void) {
  ddc_profile *p = NULL;
  ddc_profile_value_type type = {{"cpu", 3}, {"ns", 2}};
  OK(ddc_profile_create(&type, 1, 1, NULL, &p));
  ddc_profile_id strings[2], functions[2], mappings[2], locations[2], labels[2];
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"first", 5}, &strings[0]));
  OK(ddc_profile_intern_string(p, (ddc_profile_string_view){"other", 5}, &strings[1]));
  CHECK(strings[0] != strings[1]);
  for (size_t i = 0; i < 2; i++) {
    ddc_profile_function f = {0};
    f.name = strings[i];
    OK(ddc_profile_intern_function(p, &f, &functions[i]));
    ddc_profile_mapping m = {0};
    m.filename = strings[i];
    OK(ddc_profile_intern_mapping(p, &m, &mappings[i]));
    ddc_profile_location l = {0};
    l.function = functions[i];
    l.mapping = mappings[i];
    OK(ddc_profile_intern_location(p, &l, &locations[i]));
    ddc_profile_label label = {0};
    label.key = strings[0];
    label.str = strings[i];
    OK(ddc_profile_intern_labels(p, &label, 1, &labels[i]));
  }
  CHECK(functions[0] != functions[1] && mappings[0] != mappings[1]);
  CHECK(locations[0] != locations[1] && labels[0] != labels[1]);
  ddc_profile_location filler = {0};
  ddc_profile_id other;
  while (p->entry_count < 128) {
    ++filler.address;
    OK(ddc_profile_intern_location(p, &filler, &other));
  }
  ++filler.address;
  OK(ddc_profile_intern_location(p, &filler, &locations[1]));
  ddc_profile_id stacks[2], again, longer, empty;
  OK(ddc_profile_intern_stack(p, &locations[0], 1, &stacks[0]));
  OK(ddc_profile_intern_stack(p, &locations[1], 1, &stacks[1]));
  /* A same-depth digest collision reuses the first stack, even at another width. */
  CHECK(stacks[0] == stacks[1]);
  entry *first = lookup(p, stacks[0], STACK);
  CHECK(first->k.size == 1 && wire(p, locations[1]) >= 128);
  CHECK(*(const uint8_t *)first->k.data == wire(p, locations[0]));
  key changed = first->k;
  changed.stack_hash ^= UINT64_C(1) << 63;
  CHECK(!equal_key(first->k, changed));
  changed = first->k;
  changed.stack_hash ^= 1;
  CHECK(!equal_key(first->k, changed));
  changed = first->k;
  changed.kind = LABELS;
  CHECK(!equal_key(first->k, changed));
  ddc_profile_id frames[2] = {locations[0], locations[1]};
  OK(ddc_profile_intern_stack(p, frames, 2, &longer));
  OK(ddc_profile_intern_stack(p, NULL, 0, &empty));
  CHECK(longer != stacks[0] && empty != longer && empty != stacks[0]);
  OK(ddc_profile_intern_stack(p, &locations[1], 1, &again));
  CHECK(again == stacks[0]);
  int64_t one = 1, two = 2;
  OK(ddc_profile_record(p, stacks[0], labels[0], &one, 1, 0, 0));
  OK(ddc_profile_record(p, stacks[1], labels[0], &two, 1, 0, 0));
  /* Both observations aggregate onto the first payload: deliberate misattribution. */
  CHECK(p->count == 1);
  const observation *o = (const observation *)p->observations;
  CHECK(o->stack == stacks[0] && *(const int64_t *)(o + 1) == 3);
  buffer output = {0};
  OK(ddc_profile_serialize(p, 0, 1, sink, &output));
  CHECK(output.size > 0);
  OK(ddc_profile_reset(p));
  CHECK(ddc_profile_intern_stack(p, &locations[0], 1, &again) == DDC_PROFILE_INVALID);
  ddc_profile_location fresh = {0};
  OK(ddc_profile_intern_location(p, &fresh, &other));
  OK(ddc_profile_intern_stack(p, &other, 1, &again));
  CHECK(again != stacks[0]);
  ddc_profile_destroy(p);
  puts(
      "forced full stack-digest collision: deliberate merge, guards and exact metadata "
      "passed"
  );
  return 0;
}
