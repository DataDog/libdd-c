/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "ddc/profiling.h"
#include "rapidhash.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

enum { STRING = 1, MAPPING, FUNCTION, LOCATION, STACK, LABELS };
enum {
  MAPPING_HAS_FUNCTIONS = 1,
  MAPPING_HAS_FILENAMES = 2,
  MAPPING_HAS_LINE_NUMBERS = 4
};
enum {
  ENTRY_FLOOR = 1024,
  SUM_FLOOR = 256,
  STRING_FLOOR = 256,
  ARENA_FLOOR = 16384,
  OBS_FLOOR = 8192,
  OBS_BYTES = 384 * 1024,
  STAGING_SIZE = 16384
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

/* Padding-free canonical internal metadata using resolved 32-bit wire IDs. */
typedef struct {
  uint64_t memory_start, memory_limit, file_offset;
  uint32_t filename, build_id;
} stored_mapping;
typedef struct {
  uint32_t name, system_name, filename, reserved;
  int64_t start_line;
} stored_function;
typedef struct {
  uint32_t mapping, function;
  uint64_t address;
  int64_t line;
} stored_location;
typedef struct {
  uint32_t key, str, num_unit, is_numeric;
  int64_t num;
} stored_label;
_Static_assert(sizeof(stored_mapping) == 32, "stored_mapping padding");
_Static_assert(sizeof(stored_function) == 24, "stored_function padding");
_Static_assert(sizeof(stored_location) == 24, "stored_location padding");
_Static_assert(sizeof(stored_label) == 24, "stored_label padding");

typedef struct {
  size_t observations, entries, sums, arena_bytes;
} demand;
typedef struct {
  key k;
  /* STACK keys are canonical packed varints, also used directly on the wire. */
  uint32_t wire, mapping_flags;
} entry;
typedef uint64_t sample_key;
static uint64_t sample_hash(sample_key k) {
#ifdef DDC_PROFILE_TEST_COLLISIONS
  (void)k;
  return 1;
#else
  return rapid_mix(k ^ 0x2d358dccaa6c78a5ULL, 0x8bb84b93962eacc9ULL);
#endif
}
static bool sample_equal(sample_key a, sample_key b) { return a == b; }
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
/* Eight-byte aligned header; values immediately follow this header. */
typedef struct {
  uint32_t stack_idx, labels_idx;
  int64_t timestamp;
  uint64_t has_timestamp;
} observation;
_Static_assert(sizeof(observation) == 24, "observation alignment");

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
  uint32_t generation, string_count, mapping_count, function_count, location_count;
  uint8_t *observations;
  size_t count, capacity, stride, type_count;
  /* Config is kept independently of generation-scoped interned strings. */
  char *config;
  size_t config_size;
  value_type *types;
  size_t types_size;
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
  uint32_t i = (uint32_t)id - 1;
  if ((id >> 32) != p->generation || i >= p->entry_count) {
    return NULL;
  }
  entry *e = &p->entries[i];
  return e->k.kind == kind ? e : NULL;
}
static bool resolve_wire(
    ddc_profile *p, ddc_profile_id id, uint32_t kind, uint32_t *out
) {
  if (!id) {
    *out = 0;
    return true;
  }
  entry *e = lookup(p, id, kind);
  if (!e) {
    return false;
  }
  *out = e->wire;
  return true;
}
static uint32_t wire(ddc_profile *p, ddc_profile_id id) {
  return id ? p->entries[(uint32_t)id - 1].wire : 0;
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
static uint8_t *pack_frame(uint8_t *out, uint32_t id) {
  while (id >= 0x80u) {
    *out++ = (uint8_t)((id & 0x7fu) | 0x80u);
    id >>= 7;
  }
  *out++ = (uint8_t)id;
  return out;
}
static uint32_t next_wire(ddc_profile *p, uint32_t kind) {
  switch (kind) {
    case MAPPING:
      return ++p->mapping_count;
    case FUNCTION:
      return ++p->function_count;
    case LOCATION:
      return ++p->location_count;
    default:
      return 0;
  }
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
    e->mapping_flags = 0;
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
  e->mapping_flags = 0;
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
  e->mapping_flags = 0;
  e->wire = next_wire(p, kind);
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
  return intern_string(p, s.ptr, s.len, out);
}
ddc_profile_status ddc_profile_intern_mapping(
    ddc_profile *p, const ddc_profile_mapping *m, ddc_profile_id *out
) {
  uint32_t filename = 0;
  uint32_t build_id = 0;
  if (!p || !m || !resolve_wire(p, m->filename, STRING, &filename) ||
      !resolve_wire(p, m->build_id, STRING, &build_id) ||
      m->memory_limit < m->memory_start) {
    return DDC_PROFILE_INVALID;
  }
  stored_mapping sm = {
      m->memory_start, m->memory_limit, m->file_offset, filename, build_id
  };
  return intern(p, MAPPING, &sm, sizeof(sm), out);
}
ddc_profile_status ddc_profile_intern_function(
    ddc_profile *p, const ddc_profile_function *f, ddc_profile_id *out
) {
  uint32_t name = 0;
  uint32_t system_name = 0;
  uint32_t filename = 0;
  if (!p || !f || !resolve_wire(p, f->name, STRING, &name) ||
      !resolve_wire(p, f->system_name, STRING, &system_name) ||
      !resolve_wire(p, f->filename, STRING, &filename)) {
    return DDC_PROFILE_INVALID;
  }
  stored_function sf = {name, system_name, filename, 0, f->start_line};
  return intern(p, FUNCTION, &sf, sizeof(sf), out);
}
ddc_profile_status ddc_profile_intern_location(
    ddc_profile *p, const ddc_profile_location *l, ddc_profile_id *out
) {
  uint32_t mapping_wire = 0;
  uint32_t function_wire = 0;
  if (!p || !l || !resolve_wire(p, l->mapping, MAPPING, &mapping_wire) ||
      !resolve_wire(p, l->function, FUNCTION, &function_wire)) {
    return DDC_PROFILE_INVALID;
  }
  ddc_profile_id mapping_id = l->mapping;
  ddc_profile_id function_id = l->function;
  int64_t line = l->line;
  stored_location sl = {mapping_wire, function_wire, l->address, line};
  ddc_profile_status status = intern(p, LOCATION, &sl, sizeof(sl), out);
  if (status == DDC_PROFILE_OK && mapping_id && function_id) {
    entry *mapping = &p->entries[(uint32_t)mapping_id - 1];
    const stored_function *function = p->entries[(uint32_t)function_id - 1].k.data;
    if (function->name || function->system_name) {
      mapping->mapping_flags |= MAPPING_HAS_FUNCTIONS;
    }
    if (function->filename) {
      mapping->mapping_flags |= MAPPING_HAS_FILENAMES;
    }
    if (line) {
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
  /* Hoist loop invariants so uint8_t writes do not block reloading p fields. */
  const uint32_t gen = p->generation;
  const size_t entry_count = p->entry_count;
  const entry *entries = p->entries;
  for (size_t i = 0; i < n; i++) {
    ddc_profile_id id = ids[i];
    uint32_t idx = (uint32_t)id - 1;
    if ((id >> 32) != gen || idx >= entry_count || entries[idx].k.kind != LOCATION) {
      return DDC_PROFILE_INVALID;
    }
    end = pack_frame(end, entries[idx].wire);
  }
  return intern(p, STACK, packed, (size_t)(end - packed), out);
}
static bool convert_label(
    ddc_profile *p, const ddc_profile_label *l, stored_label *out, bool *needs_empty
) {
  entry *key_entry = lookup(p, l->key, STRING);
  uint32_t lstr = 0;
  uint32_t lunit = 0;
  if (!key_entry || !resolve_wire(p, l->str, STRING, &lstr) ||
      !resolve_wire(p, l->num_unit, STRING, &lunit) || l->is_numeric > 1 ||
      (l->is_numeric ? lstr != 0 : (l->num != 0 || lunit != 0))) {
    return false;
  }
  if (l->is_numeric ? (!l->num && !lunit) : !lstr) {
    *needs_empty = true;
  }
  if (out) {
    *out = (stored_label){key_entry->wire, lstr, lunit, l->is_numeric, l->num};
  }
  return true;
}
ddc_profile_status ddc_profile_intern_labels(
    ddc_profile *p, const ddc_profile_label *labels, size_t n, ddc_profile_id *out
) {
  if (!p || !out || (!labels && n) || n > SIZE_MAX / sizeof(stored_label)) {
    return DDC_PROFILE_INVALID;
  }
  bool needs_empty_label = false;
  stored_label local[16];
  stored_label *v = local;
  size_t bytes = n * sizeof(stored_label);
  if (n <= sizeof(local) / sizeof(*local)) {
    for (size_t i = 0; i < n; i++) {
      if (!convert_label(p, &labels[i], &local[i], &needs_empty_label)) {
        return DDC_PROFILE_INVALID;
      }
    }
  } else {
    for (size_t i = 0; i < n; i++) {
      if (!convert_label(p, &labels[i], NULL, &needs_empty_label)) {
        return DDC_PROFILE_INVALID;
      }
    }
    v = allocate(p, bytes);
    if (!v) {
      return DDC_PROFILE_NOMEM;
    }
    for (size_t i = 0; i < n; i++) {
      v[i] = (stored_label){wire(p, labels[i].key),
                            wire(p, labels[i].str),
                            wire(p, labels[i].num_unit),
                            labels[i].is_numeric,
                            labels[i].num};
    }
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
  p->arena_used = p->entry_count = p->count = 0;
  p->string_count = p->mapping_count = p->function_count = p->location_count = 0;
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
    const ddc_profile_allocator *a,
    ddc_profile **out
) {
  if (!out) {
    return DDC_PROFILE_INVALID;
  }
  *out = NULL;
  if (!types || !n || n > (SIZE_MAX - sizeof(observation)) / sizeof(int64_t) ||
      n > SIZE_MAX / sizeof(value_type) || (a && (!a->alloc || !a->free))) {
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
  uint32_t stack_idx = (uint32_t)stack - 1;
  uint32_t labels_idx = (uint32_t)labels - 1;
  sample_key k = ((uint64_t)stack_idx << 32) | labels_idx;
  if (!has_timestamp) {
    if (p->count < p->capacity && sample_map_bucket_count(&p->sums) > 0) {
      sample_map_itr it = sample_map_get_or_insert(&p->sums, k, p->count);
      if (sample_map_is_end(it)) {
        return DDC_PROFILE_NOMEM;
      }
      if (it.data->val != p->count) {
        int64_t *v = (int64_t *)(p->observations + (it.data->val * p->stride) +
                                 sizeof(observation));
        for (size_t i = 0; i < n; i++) {
          v[i] = add_saturating(v[i], values[i]);
        }
        return DDC_PROFILE_OK;
      }
      observation *o = (observation *)(p->observations + (p->count * p->stride));
      o->stack_idx = stack_idx;
      o->labels_idx = labels_idx;
      o->timestamp = timestamp;
      o->has_timestamp = 0;
      memcpy(o + 1, values, n * sizeof(int64_t));
      ++p->count;
      return DDC_PROFILE_OK;
    }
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
  o->stack_idx = stack_idx;
  o->labels_idx = labels_idx;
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

/* Inline protobuf wire helpers with compile-time derived worst-case bounds.
 * Samples whose worst-case encoded body fits in SAMPLE_BUF_SIZE encode in one
 * pass into a stack buffer; larger samples stream through the same helpers. */
#define DDC_PB_TAG_BYTES(tag) \
  ((tag) < 16u         ? 1u   \
   : (tag) < 2048u     ? 2u   \
   : (tag) < 262144u   ? 3u   \
   : (tag) < 33554432u ? 4u   \
                       : 5u)
enum {
  MAX_VARINT32_BYTES = 5,
  MAX_VARINT64_BYTES = 10,
  MAX_TYPE_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                        (DDC_PB_TAG_BYTES(2) + MAX_VARINT32_BYTES),
  MAX_MAPPING_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                           (DDC_PB_TAG_BYTES(2) + MAX_VARINT64_BYTES) +
                           (DDC_PB_TAG_BYTES(3) + MAX_VARINT64_BYTES) +
                           (DDC_PB_TAG_BYTES(4) + MAX_VARINT64_BYTES) +
                           (DDC_PB_TAG_BYTES(5) + MAX_VARINT32_BYTES) +
                           (DDC_PB_TAG_BYTES(6) + MAX_VARINT32_BYTES) +
                           (DDC_PB_TAG_BYTES(7) + 1) + (DDC_PB_TAG_BYTES(8) + 1) +
                           (DDC_PB_TAG_BYTES(9) + 1),
  MAX_FUNCTION_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(2) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(3) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(4) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(5) + MAX_VARINT64_BYTES),
  MAX_LINE_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                        (DDC_PB_TAG_BYTES(2) + MAX_VARINT64_BYTES),
  MAX_LOCATION_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(2) + MAX_VARINT32_BYTES) +
                            (DDC_PB_TAG_BYTES(3) + MAX_VARINT64_BYTES) +
                            DDC_PB_TAG_BYTES(4) + 1 + MAX_LINE_BODY_BYTES,
  MAX_LABEL_BODY_BYTES = (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
                         (DDC_PB_TAG_BYTES(3) + MAX_VARINT64_BYTES) +
                         (DDC_PB_TAG_BYTES(4) + MAX_VARINT32_BYTES),
  MAX_LABEL_WIRE_BYTES = DDC_PB_TAG_BYTES(3) + 1 + MAX_LABEL_BODY_BYTES,
  MAX_STACK_WIRE_BYTES = DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES +
                         (MAX_VARINT32_BYTES * DDC_PROFILE_MAX_STACK_DEPTH),
  MAX_VALUE_WIRE_BYTES = DDC_PB_TAG_BYTES(2) + MAX_VARINT64_BYTES,
  SAMPLE_FAST_LIMIT = 64,
  SAMPLE_HDR_MAX_BYTES = DDC_PB_TAG_BYTES(2) + MAX_VARINT32_BYTES,
  SAMPLE_BUF_SIZE = MAX_STACK_WIRE_BYTES + (SAMPLE_FAST_LIMIT * MAX_VALUE_WIRE_BYTES) +
                    ((SAMPLE_FAST_LIMIT + 1) * MAX_LABEL_WIRE_BYTES)
};
_Static_assert(DDC_PB_TAG_BYTES(3) == 1, "Label tag must fit in 1 byte");
_Static_assert(DDC_PB_TAG_BYTES(4) == 1, "Line tag must fit in 1 byte");
_Static_assert(MAX_LINE_BODY_BYTES < 128, "Line length must fit in 1-byte varint");
_Static_assert(MAX_LABEL_BODY_BYTES < 128, "Label length must fit in 1-byte varint");
_Static_assert(
    (DDC_PB_TAG_BYTES(1) + MAX_VARINT32_BYTES) +
            (DDC_PB_TAG_BYTES(2) + MAX_VARINT32_BYTES) <=
        MAX_LABEL_BODY_BYTES,
    "String label must fit in MAX_LABEL_BODY_BYTES"
);

static inline uint8_t *put_varint64(uint8_t *out, uint64_t v) {
  while (v >= 0x80u) {
    *out++ = (uint8_t)((v & 0x7fu) | 0x80u);
    v >>= 7;
  }
  *out++ = (uint8_t)v;
  return out;
}
static inline size_t varint64_size(uint64_t v) {
  size_t n = 1;
  while (v >= 0x80u) {
    v >>= 7;
    ++n;
  }
  return n;
}
static inline uint8_t *put_tag(uint8_t *out, uint32_t tag, uint32_t wire_type) {
  return put_varint64(out, ((uint64_t)tag << 3) | wire_type);
}
static inline uint8_t *put_field(uint8_t *out, uint32_t tag, uint64_t v) {
  out = put_tag(out, tag, 0);
  return put_varint64(out, v);
}
static inline uint8_t *encode_label_wire(
    uint8_t *out, const stored_label *l, uint32_t empty
) {
  out[0] = (3u << 3) | 2u;
  uint8_t *p = put_field(out + 2, 1, l->key);
  if (l->is_numeric) {
    uint32_t unit = l->num_unit || l->num ? l->num_unit : empty;
    p = put_field(p, 3, (uint64_t)l->num);
    p = put_field(p, 4, unit);
  } else {
    p = put_field(p, 2, l->str ? l->str : empty);
  }
  size_t len = (size_t)(p - (out + 2));
  assert(len <= MAX_LABEL_BODY_BYTES);
  out[1] = (uint8_t)len;
  assert((size_t)(p - out) <= MAX_LABEL_WIRE_BYTES);
  return p;
}
static inline size_t encode_type_body(
    uint8_t *buf, ddc_profile *p, const value_type *t
) {
  uint8_t *end = put_field(buf, 1, wire(p, t->type));
  end = put_field(end, 2, wire(p, t->unit));
  size_t len = (size_t)(end - buf);
  assert(len <= MAX_TYPE_BODY_BYTES);
  return len;
}
static inline size_t encode_mapping_body(uint8_t *buf, const entry *e) {
  const stored_mapping *m = e->k.data;
  uint8_t *end = put_field(buf, 1, e->wire);
  end = put_field(end, 2, m->memory_start);
  end = put_field(end, 3, m->memory_limit);
  end = put_field(end, 4, m->file_offset);
  end = put_field(end, 5, m->filename);
  end = put_field(end, 6, m->build_id);
  if (e->mapping_flags & MAPPING_HAS_FUNCTIONS) {
    end = put_field(end, 7, 1);
  }
  if (e->mapping_flags & MAPPING_HAS_FILENAMES) {
    end = put_field(end, 8, 1);
  }
  if (e->mapping_flags & MAPPING_HAS_LINE_NUMBERS) {
    end = put_field(end, 9, 1);
  }
  size_t len = (size_t)(end - buf);
  assert(len <= MAX_MAPPING_BODY_BYTES);
  return len;
}
static inline size_t encode_function_body(uint8_t *buf, const entry *e) {
  const stored_function *f = e->k.data;
  uint8_t *end = put_field(buf, 1, e->wire);
  end = put_field(end, 2, f->name);
  end = put_field(end, 3, f->system_name);
  end = put_field(end, 4, f->filename);
  end = put_field(end, 5, (uint64_t)f->start_line);
  size_t len = (size_t)(end - buf);
  assert(len <= MAX_FUNCTION_BODY_BYTES);
  return len;
}
static inline size_t encode_location_body(uint8_t *buf, const entry *e) {
  const stored_location *l = e->k.data;
  uint8_t *end = put_field(buf, 1, e->wire);
  end = put_field(end, 2, l->mapping);
  end = put_field(end, 3, l->address);
  if (l->function) {
    end[0] = (4u << 3) | 2u;
    uint8_t *lend = put_field(end + 2, 1, l->function);
    lend = put_field(lend, 2, (uint64_t)l->line);
    size_t llen = (size_t)(lend - (end + 2));
    assert(llen <= MAX_LINE_BODY_BYTES);
    end[1] = (uint8_t)llen;
    end = lend;
  }
  size_t len = (size_t)(end - buf);
  assert(len <= MAX_LOCATION_BODY_BYTES);
  return len;
}
static inline uint8_t *encode_stack_wire(uint8_t *out, const entry *stack) {
  if (!stack->k.size) {
    return out;
  }
  uint8_t *start = out;
  out = put_tag(out, 1, 2);
  out = put_varint64(out, stack->k.size);
  memcpy(out, stack->k.data, stack->k.size);
  out += stack->k.size;
  (void)start;
  assert((size_t)(out - start) <= MAX_STACK_WIRE_BYTES);
  return out;
}

typedef struct {
  ZSTD_CCtx *zstd;
  ddc_profile_sink sink;
  void *context;
  ddc_profile_status status;
  uint8_t *input, *output;
  size_t used;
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
static bool stream_write(compressor *c, const uint8_t *bytes, size_t n) {
  if (n <= (size_t)STAGING_SIZE - c->used) {
    if (n) {
      memcpy(c->input + c->used, bytes, n);
      c->used += n;
    }
    return c->used < STAGING_SIZE || compress_chunk(c, ZSTD_e_continue);
  }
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
static bool write_delimited_header(compressor *c, uint32_t tag, size_t len) {
  uint8_t hdr[MAX_VARINT64_BYTES + MAX_VARINT64_BYTES];
  uint8_t *end = put_tag(hdr, tag, 2);
  end = put_varint64(end, len);
  size_t n = (size_t)(end - hdr);
  assert(n <= sizeof(hdr));
  return stream_write(c, hdr, n);
}
static bool write_delimited(
    compressor *c, uint32_t tag, const uint8_t *bytes, size_t n
) {
  return write_delimited_header(c, tag, n) && stream_write(c, bytes, n);
}
static bool write_varint_field(compressor *c, uint32_t tag, uint64_t v) {
  uint8_t buf[MAX_VARINT64_BYTES + MAX_VARINT64_BYTES];
  uint8_t *end = put_field(buf, tag, v);
  size_t n = (size_t)(end - buf);
  assert(n <= sizeof(buf));
  return stream_write(c, buf, n);
}
static bool write_type(
    compressor *c, uint32_t tag, ddc_profile *p, const value_type *t
) {
  uint8_t buf[MAX_TYPE_BODY_BYTES];
  size_t len = encode_type_body(buf, p, t);
  assert(len <= sizeof(buf));
  return write_delimited(c, tag, buf, len);
}
static bool write_mapping(compressor *c, const entry *e) {
  uint8_t buf[MAX_MAPPING_BODY_BYTES];
  size_t len = encode_mapping_body(buf, e);
  assert(len <= sizeof(buf));
  return write_delimited(c, 3, buf, len);
}
static bool write_function(compressor *c, const entry *e) {
  uint8_t buf[MAX_FUNCTION_BODY_BYTES];
  size_t len = encode_function_body(buf, e);
  assert(len <= sizeof(buf));
  return write_delimited(c, 5, buf, len);
}
static bool write_location(compressor *c, const entry *e) {
  uint8_t buf[MAX_LOCATION_BODY_BYTES];
  size_t len = encode_location_body(buf, e);
  assert(len <= sizeof(buf));
  return write_delimited(c, 4, buf, len);
}
static inline size_t label_wire_size(const stored_label *l, uint32_t empty) {
  size_t body = DDC_PB_TAG_BYTES(1) + varint64_size(l->key);
  if (l->is_numeric) {
    uint32_t unit = l->num_unit || l->num ? l->num_unit : empty;
    body += DDC_PB_TAG_BYTES(3) + varint64_size((uint64_t)l->num);
    body += DDC_PB_TAG_BYTES(4) + varint64_size(unit);
  } else {
    body += DDC_PB_TAG_BYTES(2) + varint64_size(l->str ? l->str : empty);
  }
  assert(body <= MAX_LABEL_BODY_BYTES);
  return DDC_PB_TAG_BYTES(3) + 1 + body;
}
static bool stream_sample(
    compressor *c,
    ddc_profile *p,
    const observation *o,
    uint32_t ts_wire,
    uint32_t empty
) {
  const entry *stack = &p->entries[o->stack_idx];
  const entry *labels = &p->entries[o->labels_idx];
  const int64_t *values = (const int64_t *)(o + 1);
  const stored_label *ls = labels->k.data;
  size_t label_count = labels->k.size / sizeof(stored_label);
  size_t total = 0;
  if (stack->k.size) {
    total += DDC_PB_TAG_BYTES(1) + varint64_size(stack->k.size) + stack->k.size;
  }
  for (size_t i = 0; i < p->type_count; i++) {
    size_t add = DDC_PB_TAG_BYTES(2) + varint64_size((uint64_t)values[i]);
    if (add > SIZE_MAX - total) {
      return false;
    }
    total += add;
  }
  for (size_t i = 0; i < label_count; i++) {
    size_t add = label_wire_size(&ls[i], empty);
    if (add > SIZE_MAX - total) {
      return false;
    }
    total += add;
  }
  stored_label ts = {ts_wire, 0, 0, 1, o->timestamp};
  if (o->has_timestamp) {
    size_t add = label_wire_size(&ts, empty);
    if (add > SIZE_MAX - total) {
      return false;
    }
    total += add;
  }
  if (!write_delimited_header(c, 2, total)) {
    return false;
  }
  if (stack->k.size && !write_delimited(c, 1, stack->k.data, stack->k.size)) {
    return false;
  }
  for (size_t i = 0; i < p->type_count; i++) {
    if (!write_varint_field(c, 2, (uint64_t)values[i])) {
      return false;
    }
  }
  uint8_t lbuf[MAX_LABEL_WIRE_BYTES];
  for (size_t i = 0; i < label_count; i++) {
    uint8_t *end = encode_label_wire(lbuf, &ls[i], empty);
    if (!stream_write(c, lbuf, (size_t)(end - lbuf))) {
      return false;
    }
  }
  if (o->has_timestamp) {
    uint8_t *end = encode_label_wire(lbuf, &ts, empty);
    if (!stream_write(c, lbuf, (size_t)(end - lbuf))) {
      return false;
    }
  }
  return true;
}
static bool sample_fits_fast_buf(
    size_t stack_bytes, size_t type_count, size_t label_count, bool has_timestamp
) {
  if (stack_bytes > SAMPLE_BUF_SIZE) {
    return false;
  }
  size_t stack_wire =
      stack_bytes ? DDC_PB_TAG_BYTES(1) + varint64_size(stack_bytes) + stack_bytes : 0;
  if (stack_wire > SAMPLE_BUF_SIZE) {
    return false;
  }
  size_t rem = SAMPLE_BUF_SIZE - stack_wire;
  if (type_count > rem / MAX_VALUE_WIRE_BYTES) {
    return false;
  }
  rem -= type_count * MAX_VALUE_WIRE_BYTES;
  size_t total_labels = label_count + (has_timestamp ? 1u : 0u);
  return total_labels >= label_count && total_labels <= rem / MAX_LABEL_WIRE_BYTES;
}
static bool write_sample(
    compressor *c,
    ddc_profile *p,
    const observation *o,
    uint32_t ts_wire,
    uint32_t empty
) {
  const entry *stack = &p->entries[o->stack_idx];
  const entry *labels = &p->entries[o->labels_idx];
  size_t label_count = labels->k.size / sizeof(stored_label);
  if (sample_fits_fast_buf(
          stack->k.size, p->type_count, label_count, o->has_timestamp != 0
      )) {
    uint8_t buf[SAMPLE_HDR_MAX_BYTES + SAMPLE_BUF_SIZE];
    uint8_t *body = buf + SAMPLE_HDR_MAX_BYTES;
    uint8_t *end = encode_stack_wire(body, stack);
    const int64_t *values = (const int64_t *)(o + 1);
    for (size_t i = 0; i < p->type_count; i++) {
      end = put_field(end, 2, (uint64_t)values[i]);
    }
    const stored_label *ls = labels->k.data;
    for (size_t i = 0; i < label_count; i++) {
      end = encode_label_wire(end, &ls[i], empty);
    }
    if (o->has_timestamp) {
      stored_label ts = {ts_wire, 0, 0, 1, o->timestamp};
      end = encode_label_wire(end, &ts, empty);
    }
    size_t body_len = (size_t)(end - body);
    assert(body_len <= SAMPLE_BUF_SIZE);
    size_t hdr_len = DDC_PB_TAG_BYTES(2) + varint64_size(body_len);
    assert(hdr_len <= SAMPLE_HDR_MAX_BYTES);
    uint8_t *hdr = body - hdr_len;
    uint8_t *hdr_end = put_tag(hdr, 2, 2);
    hdr_end = put_varint64(hdr_end, body_len);
    (void)hdr_end;
    assert(hdr_end == body);
    return stream_write(c, hdr, hdr_len + body_len);
  }
  return stream_sample(c, p, o, ts_wire, empty);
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
  bool ok = true;
  for (size_t i = 0; i < p->type_count && ok; i++) {
    ok = write_type(&c, 1, p, &p->types[i]);
  }
  for (size_t i = 0; i < p->entry_count && ok; i++) {
    const entry *e = &p->entries[i];
    switch (e->k.kind) {
      case MAPPING:
        ok = write_mapping(&c, e);
        break;
      case FUNCTION:
        ok = write_function(&c, e);
        break;
      case LOCATION:
        ok = write_location(&c, e);
        break;
      default:
        break;
    }
  }
  /* The string table starts with the mandatory empty string at index zero. */
  ok = ok && write_delimited(&c, 6, (const uint8_t *)"", 0);
  for (size_t i = 0; i < p->entry_count && ok; i++) {
    const entry *e = &p->entries[i];
    if (e->k.kind == STRING) {
      ok = write_delimited(&c, 6, e->k.data, e->k.size);
    }
  }
  if (p->needs_empty_label) {
    ok = ok && write_delimited(&c, 6, (const uint8_t *)"", 0);
  }
  ok = ok && write_varint_field(&c, 9, (uint64_t)start) &&
       write_varint_field(&c, 10, (uint64_t)(end - start));
  uint32_t ts_wire = p->has_timestamps ? wire(p, p->timestamp_key) : 0;
  uint32_t empty = p->string_count + 1;
  for (size_t i = 0; i < p->count && ok; i++) {
    ok = write_sample(
        &c, p, (const observation *)(p->observations + (i * p->stride)), ts_wire, empty
    );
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
