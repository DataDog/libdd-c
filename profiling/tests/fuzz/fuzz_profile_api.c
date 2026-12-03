/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ddc/profiling.h"

#if DDC_FUZZ_HAS_ZSTD
#include "zstd.h"
#endif

#define FUZZ_ASSERT(cond)                                                              \
  do {                                                                                 \
    if (!(cond)) {                                                                     \
      fprintf(stderr, "FUZZ_ASSERT failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      abort();                                                                         \
    }                                                                                  \
  } while (0)

enum {
  MAX_OPS = 256,
  MAX_TYPES = 70,
  POOL_CAP = 32,
  STALE_CAP = 32,
  MAX_ALLOC_BYTES = 16 * 1024 * 1024,
  MAX_SINK_BYTES = 4 * 1024 * 1024,
  MAX_DECODED_BYTES = 16 * 1024 * 1024,
  LONG_STR_BASE = 16400
};

typedef struct {
  const uint8_t *data;
  size_t size;
  size_t pos;
} fuzz_reader;

static size_t reader_remaining(const fuzz_reader *r) { return r->size - r->pos; }

static uint8_t read_u8(fuzz_reader *r) {
  if (r->pos >= r->size) {
    return 0;
  }
  return r->data[r->pos++];
}

static uint16_t read_u16(fuzz_reader *r) {
  uint16_t lo = read_u8(r);
  uint16_t hi = read_u8(r);
  return (uint16_t)(lo | (hi << 8));
}

static uint64_t read_u64(fuzz_reader *r) {
  uint64_t v = 0;
  for (unsigned i = 0; i < 8; i++) {
    v |= (uint64_t)read_u8(r) << (i * 8);
  }
  return v;
}

static int64_t read_interesting_i64(fuzz_reader *r) {
  uint8_t sel = read_u8(r);
  switch (sel & 7u) {
    case 0:
      return 0;
    case 1:
      return 1;
    case 2:
      return -1;
    case 3:
      return INT64_MAX;
    case 4:
      return INT64_MIN;
    case 5:
      return (int64_t)(int8_t)read_u8(r);
    case 6:
      return (int64_t)(int16_t)read_u16(r);
    default:
      return (int64_t)read_u64(r);
  }
}

static size_t read_bytes(fuzz_reader *r, uint8_t *dst, size_t max_len) {
  size_t rem = reader_remaining(r);
  size_t n = rem < max_len ? rem : max_len;
  if (n) {
    memcpy(dst, r->data + r->pos, n);
    r->pos += n;
  }
  return n;
}

typedef struct {
  size_t live_allocs;
  size_t live_bytes;
  size_t fail_countdown;
  bool fail_armed;
} fuzz_alloc_ctx;

static void *fuzz_alloc(void *ctx, size_t size) {
  fuzz_alloc_ctx *a = (fuzz_alloc_ctx *)ctx;
  if (a->fail_armed) {
    if (a->fail_countdown == 0) {
      return NULL;
    }
    --a->fail_countdown;
  }
  if (size > MAX_ALLOC_BYTES || a->live_bytes > MAX_ALLOC_BYTES - size) {
    return NULL;
  }
  void *p = malloc(size ? size : 1);
  if (!p) {
    return NULL;
  }
  ++a->live_allocs;
  a->live_bytes += size;
  return p;
}

static void fuzz_free(void *ctx, void *ptr, size_t size) {
  fuzz_alloc_ctx *a = (fuzz_alloc_ctx *)ctx;
  FUZZ_ASSERT(ptr != NULL);
  FUZZ_ASSERT(a->live_allocs > 0);
  FUZZ_ASSERT(a->live_bytes >= size);
  --a->live_allocs;
  a->live_bytes -= size;
  free(ptr);
}

typedef struct {
  uint8_t *buf;
  size_t len;
  size_t cap;
  size_t calls;
  size_t fail_on_call;
  bool capped;
} fuzz_sink_ctx;

static ddc_profile_status fuzz_sink(void *ctx, const uint8_t *bytes, size_t size) {
  fuzz_sink_ctx *s = (fuzz_sink_ctx *)ctx;
  ++s->calls;
  if (s->fail_on_call && s->calls >= s->fail_on_call) {
    return DDC_PROFILE_OUTPUT;
  }
  if (size > MAX_SINK_BYTES || s->len > MAX_SINK_BYTES - size) {
    s->capped = true;
    return DDC_PROFILE_OUTPUT;
  }
  if (s->len + size > s->cap) {
    size_t new_cap = s->cap ? s->cap * 2 : 4096;
    while (new_cap < s->len + size) {
      new_cap *= 2;
    }
    uint8_t *nb = (uint8_t *)realloc(s->buf, new_cap);
    if (!nb) {
      s->capped = true;
      return DDC_PROFILE_OUTPUT;
    }
    s->buf = nb;
    s->cap = new_cap;
  }
  if (size) {
    memcpy(s->buf + s->len, bytes, size);
    s->len += size;
  }
  return DDC_PROFILE_OK;
}

/* --- Wire-decoding oracle (Zstd + pprof protobuf wire framing) --- */

#if DDC_FUZZ_HAS_ZSTD

typedef struct {
  const uint8_t *p;
  const uint8_t *end;
} pb_slice;

static bool pb_utf8_valid(const uint8_t *p, size_t len) {
  size_t i = 0;
  while (i < len) {
    uint8_t c = p[i++];
    if (c < 0x80u) {
      continue;
    }
    unsigned extra;
    uint32_t code;
    uint32_t min_code;
    if (c >= 0xc2u && c <= 0xdfu) {
      extra = 1;
      code = c & 0x1fu;
      min_code = 0x80u;
    } else if (c >= 0xe0u && c <= 0xefu) {
      extra = 2;
      code = c & 0x0fu;
      min_code = 0x800u;
    } else if (c >= 0xf0u && c <= 0xf4u) {
      extra = 3;
      code = c & 0x07u;
      min_code = 0x10000u;
    } else {
      return false;
    }
    if (extra > len - i) {
      return false;
    }
    while (extra--) {
      uint8_t b = p[i++];
      if ((b & 0xc0u) != 0x80u) {
        return false;
      }
      code = (code << 6) | (b & 0x3fu);
    }
    if (code < min_code || code > 0x10ffffu || (code >= 0xd800u && code <= 0xdfffu)) {
      return false;
    }
  }
  return true;
}

static bool pb_read_varint(pb_slice *s, uint64_t *out) {
  uint64_t v = 0;
  unsigned shift = 0;
  for (unsigned i = 0; i < 10; i++) {
    if (s->p >= s->end) {
      return false;
    }
    uint8_t b = *s->p++;
    if (i == 9 && b > 1) {
      return false;
    }
    v |= (uint64_t)(b & 0x7fu) << shift;
    if (!(b & 0x80u)) {
      *out = v;
      return true;
    }
    shift += 7;
  }
  return false;
}

static bool pb_next_field(
    pb_slice *s, uint32_t *tag, uint32_t *wire_type, uint64_t *num, pb_slice *bytes
) {
  if (s->p == s->end) {
    return false;
  }
  uint64_t key = 0;
  FUZZ_ASSERT(pb_read_varint(s, &key));
  FUZZ_ASSERT((key >> 3) > 0 && (key >> 3) <= UINT32_MAX);
  *tag = (uint32_t)(key >> 3);
  *wire_type = (uint32_t)(key & 7u);
  *num = 0;
  *bytes = (pb_slice){NULL, NULL};
  switch (*wire_type) {
    case 0:
      FUZZ_ASSERT(pb_read_varint(s, num));
      break;
    case 2: {
      uint64_t len = 0;
      FUZZ_ASSERT(pb_read_varint(s, &len));
      FUZZ_ASSERT(len <= (uint64_t)(s->end - s->p));
      bytes->p = s->p;
      bytes->end = s->p + (size_t)len;
      s->p += (size_t)len;
      break;
    }
    default:
      /* pprof messages emitted by libdd-c only use varint and length-delimited. */
      FUZZ_ASSERT(0 && "unexpected protobuf wire type");
  }
  return true;
}

static void pb_validate_varint_only_msg(pb_slice s) {
  uint32_t tag = 0;
  uint32_t wt = 0;
  uint64_t num = 0;
  pb_slice bytes = {NULL, NULL};
  while (pb_next_field(&s, &tag, &wt, &num, &bytes)) {
    FUZZ_ASSERT(wt == 0);
  }
  FUZZ_ASSERT(s.p == s.end);
}

static void pb_validate_packed_varints(pb_slice s) {
  while (s.p < s.end) {
    uint64_t v = 0;
    FUZZ_ASSERT(pb_read_varint(&s, &v));
  }
  FUZZ_ASSERT(s.p == s.end);
}

static void pb_validate_location(pb_slice s) {
  uint32_t tag = 0;
  uint32_t wt = 0;
  uint64_t num = 0;
  pb_slice bytes = {NULL, NULL};
  while (pb_next_field(&s, &tag, &wt, &num, &bytes)) {
    if (tag == 4) {
      FUZZ_ASSERT(wt == 2);
      pb_validate_varint_only_msg(bytes);
    } else {
      FUZZ_ASSERT(wt == 0);
    }
  }
  FUZZ_ASSERT(s.p == s.end);
}

static void pb_validate_sample(pb_slice s) {
  uint32_t tag = 0;
  uint32_t wt = 0;
  uint64_t num = 0;
  pb_slice bytes = {NULL, NULL};
  while (pb_next_field(&s, &tag, &wt, &num, &bytes)) {
    if (tag == 1 && wt == 2) {
      pb_validate_packed_varints(bytes);
    } else if (tag == 3) {
      FUZZ_ASSERT(wt == 2);
      pb_validate_varint_only_msg(bytes);
    } else {
      FUZZ_ASSERT(wt == 0);
    }
  }
  FUZZ_ASSERT(s.p == s.end);
}

static void pb_validate_profile(const uint8_t *data, size_t size) {
  pb_slice s = {data, data + size};
  uint32_t tag = 0;
  uint32_t wt = 0;
  uint64_t num = 0;
  pb_slice bytes = {NULL, NULL};
  size_t string_count = 0;
  bool has_time = false;
  bool has_duration = false;
  while (pb_next_field(&s, &tag, &wt, &num, &bytes)) {
    switch (tag) {
      case 1: /* sample_type */
      case 3: /* mapping */
      case 5: /* function */
        FUZZ_ASSERT(wt == 2);
        pb_validate_varint_only_msg(bytes);
        break;
      case 2: /* sample */
        FUZZ_ASSERT(wt == 2);
        pb_validate_sample(bytes);
        break;
      case 4: /* location */
        FUZZ_ASSERT(wt == 2);
        pb_validate_location(bytes);
        break;
      case 6: /* string_table */
        FUZZ_ASSERT(wt == 2);
        if (string_count == 0) {
          FUZZ_ASSERT(bytes.p == bytes.end);
        }
        FUZZ_ASSERT(pb_utf8_valid(bytes.p, (size_t)(bytes.end - bytes.p)));
        ++string_count;
        break;
      case 9: /* time_nanos */
        FUZZ_ASSERT(wt == 0);
        has_time = true;
        break;
      case 10: /* duration_nanos */
        FUZZ_ASSERT(wt == 0);
        has_duration = true;
        break;
      default:
        FUZZ_ASSERT(0 && "unexpected Profile field tag");
    }
  }
  FUZZ_ASSERT(s.p == s.end);
  FUZZ_ASSERT(string_count >= 1);
  FUZZ_ASSERT(has_time && has_duration);
}

static void validate_zstd_and_protobuf(const uint8_t *comp, size_t comp_len) {
  static ZSTD_DCtx *dctx = NULL;
  if (!dctx) {
    dctx = ZSTD_createDCtx();
    FUZZ_ASSERT(dctx != NULL);
  }
  FUZZ_ASSERT(!ZSTD_isError(ZSTD_DCtx_reset(dctx, ZSTD_reset_session_only)));

  size_t out_cap = 8192;
  uint8_t *out = (uint8_t *)malloc(out_cap);
  FUZZ_ASSERT(out != NULL);
  size_t out_len = 0;

  ZSTD_inBuffer in = {comp, comp_len, 0};
  size_t ret = 1;
  while (ret != 0) {
    if (out_len == out_cap) {
      FUZZ_ASSERT(out_cap < MAX_DECODED_BYTES);
      out_cap *= 2;
      if (out_cap > MAX_DECODED_BYTES) {
        out_cap = MAX_DECODED_BYTES;
      }
      uint8_t *nb = (uint8_t *)realloc(out, out_cap);
      FUZZ_ASSERT(nb != NULL);
      out = nb;
    }
    ZSTD_outBuffer ob = {out + out_len, out_cap - out_len, 0};
    ret = ZSTD_decompressStream(dctx, &ob, &in);
    FUZZ_ASSERT(!ZSTD_isError(ret));
    out_len += ob.pos;
    if (ret != 0 && in.pos == in.size && ob.pos == 0) {
      FUZZ_ASSERT(0 && "truncated zstd frame");
    }
  }
  /* Must consume the entire compressed output with no trailing garbage. */
  FUZZ_ASSERT(in.pos == in.size);

  pb_validate_profile(out, out_len);
  free(out);
}

#endif /* DDC_FUZZ_HAS_ZSTD */

static void validate_serialized_frame(const uint8_t *comp, size_t comp_len) {
  FUZZ_ASSERT(comp_len >= 4);
  FUZZ_ASSERT(
      comp[0] == 0x28u && comp[1] == 0xb5u && comp[2] == 0x2fu && comp[3] == 0xfdu
  );
#if DDC_FUZZ_HAS_ZSTD
  validate_zstd_and_protobuf(comp, comp_len);
#endif
}

/* --- Stateful API harness --- */

typedef struct {
  ddc_profile_id ids[POOL_CAP];
  size_t count;
  size_t next_slot;
} id_pool;

static void pool_clear(id_pool *pool) {
  pool->count = 0;
  pool->next_slot = 0;
}

static void pool_push(id_pool *pool, ddc_profile_id id) {
  if (!id) {
    return;
  }
  pool->ids[pool->next_slot] = id;
  pool->next_slot = (pool->next_slot + 1) % POOL_CAP;
  if (pool->count < POOL_CAP) {
    ++pool->count;
  }
}

typedef struct {
  id_pool strings;
  id_pool mappings;
  id_pool functions;
  id_pool locations;
  id_pool stacks;
  id_pool labels;
  id_pool stale;
} fuzz_pools;

static ddc_profile_id pick_from_pool(fuzz_reader *r, const id_pool *pool) {
  if (!pool->count) {
    return 0;
  }
  return pool->ids[read_u8(r) % pool->count];
}

static ddc_profile_id pick_id(
    fuzz_reader *r, const id_pool *primary, const fuzz_pools *all, bool allow_zero
) {
  uint8_t mode = read_u8(r);
  if (primary->count && (mode & 3u) < 3u) {
    return primary->ids[(mode >> 2) % primary->count];
  }
  switch ((mode >> 2) & 7u) {
    case 0:
      return allow_zero ? 0 : pick_from_pool(r, primary);
    case 1:
      return pick_from_pool(r, &all->stale);
    case 2:
      return pick_from_pool(r, &all->strings);
    case 3:
      return pick_from_pool(r, &all->mappings);
    case 4:
      return pick_from_pool(r, &all->functions);
    case 5:
      return pick_from_pool(r, &all->locations);
    case 6:
      return pick_from_pool(r, &all->stacks);
    default:
      return read_u64(r);
  }
}

static ddc_profile_string_view build_string(fuzz_reader *r, char *buf, size_t buf_cap) {
  uint8_t mode = read_u8(r);
  switch (mode & 7u) {
    case 0: {
      /* Empty string view {NULL, 0}. */
      return (ddc_profile_string_view){NULL, 0};
    }
    case 1: {
      /* Valid ASCII with optional embedded NULs. */
      size_t len = (read_u8(r) % 48u) + 1u;
      if (len > buf_cap) {
        len = buf_cap;
      }
      for (size_t i = 0; i < len; i++) {
        uint8_t b = read_u8(r);
        buf[i] = (b == 0) ? '\0' : (char)(0x20u + (b % 95u));
      }
      if (mode & 8u) {
        buf[len / 2] = '\0';
      }
      return (ddc_profile_string_view){buf, len};
    }
    case 2: {
      /* Valid multi-byte UTF-8 (2-, 3-, 4-byte) + embedded NUL. */
      static const char utf8_samples[][16] = {
          "\xc3\xa9\x00\xe2\x82\xac\xf0\x9f\x98\x80",
          "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82",
          "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e\x00!",
          "a\x00"
          "b\xc2\x80\xdf\xbf\xe0\xa0\x80"
      };
      static const size_t utf8_lens[] = {10, 12, 11, 10};
      unsigned idx = (mode >> 3) & 3u;
      memcpy(buf, utf8_samples[idx], utf8_lens[idx]);
      return (ddc_profile_string_view){buf, utf8_lens[idx]};
    }
    case 3: {
      /* Invalid UTF-8 sequences. */
      static const unsigned char bad_utf8[][4] = {
          {0x80, 0x00, 0x00, 0x00}, /* stray continuation */
          {0xc0, 0xaf, 0x00, 0x00}, /* overlong 2-byte */
          {0xed, 0xa0, 0x80, 0x00}, /* UTF-16 surrogate U+D800 */
          {0xf4, 0x90, 0x80, 0x80}, /* > U+10FFFF */
          {0xe2, 0x82, 0x00, 0x00}, /* truncated 3-byte */
          {0xf0, 0x82, 0x82, 0xac}, /* overlong 4-byte */
      };
      static const size_t bad_lens[] = {1, 2, 3, 4, 2, 4};
      unsigned idx = (mode >> 3) % 6u;
      memcpy(buf, bad_utf8[idx], bad_lens[idx]);
      return (ddc_profile_string_view){buf, bad_lens[idx]};
    }
    case 4: {
      /* Raw fuzz bytes (may be valid or invalid UTF-8). */
      size_t len = (read_u8(r) % 32u) + 1u;
      if (len > buf_cap) {
        len = buf_cap;
      }
      size_t got = read_bytes(r, (uint8_t *)buf, len);
      return (ddc_profile_string_view){buf, got};
    }
    case 5: {
      /* Invalid view: NULL pointer with non-zero length. */
      return (ddc_profile_string_view){NULL, (size_t)(read_u8(r) % 16u) + 1u};
    }
    case 6: {
      /* Short canonical names to trigger intern deduplication & collisions. */
      static const char *const common[] = {
          "cpu",
          "nanoseconds",
          "alloc_objects",
          "count",
          "main",
          "libfoo.so",
          "thread_id",
          "end_timestamp_ns"
      };
      const char *s = common[(mode >> 3) & 7u];
      size_t len = strlen(s);
      memcpy(buf, s, len);
      return (ddc_profile_string_view){buf, len};
    }
    default: {
      /* Small pool of 1-2 byte ASCII strings. */
      buf[0] = (char)('a' + (read_u8(r) % 26u));
      buf[1] = (char)('0' + (read_u8(r) % 10u));
      return (ddc_profile_string_view){buf, 2};
    }
  }
}

static void save_stale_ids(fuzz_pools *pools) {
  if (pools->strings.count) {
    pool_push(&pools->stale, pools->strings.ids[0]);
  }
  if (pools->mappings.count) {
    pool_push(&pools->stale, pools->mappings.ids[0]);
  }
  if (pools->functions.count) {
    pool_push(&pools->stale, pools->functions.ids[0]);
  }
  if (pools->locations.count) {
    pool_push(&pools->stale, pools->locations.ids[0]);
  }
  if (pools->stacks.count) {
    pool_push(&pools->stale, pools->stacks.ids[0]);
  }
  if (pools->labels.count) {
    pool_push(&pools->stale, pools->labels.ids[0]);
  }
  pool_clear(&pools->strings);
  pool_clear(&pools->mappings);
  pool_clear(&pools->functions);
  pool_clear(&pools->locations);
  pool_clear(&pools->stacks);
  pool_clear(&pools->labels);
}

static void exercise_create_edge_cases(
    fuzz_reader *r, const ddc_profile_allocator *alloc
) {
  uint8_t flags = read_u8(r);
  ddc_profile *p = NULL;
  ddc_profile_value_type valid_type = {{"cpu", 3}, {"ns", 2}};

  if (flags & 1u) {
    FUZZ_ASSERT(ddc_profile_create(&valid_type, 1, alloc, NULL) == DDC_PROFILE_INVALID);
  }
  if (flags & 2u) {
    p = (ddc_profile *)(uintptr_t)0x1;
    FUZZ_ASSERT(ddc_profile_create(&valid_type, 0, alloc, &p) == DDC_PROFILE_INVALID);
    FUZZ_ASSERT(p == NULL);
  }
  if (flags & 4u) {
    p = (ddc_profile *)(uintptr_t)0x1;
    FUZZ_ASSERT(ddc_profile_create(NULL, 1, alloc, &p) == DDC_PROFILE_INVALID);
    FUZZ_ASSERT(p == NULL);
  }
  if (flags & 8u) {
    p = (ddc_profile *)(uintptr_t)0x1;
    FUZZ_ASSERT(
        ddc_profile_create(&valid_type, SIZE_MAX / sizeof(int64_t), alloc, &p) ==
        DDC_PROFILE_INVALID
    );
    FUZZ_ASSERT(p == NULL);
  }
  if (flags & 16u) {
    ddc_profile_allocator bad1 = {NULL, NULL, fuzz_free};
    ddc_profile_allocator bad2 = {NULL, fuzz_alloc, NULL};
    FUZZ_ASSERT(ddc_profile_create(&valid_type, 1, &bad1, &p) == DDC_PROFILE_INVALID);
    FUZZ_ASSERT(p == NULL);
    FUZZ_ASSERT(ddc_profile_create(&valid_type, 1, &bad2, &p) == DDC_PROFILE_INVALID);
    FUZZ_ASSERT(p == NULL);
  }
  if (flags & 32u) {
    ddc_profile_destroy(NULL);
    FUZZ_ASSERT(ddc_profile_reset(NULL) == DDC_PROFILE_INVALID);
    FUZZ_ASSERT(ddc_profile_clear_strings(NULL) == DDC_PROFILE_INVALID);
  }
}

enum {
  OP_INTERN_STRING = 0,
  OP_INTERN_LONG_STRING,
  OP_INTERN_MAPPING,
  OP_INTERN_FUNCTION,
  OP_INTERN_LOCATION,
  OP_INTERN_STACK,
  OP_INTERN_LABELS,
  OP_RECORD,
  OP_SERIALIZE,
  OP_RESET,
  OP_CLEAR_STRINGS,
  OP_SET_OOM,
  OP_COUNT
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size < 4) {
    return 0;
  }
  fuzz_reader r = {data, size, 0};
  fuzz_alloc_ctx alloc_ctx = {0};
  ddc_profile_allocator custom_alloc = {&alloc_ctx, fuzz_alloc, fuzz_free};

  uint8_t init_flags = read_u8(&r);
  bool use_custom_alloc = (init_flags & 1u) != 0;
  const ddc_profile_allocator *alloc_ptr = use_custom_alloc ? &custom_alloc : NULL;

  if (init_flags & 2u) {
    exercise_create_edge_cases(&r, alloc_ptr);
    FUZZ_ASSERT(alloc_ctx.live_allocs == 0 && alloc_ctx.live_bytes == 0);
  }

  /* Build sample types for ddc_profile_create. */
  size_t type_count;
  uint8_t tc_sel = read_u8(&r);
  if ((tc_sel & 0x0fu) == 0x0fu) {
    /* Cross SAMPLE_FAST_LIMIT (64) to exercise streaming sample serialization. */
    type_count = 65u + (tc_sel >> 4) % 6u;
  } else {
    type_count = (tc_sel % 6u) + 1u;
  }
  if (type_count > MAX_TYPES) {
    type_count = MAX_TYPES;
  }

  ddc_profile_value_type types[MAX_TYPES];
  char type_bufs[MAX_TYPES * 2][64];
  for (size_t i = 0; i < type_count; i++) {
    if (i < 4) {
      types[i].type = build_string(&r, type_bufs[i * 2], sizeof(type_bufs[0]));
      types[i].unit = build_string(&r, type_bufs[i * 2 + 1], sizeof(type_bufs[0]));
    } else {
      types[i].type = (ddc_profile_string_view){"v", 1};
      types[i].unit = (ddc_profile_string_view){"u", 1};
    }
  }

  if (use_custom_alloc && (init_flags & 4u)) {
    alloc_ctx.fail_armed = true;
    alloc_ctx.fail_countdown = read_u8(&r) % 24u;
  }

  ddc_profile *p = NULL;
  ddc_profile_status st = ddc_profile_create(types, type_count, alloc_ptr, &p);
  if (st != DDC_PROFILE_OK) {
    FUZZ_ASSERT(p == NULL);
    FUZZ_ASSERT(alloc_ctx.live_allocs == 0 && alloc_ctx.live_bytes == 0);
    /* Retry with a valid fallback config so stateful fuzzing still runs. */
    alloc_ctx.fail_armed = false;
    type_count = (type_count % 4u) + 1u;
    for (size_t i = 0; i < type_count; i++) {
      types[i].type = (ddc_profile_string_view){"cpu\0t", 5};
      types[i].unit = (ddc_profile_string_view){"ns", 2};
    }
    st = ddc_profile_create(types, type_count, alloc_ptr, &p);
    if (st != DDC_PROFILE_OK) {
      FUZZ_ASSERT(p == NULL);
      FUZZ_ASSERT(alloc_ctx.live_allocs == 0 && alloc_ctx.live_bytes == 0);
      return 0;
    }
  }
  FUZZ_ASSERT(p != NULL);
  alloc_ctx.fail_armed = false;

  fuzz_pools pools;
  memset(&pools, 0, sizeof(pools));

  fuzz_sink_ctx sink = {0};
  int64_t values[MAX_TYPES + 2];
  ddc_profile_id stack_ids[DDC_PROFILE_MAX_STACK_DEPTH + 2];
  ddc_profile_label label_buf[70];
  char str_buf[64];

  for (unsigned op_idx = 0; op_idx < MAX_OPS && reader_remaining(&r) > 0; op_idx++) {
    uint8_t op = read_u8(&r) % OP_COUNT;
    switch (op) {
      case OP_INTERN_STRING: {
        ddc_profile_string_view sv = build_string(&r, str_buf, sizeof(str_buf));
        ddc_profile_id id = 0xdeadbeefULL;
        st = ddc_profile_intern_string(p, sv, &id);
        if (st == DDC_PROFILE_OK) {
          if (sv.len == 0) {
            FUZZ_ASSERT(id == 0);
          } else {
            FUZZ_ASSERT(id != 0);
            pool_push(&pools.strings, id);
          }
        }
        break;
      }
      case OP_INTERN_LONG_STRING: {
        /* Exceed ARENA_FLOOR (16384) to hit oversized block alloc & rollback. */
        size_t len = LONG_STR_BASE + (read_u8(&r) * 16u);
        char *big = (char *)malloc(len);
        if (big) {
          uint8_t fill = (uint8_t)('A' + (read_u8(&r) % 26u));
          memset(big, fill, len);
          big[len / 2] = '\0';
          ddc_profile_id id = 0;
          st = ddc_profile_intern_string(p, (ddc_profile_string_view){big, len}, &id);
          if (st == DDC_PROFILE_OK) {
            FUZZ_ASSERT(id != 0);
            pool_push(&pools.strings, id);
          }
          free(big);
        }
        break;
      }
      case OP_INTERN_MAPPING: {
        ddc_profile_mapping m;
        m.memory_start = read_u64(&r);
        uint8_t mflags = read_u8(&r);
        if (mflags & 1u) {
          m.memory_limit = m.memory_start + (read_u16(&r));
          if (m.memory_limit < m.memory_start) {
            m.memory_limit = UINT64_MAX;
          }
        } else {
          m.memory_limit = read_u64(&r);
        }
        m.file_offset = read_u64(&r);
        m.filename = pick_id(&r, &pools.strings, &pools, true);
        m.build_id = pick_id(&r, &pools.strings, &pools, true);
        ddc_profile_id id = 0;
        st = ddc_profile_intern_mapping(p, &m, &id);
        if (m.memory_limit < m.memory_start) {
          FUZZ_ASSERT(st == DDC_PROFILE_INVALID);
        } else if (st == DDC_PROFILE_OK) {
          FUZZ_ASSERT(id != 0);
          pool_push(&pools.mappings, id);
        }
        break;
      }
      case OP_INTERN_FUNCTION: {
        ddc_profile_function f;
        f.name = pick_id(&r, &pools.strings, &pools, true);
        f.system_name = pick_id(&r, &pools.strings, &pools, true);
        f.filename = pick_id(&r, &pools.strings, &pools, true);
        f.start_line = read_interesting_i64(&r);
        ddc_profile_id id = 0;
        st = ddc_profile_intern_function(p, &f, &id);
        if (st == DDC_PROFILE_OK) {
          FUZZ_ASSERT(id != 0);
          pool_push(&pools.functions, id);
        }
        break;
      }
      case OP_INTERN_LOCATION: {
        ddc_profile_location l;
        l.mapping = pick_id(&r, &pools.mappings, &pools, true);
        l.function = pick_id(&r, &pools.functions, &pools, true);
        l.address = read_u64(&r);
        l.line = read_interesting_i64(&r);
        ddc_profile_id id = 0;
        st = ddc_profile_intern_location(p, &l, &id);
        if (st == DDC_PROFILE_OK) {
          FUZZ_ASSERT(id != 0);
          pool_push(&pools.locations, id);
        }
        break;
      }
      case OP_INTERN_STACK: {
        uint8_t mode = read_u8(&r);
        size_t depth;
        if (mode == 0) {
          depth = 0;
        } else if (mode == 1) {
          depth = DDC_PROFILE_MAX_STACK_DEPTH;
        } else if (mode == 2) {
          depth = DDC_PROFILE_MAX_STACK_DEPTH + 1;
        } else {
          depth = (mode % 16u) + 1u;
        }
        for (size_t i = 0; i < depth; i++) {
          if (i < 8) {
            stack_ids[i] = pick_id(&r, &pools.locations, &pools, false);
          } else {
            stack_ids[i] = pools.locations.count
                               ? pools.locations.ids[i % pools.locations.count]
                               : 0;
          }
        }
        ddc_profile_id sentinel = 0x123456789abcdef0ULL;
        ddc_profile_id id = sentinel;
        const ddc_profile_id *arg =
            (mode == 3 && depth > 0) ? NULL : (depth ? stack_ids : NULL);
        st = ddc_profile_intern_stack(p, arg, depth, &id);
        if (depth > DDC_PROFILE_MAX_STACK_DEPTH && arg != NULL) {
          FUZZ_ASSERT(st == DDC_PROFILE_LIMIT);
          FUZZ_ASSERT(id == sentinel);
        } else if (st == DDC_PROFILE_OK) {
          FUZZ_ASSERT(id != 0);
          pool_push(&pools.stacks, id);
        }
        break;
      }
      case OP_INTERN_LABELS: {
        uint8_t mode = read_u8(&r);
        size_t count;
        if (mode == 0) {
          count = 0;
        } else if (mode == 1) {
          /* Exceeds local[16] stack buffer in ddc_profile_intern_labels. */
          count = 17u + (read_u8(&r) % 8u);
        } else if (mode == 2) {
          /* Exceeds SAMPLE_FAST_LIMIT (64) to exercise streaming sample path. */
          count = 66u;
        } else {
          count = (mode % 6u) + 1u;
        }
        for (size_t i = 0; i < count; i++) {
          ddc_profile_label *lb = &label_buf[i];
          if (i < 6) {
            uint8_t lflags = read_u8(&r);
            lb->key = pick_id(&r, &pools.strings, &pools, (lflags & 64u) != 0);
            lb->is_numeric = (lflags & 128u) ? 2u : (lflags & 1u);
            if (lb->is_numeric == 1u) {
              lb->str = (lflags & 32u) ? pick_id(&r, &pools.strings, &pools, true) : 0;
              lb->num = (lflags & 2u) ? 0 : read_interesting_i64(&r);
              lb->num_unit =
                  (lflags & 4u) ? 0 : pick_id(&r, &pools.strings, &pools, true);
            } else {
              lb->str = (lflags & 2u) ? 0 : pick_id(&r, &pools.strings, &pools, true);
              lb->num = (lflags & 16u) ? read_interesting_i64(&r) : 0;
              lb->num_unit =
                  (lflags & 32u) ? pick_id(&r, &pools.strings, &pools, true) : 0;
            }
          } else {
            /* Repeat a valid key if available for large label sets. */
            lb->key =
                pools.strings.count ? pools.strings.ids[i % pools.strings.count] : 0;
            lb->is_numeric = (uint32_t)(i & 1u);
            lb->str = 0;
            lb->num = lb->is_numeric ? (int64_t)i : 0;
            lb->num_unit = 0;
          }
        }
        ddc_profile_id id = 0;
        const ddc_profile_label *arg =
            (mode == 3 && count > 0) ? NULL : (count ? label_buf : NULL);
        st = ddc_profile_intern_labels(p, arg, count, &id);
        if (st == DDC_PROFILE_OK) {
          FUZZ_ASSERT(id != 0);
          pool_push(&pools.labels, id);
        }
        break;
      }
      case OP_RECORD: {
        uint8_t rflags = read_u8(&r);
        ddc_profile_id stack = pick_id(&r, &pools.stacks, &pools, false);
        ddc_profile_id labels = pick_id(&r, &pools.labels, &pools, false);
        size_t n = type_count;
        if ((rflags & 0x30u) == 0x30u) {
          n = (rflags & 1u) ? 0 : type_count + 1;
        }
        for (size_t i = 0; i < type_count && i < MAX_TYPES; i++) {
          values[i] = i < 4 ? read_interesting_i64(&r) : (int64_t)i;
        }
        int has_ts = (rflags & 0x0cu) == 0x0cu ? 2 : (int)(rflags & 1u);
        int64_t ts = has_ts ? read_interesting_i64(&r) : 0;
        const int64_t *vptr = (rflags & 0x40u) ? NULL : values;
        st = ddc_profile_record(p, stack, labels, vptr, n, has_ts, ts);
        if (!vptr || n != type_count || (has_ts != 0 && has_ts != 1)) {
          FUZZ_ASSERT(st == DDC_PROFILE_INVALID);
        }
        break;
      }
      case OP_SERIALIZE: {
        uint8_t sflags = read_u8(&r);
        int64_t start = read_interesting_i64(&r);
        int64_t end;
        if ((sflags & 3u) == 0) {
          end = start;
        } else if ((sflags & 3u) == 1) {
          end = start <= INT64_MAX - 1000 ? start + 1000 : INT64_MAX;
        } else {
          end = read_interesting_i64(&r);
        }
        sink.len = 0;
        sink.calls = 0;
        sink.capped = false;
        sink.fail_on_call = (sflags & 4u) ? (size_t)((sflags >> 3) & 7u) + 1u : 0;
        ddc_profile_sink fn = (sflags & 64u) ? NULL : fuzz_sink;
        st = ddc_profile_serialize(p, start, end, fn, &sink);
        bool invalid_time = end < start || (start < 0 && end > INT64_MAX + start);
        if (!fn || invalid_time) {
          FUZZ_ASSERT(st == DDC_PROFILE_INVALID);
        } else if (st == DDC_PROFILE_OK) {
          validate_serialized_frame(sink.buf, sink.len);
        } else if (sink.fail_on_call && sink.calls >= sink.fail_on_call) {
          FUZZ_ASSERT(st == DDC_PROFILE_OUTPUT);
        }
        break;
      }
      case OP_RESET: {
        save_stale_ids(&pools);
        FUZZ_ASSERT(ddc_profile_reset(p) == DDC_PROFILE_OK);
        /* Verify pre-reset IDs are rejected immediately after reset. */
        if (pools.stale.count > 0) {
          ddc_profile_id stale = pools.stale.ids[0];
          memset(values, 0, type_count * sizeof(int64_t));
          FUZZ_ASSERT(
              ddc_profile_record(p, stale, stale, values, type_count, 0, 0) ==
              DDC_PROFILE_INVALID
          );
        }
        break;
      }
      case OP_CLEAR_STRINGS: {
        st = ddc_profile_clear_strings(p);
        FUZZ_ASSERT(st == DDC_PROFILE_OK || st == DDC_PROFILE_INVALID);
        break;
      }
      case OP_SET_OOM: {
        if (use_custom_alloc) {
          uint8_t oom = read_u8(&r);
          if (oom & 1u) {
            alloc_ctx.fail_armed = true;
            alloc_ctx.fail_countdown = oom >> 1;
          } else {
            alloc_ctx.fail_armed = false;
          }
        }
        break;
      }
      default:
        break;
    }
  }

  /* Final recovery & wire-oracle check with OOM disarmed. */
  alloc_ctx.fail_armed = false;
  sink.len = 0;
  sink.calls = 0;
  sink.capped = false;
  sink.fail_on_call = 0;
  st = ddc_profile_serialize(p, 1000, 2000, fuzz_sink, &sink);
  if (st == DDC_PROFILE_OK) {
    validate_serialized_frame(sink.buf, sink.len);
  } else {
    /* Only acceptable non-OK here is sink cap or allocator cap. */
    FUZZ_ASSERT(st == DDC_PROFILE_OUTPUT || st == DDC_PROFILE_NOMEM);
  }

  free(sink.buf);
  ddc_profile_destroy(p);
  FUZZ_ASSERT(alloc_ctx.live_allocs == 0 && alloc_ctx.live_bytes == 0);
  return 0;
}
