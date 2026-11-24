/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "ddc/profiling.h"
#include "pb_encode.h"
#include "rapidhash.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

enum { STRING = 1, MAPPING, FUNCTION, LOCATION, STACK, LABELS };
enum {
  MAPPING_HAS_FUNCTIONS = 1,
  MAPPING_HAS_FILENAMES = 2,
  MAPPING_HAS_LINE_NUMBERS = 4
};
typedef struct {
  const void *data;
  size_t size;
  uint32_t kind;
} key;
static uint64_t hash_key(key k) {
#ifdef DDC_PROFILE_TEST_COLLISIONS
  (void)k;
  return 1;
#else
  return rapidhash_withSeed(k.data, k.size, k.kind);
#endif
}
static bool equal_key(key a, key b) {
  return a.kind == b.kind && a.size == b.size &&
         (!a.size || !memcmp(a.data, b.data, a.size));
}
static void *allocate(ddc_profile *, size_t);
static void release(ddc_profile *, void *, size_t);
static void *map_alloc(size_t n, ddc_profile **p) { return allocate(*p, n); }
static void map_free(void *v, size_t n, ddc_profile **p) { release(*p, v, n); }
#define NAME intern_map
#define KEY_TY key
#define VAL_TY uint32_t
#define HASH_FN hash_key
#define CMPR_FN equal_key
#define CTX_TY ddc_profile *
#define MALLOC_FN map_alloc
#define FREE_FN map_free
#include "verstable.h"

typedef struct arena {
  struct arena *next;
  size_t used, capacity;
  uint64_t data[];
} arena;
/* Cache values never escape map operations: insert/erase may relocate them. */
typedef struct {
  uint32_t generation, index;
} cached_string;
#define NAME string_map
#define KEY_TY key
#define VAL_TY cached_string
#define HASH_FN hash_key
#define CMPR_FN equal_key
#define CTX_TY ddc_profile *
#define MALLOC_FN map_alloc
#define FREE_FN map_free
#include "verstable.h"

enum {
  ENTRY_FLOOR = 1024,
  SUM_FLOOR = 256,
  STRING_FLOOR = 256,
  ARENA_FLOOR = 16384,
  OBS_FLOOR = 8192,
  OBS_BYTES = 384 * 1024,
  STAGING_SIZE = 16384
};
/* Hashed/memcmp'd metadata structs must have no implicit padding. */
_Static_assert(sizeof(ddc_profile_mapping) == 5 * sizeof(uint64_t), "mapping padding");
_Static_assert(
    sizeof(ddc_profile_function) == 4 * sizeof(uint64_t), "function padding"
);
_Static_assert(
    sizeof(ddc_profile_location) == 4 * sizeof(uint64_t), "location padding"
);
typedef struct {
  size_t observations, entries, sums, arena_bytes;
} demand;
typedef struct {
  key k;
  /* STACK keys are canonical packed varints, also used directly on the wire. */
  uint32_t wire, mapping_flags;
} entry;
typedef struct {
  ddc_profile_id stack, labels;
} sample_key;
static uint64_t sample_hash(sample_key k) { return rapidhash(&k, sizeof(k)); }
static bool sample_equal(sample_key a, sample_key b) {
  return a.stack == b.stack && a.labels == b.labels;
}
#define NAME sample_map
#define KEY_TY sample_key
#define VAL_TY size_t
#define HASH_FN sample_hash
#define CMPR_FN sample_equal
#define CTX_TY ddc_profile *
#define MALLOC_FN map_alloc
#define FREE_FN map_free
#include "verstable.h"

typedef struct {
  ddc_profile_id type, unit;
  size_t type_len, unit_len;
} value_type;
/* All members have eight-byte alignment; values immediately follow this header. */
typedef struct {
  ddc_profile_id stack, labels;
  int64_t timestamp;
  uint64_t has_timestamp;
} observation;
struct ddc_profile {
  ddc_profile_allocator allocator;
  intern_map interns;
  sample_map sums;
  arena *arena, *arena_cursor;
  size_t arena_used;
  string_map strings;
  arena *string_blocks, *string_cursor;
  bool successful_output_pending, needs_empty_label, has_timestamps;
  demand recent[3];
  unsigned recent_slot;
  /* Holds Zstd static CCtx followed by 2 * STAGING_SIZE I/O staging buffers. */
  void *workspace;
  size_t workspace_size, zstd_size;
  entry *entries;
  size_t entry_count, entry_capacity;
  uint32_t generation, string_count;
  uint8_t *observations;
  size_t count, capacity, stride, type_count;
  /* Config is kept independently of generation-scoped interned strings. */
  char *config;
  size_t config_size;
  value_type *types;
  size_t types_size;
  int64_t period;
  ddc_profile_id timestamp_key;
};
static void *default_alloc(void *c, size_t n) {
  (void)c;
  return malloc(n);
}
static void default_free(void *c, void *p, size_t n) {
  (void)c;
  (void)n;
  free(p);
}
static void *allocate(ddc_profile *p, size_t n) {
  return p->allocator.alloc(p->allocator.context, n);
}
static void release(ddc_profile *p, void *v, size_t n) {
  if (v) {
    p->allocator.free(p->allocator.context, v, n);
  }
}
static bool grow(
    ddc_profile *p, void **data, size_t *capacity, size_t need, size_t element
) {
  size_t cap = *capacity ? *capacity : 1;
  if (need <= *capacity) {
    return true;
  }
  while (cap < need) {
    if (cap > SIZE_MAX / 2) {
      return false;
    }
    cap *= 2;
  }
  if (cap > SIZE_MAX / element) {
    return false;
  }
  void *v = allocate(p, cap * element);
  if (!v) {
    return false;
  }
  if (*data) {
    memcpy(v, *data, *capacity * element);
  }
  release(p, *data, *capacity * element);
  *data = v;
  *capacity = cap;
  return true;
}
static size_t aligned_size(size_t n) {
  return n > SIZE_MAX - 7 ? 0 : (n + 7) & ~(size_t)7;
}
static void free_blocks(ddc_profile *p, arena *a) {
  while (a) {
    arena *next = a->next;
    release(p, a, sizeof(arena) + a->capacity);
    a = next;
  }
}
/* Lists have no allocation-order dependency. Oversized fitted blocks are full
 * immediately and prepended to head so the forward cursor keeps using partial
 * normal blocks without stranding their free space. */
static void *block_alloc(
    ddc_profile *p, arena **head, arena **cursor, size_t n, arena **owner
) {
  n = aligned_size(n ? n : 1);
  if (!n) {
    return NULL;
  }
  arena *a = cursor && *cursor ? *cursor : *head;
  arena *last = NULL;
  while (a && n > a->capacity - a->used) {
    last = a;
    a = a->next;
  }
  if (!a) {
    bool oversized = n > ARENA_FLOOR;
    size_t cap = oversized ? n : ARENA_FLOOR;
    if (cap > SIZE_MAX - sizeof(arena)) {
      return NULL;
    }
    a = allocate(p, sizeof(arena) + cap);
    if (!a) {
      return NULL;
    }
    a->used = 0;
    a->capacity = cap;
    if (oversized) {
      a->next = *head;
      *head = a;
    } else {
      a->next = NULL;
      if (last) {
        last->next = a;
      } else {
        *head = a;
      }
      if (cursor) {
        *cursor = a;
      }
    }
  } else if (cursor) {
    *cursor = a;
  }
  *owner = a;
  void *v = (uint8_t *)a->data + a->used;
  a->used += n;
  return v;
}
static void rollback_payload(
    ddc_profile *p, arena **head, arena **cursor, arena *owner, size_t n
) {
  n = aligned_size(n ? n : 1);
  owner->used -= n;
  /* Failed table growth must not retain a succession of larger fitted blocks.
   * Ordinary empty blocks remain useful spare capacity for a later retry. */
  if (!owner->used && owner->capacity > ARENA_FLOOR) {
    arena **link = head;
    while (*link != owner) {
      link = &(*link)->next;
    }
    *link = owner->next;
    if (*cursor == owner) {
      *cursor = owner->next;
    }
    release(p, owner, sizeof(arena) + owner->capacity);
  }
}
static size_t observation_floor(ddc_profile *p) {
  size_t floor = OBS_BYTES / p->stride;
  if (!floor) {
    floor = 1;
  }
  /* grow uses powers of two. Round down so large value counts stay capped. */
  size_t cap = 1;
  while (cap < OBS_FLOOR && cap <= floor / 2) {
    cap *= 2;
  }
  return cap;
}
static ddc_profile_id make_id(ddc_profile *p, uint32_t i) {
  return ((uint64_t)p->generation << 32) | (i + 1);
}
static entry *lookup(ddc_profile *p, ddc_profile_id id, uint32_t kind) {
  uint32_t i = (uint32_t)id;
  if (!id || (id >> 32) != p->generation || !i || i > p->entry_count) {
    return NULL;
  }
  entry *e = &p->entries[i - 1];
  return e->k.kind == kind ? e : NULL;
}
static bool valid(ddc_profile *p, ddc_profile_id id, uint32_t kind) {
  return !id || lookup(p, id, kind) != NULL;
}
static uint64_t wire(ddc_profile *p, ddc_profile_id id) {
  return id ? p->entries[(uint32_t)id - 1].wire : 0;
}
static uint8_t *pack_frame(uint8_t *out, uint32_t id) {
  while (id >= 128) {
    *out++ = (uint8_t)((id & 127) | 128);
    id >>= 7;
  }
  *out++ = (uint8_t)id;
  return out;
}
static bool utf8_ok(ddc_profile_string_view s) {
  if (!s.ptr && s.len) {
    return false;
  }
  const unsigned char *p = (const unsigned char *)s.ptr;
  size_t i = 0;
  while (i < s.len) {
    while (i + 8 <= s.len) {
      uint64_t w;
      memcpy(&w, p + i, sizeof(w));
      if (w & 0x8080808080808080ULL) {
        break;
      }
      i += 8;
    }
    while (i < s.len && p[i] < 128) {
      i++;
    }
    if (i == s.len) {
      break;
    }
    unsigned char c = p[i++];
    unsigned extra;
    uint32_t code;
    uint32_t minimum;
    if (c >= 0xc2 && c <= 0xdf) {
      extra = 1;
      code = c & 31;
      minimum = 0x80;
    } else if (c >= 0xe0 && c <= 0xef) {
      extra = 2;
      code = c & 15;
      minimum = 0x800;
    } else if (c >= 0xf0 && c <= 0xf4) {
      extra = 3;
      code = c & 7;
      minimum = 0x10000;
    } else {
      return false;
    }
    if (extra > s.len - i) {
      return false;
    }
    while (extra--) {
      c = p[i++];
      if ((c & 0xc0) != 0x80) {
        return false;
      }
      code = (code << 6) | (c & 63);
    }
    if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) {
      return false;
    }
  }
  return true;
}
static ddc_profile_status intern_string(
    ddc_profile *p, const char *data, size_t n, ddc_profile_id *out
) {
  key k = {data, n, STRING};
  string_map_itr it = string_map_get(&p->strings, k);
  if (!string_map_is_end(it)) {
    if (it.data->val.generation == p->generation) {
      *out = make_id(p, it.data->val.index);
      return DDC_PROFILE_OK;
    }
    /* Cached bytes were already UTF-8 validated when inserted. */
    if (p->entry_count >= UINT32_MAX - 1) {
      return DDC_PROFILE_LIMIT;
    }
    if (!grow(
            p,
            (void **)&p->entries,
            &p->entry_capacity,
            p->entry_count ? p->entry_count + 1 : ENTRY_FLOOR,
            sizeof(entry)
        )) {
      return DDC_PROFILE_NOMEM;
    }
    uint32_t index = (uint32_t)p->entry_count;
    it.data->val.generation = p->generation;
    it.data->val.index = index;
    entry *e = &p->entries[p->entry_count];
    e->k = it.data->key;
    e->wire = ++p->string_count;
    *out = make_id(p, (uint32_t)p->entry_count++);
    return DDC_PROFILE_OK;
  }
  if (!utf8_ok((ddc_profile_string_view){data, n})) {
    return DDC_PROFILE_INVALID;
  }
  if (p->entry_count >= UINT32_MAX - 1) {
    return DDC_PROFILE_LIMIT;
  }
  if (!grow(
          p,
          (void **)&p->entries,
          &p->entry_capacity,
          p->entry_count ? p->entry_count + 1 : ENTRY_FLOOR,
          sizeof(entry)
      )) {
    return DDC_PROFILE_NOMEM;
  }
  if (!string_map_reserve(&p->strings, STRING_FLOOR)) {
    return DDC_PROFILE_NOMEM;
  }
  arena *owner;
  void *copy = block_alloc(p, &p->string_blocks, &p->string_cursor, n, &owner);
  if (!copy) {
    return DDC_PROFILE_NOMEM;
  }
  memcpy(copy, data, n);
  k.data = copy;
  uint32_t index = (uint32_t)p->entry_count;
  cached_string value = {p->generation, index};
  it = string_map_insert(&p->strings, k, value);
  if (string_map_is_end(it)) {
    rollback_payload(p, &p->string_blocks, &p->string_cursor, owner, n);
    return DDC_PROFILE_NOMEM;
  }
  entry *e = &p->entries[p->entry_count];
  e->k = it.data->key;
  e->wire = ++p->string_count;
  *out = make_id(p, (uint32_t)p->entry_count++);
  return DDC_PROFILE_OK;
}
static ddc_profile_status intern(
    ddc_profile *p, uint32_t kind, const void *data, size_t n, ddc_profile_id *out
) {
  if (!p || !out || (!data && n)) {
    return DDC_PROFILE_INVALID;
  }
  if (kind == STRING) {
    return intern_string(p, (const char *)data, n, out);
  }
  key k = {data, n, kind};
  intern_map_itr hit = intern_map_get(&p->interns, k);
  if (!intern_map_is_end(hit)) {
    *out = make_id(p, hit.data->val);
    return DDC_PROFILE_OK;
  }
  if (p->entry_count >= UINT32_MAX - 1) {
    return DDC_PROFILE_LIMIT;
  }
  if (!grow(
          p,
          (void **)&p->entries,
          &p->entry_capacity,
          p->entry_count ? p->entry_count + 1 : ENTRY_FLOOR,
          sizeof(entry)
      )) {
    return DDC_PROFILE_NOMEM;
  }
  if (!intern_map_reserve(&p->interns, ENTRY_FLOOR)) {
    return DDC_PROFILE_NOMEM;
  }
  arena *owner;
  void *copy = block_alloc(p, &p->arena, &p->arena_cursor, n, &owner);
  if (!copy) {
    return DDC_PROFILE_NOMEM;
  }
  if (n) {
    memcpy(copy, data, n);
  }
  k.data = copy;
  uint32_t index = (uint32_t)p->entry_count;
  if (intern_map_is_end(intern_map_insert(&p->interns, k, index))) {
    rollback_payload(p, &p->arena, &p->arena_cursor, owner, n);
    return DDC_PROFILE_NOMEM;
  }
  p->arena_used += aligned_size(n ? n : 1);
  entry *e = &p->entries[p->entry_count];
  e->k = k;
  e->wire = index + 1;
  if (kind == MAPPING) {
    e->mapping_flags = 0;
  }
  *out = make_id(p, (uint32_t)p->entry_count++);
  return DDC_PROFILE_OK;
}
ddc_profile_status ddc_profile_intern_string(
    ddc_profile *p, ddc_profile_string_view s, ddc_profile_id *out
) {
  if (!p || !out || (!s.ptr && s.len)) {
    return DDC_PROFILE_INVALID;
  }
  if (!s.len) {
    *out = 0;
    return DDC_PROFILE_OK;
  }
  return intern(p, STRING, s.ptr, s.len, out);
}
ddc_profile_status ddc_profile_intern_mapping(
    ddc_profile *p, const ddc_profile_mapping *m, ddc_profile_id *out
) {
  if (!p || !m || !valid(p, m->filename, STRING) || !valid(p, m->build_id, STRING) ||
      m->memory_limit < m->memory_start) {
    return DDC_PROFILE_INVALID;
  }
  return intern(p, MAPPING, m, sizeof(*m), out);
}
ddc_profile_status ddc_profile_intern_function(
    ddc_profile *p, const ddc_profile_function *f, ddc_profile_id *out
) {
  if (!p || !f || !valid(p, f->name, STRING) || !valid(p, f->system_name, STRING) ||
      !valid(p, f->filename, STRING)) {
    return DDC_PROFILE_INVALID;
  }
  return intern(p, FUNCTION, f, sizeof(*f), out);
}
ddc_profile_status ddc_profile_intern_location(
    ddc_profile *p, const ddc_profile_location *l, ddc_profile_id *out
) {
  if (!p || !l || !valid(p, l->mapping, MAPPING) || !valid(p, l->function, FUNCTION)) {
    return DDC_PROFILE_INVALID;
  }
  ddc_profile_location location = *l;
  ddc_profile_status status = intern(p, LOCATION, &location, sizeof(location), out);
  if (status == DDC_PROFILE_OK && location.mapping && location.function) {
    entry *mapping = lookup(p, location.mapping, MAPPING);
    const ddc_profile_function *function =
        lookup(p, location.function, FUNCTION)->k.data;
    if (function->name || function->system_name) {
      mapping->mapping_flags |= MAPPING_HAS_FUNCTIONS;
    }
    if (function->filename) {
      mapping->mapping_flags |= MAPPING_HAS_FILENAMES;
    }
    if (location.line) {
      mapping->mapping_flags |= MAPPING_HAS_LINE_NUMBERS;
    }
  }
  return status;
}
ddc_profile_status ddc_profile_intern_stack(
    ddc_profile *p, const ddc_profile_id *ids, size_t n, ddc_profile_id *out
) {
  if (!p || !out || (!ids && n)) {
    return DDC_PROFILE_INVALID;
  }
  if (n > DDC_PROFILE_MAX_STACK_DEPTH) {
    return DDC_PROFILE_LIMIT;
  }
  uint8_t packed[5 * DDC_PROFILE_MAX_STACK_DEPTH];
  uint8_t *end = packed;
  for (size_t i = 0; i < n; i++) {
    entry *location = lookup(p, ids[i], LOCATION);
    if (!location) {
      return DDC_PROFILE_INVALID;
    }
    end = pack_frame(end, location->wire);
  }
  return intern(p, STACK, packed, (size_t)(end - packed), out);
}
ddc_profile_status ddc_profile_intern_labels(
    ddc_profile *p, const ddc_profile_label *labels, size_t n, ddc_profile_id *out
) {
  if (!p || !out || (!labels && n) || n > SIZE_MAX / (5 * sizeof(uint64_t))) {
    return DDC_PROFILE_INVALID;
  }
  bool needs_empty_label = false;
  for (size_t i = 0; i < n; i++) {
    const ddc_profile_label *l = &labels[i];
    if (!lookup(p, l->key, STRING) || !valid(p, l->str, STRING) ||
        !valid(p, l->num_unit, STRING) || l->is_numeric > 1 ||
        (l->is_numeric ? l->str != 0 : (l->num != 0 || l->num_unit != 0))) {
      return DDC_PROFILE_INVALID;
    }
    if (l->is_numeric ? (!l->num && !l->num_unit) : !l->str) {
      needs_empty_label = true;
    }
  }
  /* Do not hash caller padding. Canonical labels are arrays of five uint64s. */
  size_t bytes = n * 5 * sizeof(uint64_t);
  uint64_t local[40];
  uint64_t *v = bytes > sizeof(local) ? allocate(p, bytes) : local;
  if (!v) {
    return DDC_PROFILE_NOMEM;
  }
  for (size_t i = 0; i < n; i++) {
    v[5 * i] = labels[i].key;
    v[(5 * i) + 1] = labels[i].str;
    v[(5 * i) + 2] = labels[i].num_unit;
    v[(5 * i) + 3] = (uint64_t)labels[i].num;
    v[(5 * i) + 4] = labels[i].is_numeric;
  }
  ddc_profile_status s = intern(p, LABELS, v, bytes, out);
  if (v != local) {
    release(p, v, bytes);
  }
  if (s == DDC_PROFILE_OK && needs_empty_label) {
    p->needs_empty_label = true;
  }
  return s;
}
static size_t maximum(size_t a, size_t b) { return a > b ? a : b; }
static bool excessive(size_t capacity, size_t need) {
  return need <= SIZE_MAX / 4 && capacity > 4 * need;
}
ddc_profile_status ddc_profile_clear_strings(ddc_profile *p) {
  if (!p || p->entry_count || p->count) {
    return DDC_PROFILE_INVALID;
  }
  string_map_cleanup(&p->strings);
  string_map_init(&p->strings, p);
  free_blocks(p, p->string_blocks);
  p->string_blocks = p->string_cursor = NULL;
  return DDC_PROFILE_OK;
}
ddc_profile_status ddc_profile_reset(ddc_profile *p) {
  if (!p) {
    return DDC_PROFILE_INVALID;
  }
  /* Never wrap and accidentally validate old IDs. */
  if (p->generation == UINT32_MAX) {
    return DDC_PROFILE_LIMIT;
  }
  if (p->successful_output_pending) {
    p->recent[p->recent_slot] =
        (demand){p->count, p->entry_count, sample_map_size(&p->sums), p->arena_used};
    p->recent_slot = (p->recent_slot + 1) % 3;
  }
  demand keep = {observation_floor(p), ENTRY_FLOOR, SUM_FLOOR, ARENA_FLOOR};
  for (size_t i = 0; i < 3; i++) {
    keep.observations = maximum(keep.observations, p->recent[i].observations);
    keep.entries = maximum(keep.entries, p->recent[i].entries);
    keep.sums = maximum(keep.sums, p->recent[i].sums);
    keep.arena_bytes = maximum(keep.arena_bytes, p->recent[i].arena_bytes);
  }
  intern_map_clear(&p->interns);
  sample_map_clear(&p->sums);
  if (keep.entries <= SIZE_MAX / 8 &&
      intern_map_bucket_count(&p->interns) > keep.entries * 8) {
    intern_map_cleanup(&p->interns);
    intern_map_init(&p->interns, p);
  }
  if (keep.sums <= SIZE_MAX / 8 && sample_map_bucket_count(&p->sums) > keep.sums * 8) {
    sample_map_cleanup(&p->sums);
    sample_map_init(&p->sums, p);
  }
  if (excessive(p->entry_capacity, keep.entries)) {
    release(p, p->entries, p->entry_capacity * sizeof(entry));
    p->entries = NULL;
    p->entry_capacity = 0;
  }
  if (excessive(p->capacity, keep.observations)) {
    release(p, p->observations, p->capacity * p->stride);
    p->observations = NULL;
    p->capacity = 0;
  }
  size_t retained = 0;
  size_t arena_limit =
      keep.arena_bytes <= SIZE_MAX / 4 ? 4 * keep.arena_bytes : SIZE_MAX;
  arena **link = &p->arena;
  while (*link) {
    arena *a = *link;
    if (a->capacity > arena_limit || retained > arena_limit - a->capacity) {
      *link = a->next;
      release(p, a, sizeof(arena) + a->capacity);
      continue;
    }
    retained += a->capacity;
    a->used = 0;
    link = &a->next;
  }
  p->arena_cursor = p->arena;
  p->arena_used = p->entry_count = p->count = p->string_count = 0;
  p->timestamp_key = 0;
  p->successful_output_pending = false;
  p->needs_empty_label = false;
  p->has_timestamps = false;
  ++p->generation;
  return DDC_PROFILE_OK;
}
void ddc_profile_destroy(ddc_profile *p) {
  if (!p) {
    return;
  }
  intern_map_cleanup(&p->interns);
  sample_map_cleanup(&p->sums);
  string_map_cleanup(&p->strings);
  free_blocks(p, p->arena);
  free_blocks(p, p->string_blocks);
  release(p, p->entries, p->entry_capacity * sizeof(entry));
  release(p, p->observations, p->capacity * p->stride);
  release(p, p->workspace, p->workspace_size);
  release(p, p->config, p->config_size);
  release(p, p->types, p->types_size);
  ddc_profile_allocator a = p->allocator;
  a.free(a.context, p, sizeof(*p));
}
static ddc_profile_status prepare_workspace(ddc_profile *p) {
  if (p->workspace) {
    return DDC_PROFILE_OK;
  }
  ZSTD_compressionParameters params = ZSTD_getCParams(1, 0, 0);
  params.windowLog = 17;
  size_t zstd_size = ZSTD_estimateCStreamSize_usingCParams(params);
  if (ZSTD_isError(zstd_size)) {
    return DDC_PROFILE_COMPRESSION;
  }
  if (zstd_size > SIZE_MAX - (2 * (size_t)STAGING_SIZE)) {
    return DDC_PROFILE_NOMEM;
  }
  size_t total = zstd_size + (2 * (size_t)STAGING_SIZE);
  p->workspace = allocate(p, total);
  if (!p->workspace) {
    return DDC_PROFILE_NOMEM;
  }
  p->zstd_size = zstd_size;
  p->workspace_size = total;
  return DDC_PROFILE_OK;
}
ddc_profile_status ddc_profile_create(
    const ddc_profile_value_type *types,
    size_t n,
    int64_t period,
    const ddc_profile_allocator *a,
    ddc_profile **out
) {
  if (!out) {
    return DDC_PROFILE_INVALID;
  }
  *out = NULL;
  if (!types || !n || n > (SIZE_MAX - sizeof(observation)) / sizeof(int64_t) ||
      n > SIZE_MAX / sizeof(value_type) || period < 0 ||
      (a && (!a->alloc || !a->free))) {
    return DDC_PROFILE_INVALID;
  }
  size_t bytes = 0;
  for (size_t i = 0; i < n; i++) {
    ddc_profile_value_type type = types[i];
    size_t t = type.type.len;
    size_t u = type.unit.len;
    if (u > SIZE_MAX - 2 || t > SIZE_MAX - u - 2 || bytes > SIZE_MAX - t - u - 2) {
      return DDC_PROFILE_LIMIT;
    }
    if (!utf8_ok(type.type) || !utf8_ok(type.unit)) {
      return DDC_PROFILE_INVALID;
    }
    bytes += t + u + 2;
  }
  ddc_profile_allocator alloc =
      a ? *a : (ddc_profile_allocator){NULL, default_alloc, default_free};
  ddc_profile *p = alloc.alloc(alloc.context, sizeof(*p));
  if (!p) {
    return DDC_PROFILE_NOMEM;
  }
  memset(p, 0, sizeof(*p));
  p->allocator = alloc;
  p->generation = 1;
  intern_map_init(&p->interns, p);
  sample_map_init(&p->sums, p);
  string_map_init(&p->strings, p);
  p->stride = sizeof(observation) + n * sizeof(int64_t);
  p->type_count = n;
  p->period = period;
  p->config_size = bytes;
  p->types_size = n * sizeof(value_type);
  p->config = allocate(p, bytes);
  p->types = allocate(p, p->types_size);
  if (!p->config || !p->types) {
    ddc_profile_destroy(p);
    return DDC_PROFILE_NOMEM;
  }
  char *s = p->config;
  for (size_t i = 0; i < n; i++) {
    ddc_profile_value_type type = types[i];
    p->types[i] = (value_type){0, 0, type.type.len, type.unit.len};
    if (type.type.len) {
      memcpy(s, type.type.ptr, type.type.len);
    }
    s += type.type.len;
    *s++ = 0;
    if (type.unit.len) {
      memcpy(s, type.unit.ptr, type.unit.len);
    }
    s += type.unit.len;
    *s++ = 0;
  }
  /* Normal floors are paid at creation, not on the first sampled record. */
  arena *owner;
  if (!grow(p, (void **)&p->entries, &p->entry_capacity, ENTRY_FLOOR, sizeof(entry)) ||
      !grow(
          p, (void **)&p->observations, &p->capacity, observation_floor(p), p->stride
      ) ||
      !intern_map_reserve(&p->interns, ENTRY_FLOOR) ||
      !sample_map_reserve(&p->sums, SUM_FLOOR) ||
      !string_map_reserve(&p->strings, STRING_FLOOR) ||
      !block_alloc(p, &p->arena, &p->arena_cursor, 1, &owner)) {
    ddc_profile_destroy(p);
    return DDC_PROFILE_NOMEM;
  }
  p->arena->used = 0;
  if (!block_alloc(p, &p->string_blocks, &p->string_cursor, 1, &owner)) {
    ddc_profile_destroy(p);
    return DDC_PROFILE_NOMEM;
  }
  p->string_blocks->used = 0;
  ddc_profile_status status = prepare_workspace(p);
  if (status != DDC_PROFILE_OK) {
    ddc_profile_destroy(p);
    return status;
  }
  *out = p;
  return DDC_PROFILE_OK;
}
static int64_t add_saturating(int64_t a, int64_t b) {
  if (b > 0 && a > INT64_MAX - b) {
    return INT64_MAX;
  }
  if (b < 0 && a < INT64_MIN - b) {
    return INT64_MIN;
  }
  return a + b;
}
ddc_profile_status ddc_profile_record(
    ddc_profile *p,
    ddc_profile_id stack,
    ddc_profile_id labels,
    const int64_t *values,
    size_t n,
    int has_timestamp,
    int64_t timestamp
) {
  if (!p || !values || n != p->type_count ||
      (has_timestamp != 0 && has_timestamp != 1) || !lookup(p, stack, STACK) ||
      !lookup(p, labels, LABELS)) {
    return DDC_PROFILE_INVALID;
  }
  sample_key k = {stack, labels};
  if (!has_timestamp) {
    sample_map_itr it = sample_map_get(&p->sums, k);
    if (!sample_map_is_end(it)) {
      int64_t *v = (int64_t *)(p->observations + (it.data->val * p->stride) +
                               sizeof(observation));
      for (size_t i = 0; i < n; i++) {
        v[i] = add_saturating(v[i], values[i]);
      }
      return DDC_PROFILE_OK;
    }
  }
  if (p->count == SIZE_MAX || !grow(
                                  p,
                                  (void **)&p->observations,
                                  &p->capacity,
                                  p->count ? p->count + 1 : observation_floor(p),
                                  p->stride
                              )) {
    return DDC_PROFILE_NOMEM;
  }
  if (!has_timestamp && (!sample_map_reserve(&p->sums, SUM_FLOOR) ||
                         sample_map_is_end(sample_map_insert(&p->sums, k, p->count)))) {
    return DDC_PROFILE_NOMEM;
  }
  observation *o = (observation *)(p->observations + (p->count * p->stride));
  o->stack = stack;
  o->labels = labels;
  o->timestamp = timestamp;
  o->has_timestamp = (uint64_t)has_timestamp;
  memcpy(o + 1, values, n * sizeof(int64_t));
  if (has_timestamp) {
    p->has_timestamps = true;
    if (!timestamp) {
      p->needs_empty_label = true;
    }
  }
  ++p->count;
  return DDC_PROFILE_OK;
}

/* Low-level nanopb encoding keeps arbitrary strings/stacks out of fixed-size
 * generated structs. Submessage lengths use nanopb's sizing stream, not a buffer. */
static bool field(pb_ostream_t *s, uint32_t tag, uint64_t v) {
  return pb_encode_tag(s, PB_WT_VARINT, tag) && pb_encode_varint(s, v);
}
typedef bool (*emit_fn)(pb_ostream_t *, ddc_profile *, const void *);
static bool message(
    pb_ostream_t *s, uint32_t tag, emit_fn f, ddc_profile *p, const void *v
) {
  pb_ostream_t size = PB_OSTREAM_SIZING;
  if (!f(&size, p, v) || !pb_encode_tag(s, PB_WT_STRING, tag) ||
      !pb_encode_varint(s, size.bytes_written)) {
    return false;
  }
  if (!s->callback) {
    return pb_write(s, NULL, size.bytes_written);
  }
  return f(s, p, v);
}
static bool emit_type(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const value_type *t = v;
  return field(s, 1, wire(p, t->type)) && field(s, 2, wire(p, t->unit));
}
static bool emit_mapping(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const entry *e = v;
  const ddc_profile_mapping *m = e->k.data;
  return field(s, 1, e->wire) && field(s, 2, m->memory_start) &&
         field(s, 3, m->memory_limit) && field(s, 4, m->file_offset) &&
         field(s, 5, wire(p, m->filename)) && field(s, 6, wire(p, m->build_id)) &&
         (!(e->mapping_flags & MAPPING_HAS_FUNCTIONS) || field(s, 7, 1)) &&
         (!(e->mapping_flags & MAPPING_HAS_FILENAMES) || field(s, 8, 1)) &&
         (!(e->mapping_flags & MAPPING_HAS_LINE_NUMBERS) || field(s, 9, 1));
}
static bool emit_function(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const entry *e = v;
  const ddc_profile_function *f = e->k.data;
  return field(s, 1, e->wire) && field(s, 2, wire(p, f->name)) &&
         field(s, 3, wire(p, f->system_name)) && field(s, 4, wire(p, f->filename)) &&
         field(s, 5, (uint64_t)f->start_line);
}
static bool emit_line(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const ddc_profile_location *l = v;
  return field(s, 1, wire(p, l->function)) && field(s, 2, (uint64_t)l->line);
}
static bool emit_location(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const entry *e = v;
  const ddc_profile_location *l = e->k.data;
  return field(s, 1, e->wire) && field(s, 2, wire(p, l->mapping)) &&
         field(s, 3, l->address) && (!l->function || message(s, 4, emit_line, p, l));
}
static bool emit_label(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const uint64_t *l = v;
  /* Google's pprof reader classifies labels by values, not tag presence. */
  uint64_t empty = (uint64_t)p->string_count + 1;
  uint64_t unit = l[2] || l[3] ? wire(p, l[2]) : empty;
  return field(s, 1, wire(p, l[0])) &&
         (l[4] ? (field(s, 3, l[3]) && field(s, 4, unit))
               : field(s, 2, l[1] ? wire(p, l[1]) : empty));
}
static bool emit_stack(pb_ostream_t *s, const entry *stack) {
  return !stack->k.size ||
         (pb_encode_tag(s, PB_WT_STRING, 1) && pb_encode_varint(s, stack->k.size) &&
          pb_write(s, stack->k.data, stack->k.size));
}
static bool emit_sample(pb_ostream_t *s, ddc_profile *p, const void *v) {
  const observation *o = v;
  entry *stack = lookup(p, o->stack, STACK);
  entry *labels = lookup(p, o->labels, LABELS);
  const int64_t *values = (const int64_t *)(o + 1);
  if (!emit_stack(s, stack)) {
    return false;
  }
  for (size_t i = 0; i < p->type_count; i++) {
    if (!field(s, 2, (uint64_t)values[i])) {
      return false;
    }
  }
  const uint64_t *ls = labels->k.data;
  for (size_t i = 0; i < labels->k.size / (5 * sizeof(uint64_t)); i++) {
    if (!message(s, 3, emit_label, p, ls + (i * 5))) {
      return false;
    }
  }
  if (o->has_timestamp) {
    uint64_t ts[5] = {p->timestamp_key, 0, 0, (uint64_t)o->timestamp, 1};
    if (!message(s, 3, emit_label, p, ts)) {
      return false;
    }
  }
  return true;
}
typedef struct {
  ZSTD_CCtx *zstd;
  ddc_profile_sink sink;
  void *context;
  ddc_profile_status status;
  size_t used;
  uint8_t *input, *output;
} compressor;
static bool compress_chunk(compressor *c, ZSTD_EndDirective mode) {
  ZSTD_inBuffer in = {c->input, c->used, 0};
  size_t remaining;
  do {
    ZSTD_outBuffer out = {c->output, STAGING_SIZE, 0};
    remaining = ZSTD_compressStream2(c->zstd, &out, &in, mode);
    if (ZSTD_isError(remaining)) {
      c->status = DDC_PROFILE_COMPRESSION;
      return false;
    }
    if (out.pos && c->sink(c->context, c->output, out.pos) != DDC_PROFILE_OK) {
      c->status = DDC_PROFILE_OUTPUT;
      return false;
    }
  } while (in.pos < in.size || (mode == ZSTD_e_end && remaining));
  c->used = 0;
  return true;
}
static bool compressed_write(pb_ostream_t *s, const pb_byte_t *bytes, size_t n) {
  compressor *c = s->state;
  while (n) {
    size_t amount = (size_t)STAGING_SIZE - c->used;
    if (amount > n) {
      amount = n;
    }
    memcpy(c->input + c->used, bytes, amount);
    c->used += amount;
    bytes += amount;
    n -= amount;
    if (c->used == STAGING_SIZE && !compress_chunk(c, ZSTD_e_continue)) {
      return false;
    }
  }
  return true;
}
/* Keep the extracted wire-field order intact. */
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
ddc_profile_status ddc_profile_serialize(
    ddc_profile *p, int64_t start, int64_t end, ddc_profile_sink sink, void *context
) {
  if (!p || !sink || end < start || (start < 0 && end > INT64_MAX + start)) {
    return DDC_PROFILE_INVALID;
  }
  const char *config = p->config;
  for (size_t i = 0; i < p->type_count; i++) {
    ddc_profile_status st = ddc_profile_intern_string(
        p, (ddc_profile_string_view){config, p->types[i].type_len}, &p->types[i].type
    );
    if (st != DDC_PROFILE_OK) {
      return st;
    }
    config += p->types[i].type_len + 1;
    st = ddc_profile_intern_string(
        p, (ddc_profile_string_view){config, p->types[i].unit_len}, &p->types[i].unit
    );
    if (st != DDC_PROFILE_OK) {
      return st;
    }
    config += p->types[i].unit_len + 1;
  }
  if (p->has_timestamps) {
    ddc_profile_status st = ddc_profile_intern_string(
        p, (ddc_profile_string_view){"end_timestamp_ns", 16}, &p->timestamp_key
    );
    if (st != DDC_PROFILE_OK) {
      return st;
    }
  }
  compressor c = {0};
  c.sink = sink;
  c.context = context;
  c.input = (uint8_t *)p->workspace + p->zstd_size;
  c.output = c.input + STAGING_SIZE;
  c.zstd = ZSTD_initStaticCCtx(p->workspace, p->zstd_size);
  if (!c.zstd ||
      ZSTD_isError(ZSTD_CCtx_setParameter(c.zstd, ZSTD_c_compressionLevel, 1)) ||
      ZSTD_isError(ZSTD_CCtx_setParameter(c.zstd, ZSTD_c_windowLog, 17))) {
    return DDC_PROFILE_COMPRESSION;
  }
  pb_ostream_t s = {compressed_write, &c, SIZE_MAX, 0, NULL};
  bool ok = true;
  for (size_t i = 0; i < p->type_count && ok; i++) {
    ok = message(&s, 1, emit_type, p, &p->types[i]);
  }
  for (size_t i = 0; i < p->entry_count && ok; i++) {
    entry *e = &p->entries[i];
    switch (e->k.kind) {
      case MAPPING:
        ok = message(&s, 3, emit_mapping, p, e);
        break;
      case FUNCTION:
        ok = message(&s, 5, emit_function, p, e);
        break;
      case LOCATION:
        ok = message(&s, 4, emit_location, p, e);
        break;
      default:
        break;
    }
  }
  /* The string table starts with the mandatory empty string at index zero. */
  ok = ok && pb_encode_tag(&s, PB_WT_STRING, 6) &&
       pb_encode_string(&s, (const pb_byte_t *)"", 0);
  for (size_t i = 0; i < p->entry_count && ok; i++) {
    entry *e = &p->entries[i];
    if (e->k.kind == STRING) {
      ok = pb_encode_tag(&s, PB_WT_STRING, 6) &&
           pb_encode_string(&s, e->k.data, e->k.size);
    }
  }
  if (p->needs_empty_label) {
    ok = ok && pb_encode_tag(&s, PB_WT_STRING, 6) &&
         pb_encode_string(&s, (const pb_byte_t *)"", 0);
  }
  ok = ok && field(&s, 9, (uint64_t)start) && field(&s, 10, (uint64_t)(end - start)) &&
       message(&s, 11, emit_type, p, &p->types[0]) &&
       field(&s, 12, (uint64_t)p->period);
  for (size_t i = 0; i < p->count && ok; i++) {
    ok = message(&s, 2, emit_sample, p, p->observations + (i * p->stride));
  }
  if (ok) {
    ok = compress_chunk(&c, ZSTD_e_end);
  }
  if (ok) {
    p->successful_output_pending = true;
    return DDC_PROFILE_OK;
  }
  return c.status != DDC_PROFILE_OK ? c.status : DDC_PROFILE_LIMIT;
}
