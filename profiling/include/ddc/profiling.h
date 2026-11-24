/* Copyright 2026 Datadog, Inc. SPDX-License-Identifier: Apache-2.0 */
#ifndef DDC_PROFILING_H
#define DDC_PROFILING_H
#include <stddef.h>
#include <stdint.h>
#define DDC_PROFILE_MAX_STACK_DEPTH 256
#ifdef __cplusplus
extern "C" {
#endif

typedef struct ddc_profile ddc_profile;
typedef uint64_t ddc_profile_id;
typedef enum {
  DDC_PROFILE_OK,
  DDC_PROFILE_INVALID,
  DDC_PROFILE_NOMEM,
  DDC_PROFILE_OUTPUT,
  DDC_PROFILE_COMPRESSION,
  DDC_PROFILE_LIMIT
} ddc_profile_status;
/* Borrowed UTF-8 bytes, not necessarily NUL-terminated; {NULL, 0} is empty. */
typedef struct {
  const char *ptr;
  size_t len;
} ddc_profile_string_view;
typedef struct {
  ddc_profile_string_view type, unit;
} ddc_profile_value_type;
/* Pass NULL for the default allocator; otherwise both callbacks are required.
 * alloc returns malloc-aligned memory; free receives the original size.
 * The descriptor is copied; its callbacks/context must outlive the profile. */
typedef struct {
  void *context;
  void *(*alloc)(void *context, size_t size);
  void (*free)(void *context, void *ptr, size_t size);
} ddc_profile_allocator;
typedef struct {
  uint64_t memory_start, memory_limit, file_offset;
  ddc_profile_id filename, build_id;
} ddc_profile_mapping;
typedef struct {
  ddc_profile_id name, system_name, filename;
  int64_t start_line;
} ddc_profile_function;
typedef struct {
  ddc_profile_id mapping, function;
  uint64_t address;
  int64_t line;
} ddc_profile_location;
/* is_numeric is 0 or 1. Numeric zero and string zero are distinct labels. */
typedef struct {
  ddc_profile_id key, str, num_unit;
  int64_t num;
  uint32_t is_numeric;
} ddc_profile_label;
/* Sink borrows each chunk only for this call. Non-OK aborts serialization.
 * A failed sink may have received a partial frame: discard the entire output. */
typedef ddc_profile_status (*ddc_profile_sink)(
    void *context, const uint8_t *bytes, size_t size
);

/* Externally synchronize each instance. Callbacks must not reenter it.
 * Inputs are borrowed for the call and copied on success. The output instance
 * is NULL on failure. Definitions are length-aware UTF-8, including embedded NUL.
 * Period is nonnegative and survives reset. period_type may be NULL to reuse
 * types[0]; otherwise its type and unit are validated and copied. */
ddc_profile_status ddc_profile_create(
    const ddc_profile_value_type *types,
    size_t n,
    const ddc_profile_value_type *period_type,
    int64_t period,
    const ddc_profile_allocator *a,
    ddc_profile **out
);
void ddc_profile_destroy(ddc_profile *profile);
/* IDs belong to one instance and one reset generation. Zero denotes absent/empty
 * metadata, but is not a valid stack, label-set or label key. Never mix IDs
 * across instances. Strings must be valid UTF-8. */
ddc_profile_status ddc_profile_intern_string(
    ddc_profile *, ddc_profile_string_view, ddc_profile_id *
);
ddc_profile_status ddc_profile_intern_mapping(
    ddc_profile *, const ddc_profile_mapping *, ddc_profile_id *
);
ddc_profile_status ddc_profile_intern_function(
    ddc_profile *, const ddc_profile_function *, ddc_profile_id *
);
ddc_profile_status ddc_profile_intern_location(
    ddc_profile *, const ddc_profile_location *, ddc_profile_id *
);
/* Stacks are leaf-first. Depths above DDC_PROFILE_MAX_STACK_DEPTH return
 * DDC_PROFILE_LIMIT without truncation or modifying the output ID.
 * A location supports at most one function/line. */
ddc_profile_status ddc_profile_intern_stack(
    ddc_profile *, const ddc_profile_id *, size_t, ddc_profile_id *
);
/* Label order is significant for interning/untimestamped aggregation.
 * Every label requires a nonzero string ID as its key. */
ddc_profile_status ddc_profile_intern_labels(
    ddc_profile *, const ddc_profile_label *, size_t, ddc_profile_id *
);
/* has_timestamp == 0 sums matching stack/labels with saturating int64 arithmetic.
 * Present timestamps (including zero) always retain distinct observations, even when
 * identical. record is atomic on failure. No compression or per-observation allocation
 * on a warmed path with sufficient observation and aggregation-table capacity. */
ddc_profile_status ddc_profile_record(
    ddc_profile *,
    ddc_profile_id stack,
    ddc_profile_id labels,
    const int64_t *values,
    size_t n,
    int has_timestamp,
    int64_t timestamp
);
/* Emits one Zstandard-compressed pprof frame incrementally. Does not reset or
 * consume data, including on failure; caller may retry. Times are Unix ns. */
ddc_profile_status ddc_profile_serialize(
    ddc_profile *,
    int64_t start_ns,
    int64_t end_ns,
    ddc_profile_sink sink,
    void *context
);
/* Invalidates ALL IDs and empties the profile. Preserves value types/period,
 * compression workspace and normal working storage. Exceptional non-string spare
 * capacity is eventually released. All string contents remain cached until
 * clear_strings or destroy, regardless of serialization success.
 * Allocation-free; only generation exhaustion can fail for a valid instance. */
ddc_profile_status ddc_profile_reset(ddc_profile *);
/* Releases all retained string storage without allocating. Requires no metadata
 * or observations in the current generation: call after create or reset, before
 * interning metadata or serializing. NULL/non-empty instances return INVALID
 * without changes. Preserves configuration, workspace and other working storage. */
ddc_profile_status ddc_profile_clear_strings(ddc_profile *);
#ifdef __cplusplus
}
#endif
#endif
