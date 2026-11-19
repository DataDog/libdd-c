// SPDX-License-Identifier: Apache-2.0
// Copyright 2026-Present Datadog, Inc.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "pb_encode.h"
#include "rapidhash.h"
#define ZSTD_STATIC_LINKING_ONLY
#include "zstd.h"

#define NAME vendor_map
#define KEY_TY uint64_t
#define VAL_TY uint64_t
#include "verstable.h"

int main(void) {
  const char input[] = "private dependency smoke test";
  vendor_map map;
  vendor_map_init(&map);
  uint64_t hash = rapidhash(input, sizeof(input));
  vendor_map_itr entry = vendor_map_insert(&map, hash, 42);
  if (vendor_map_is_end(entry) || entry.data->val != 42) {
    vendor_map_cleanup(&map);
    return 1;
  }
  vendor_map_cleanup(&map);

  pb_byte_t encoded[8];
  pb_ostream_t stream = pb_ostream_from_buffer(encoded, sizeof(encoded));
  if (!pb_encode_varint(&stream, 300) || stream.bytes_written != 2 ||
      encoded[0] != 0xac || encoded[1] != 0x02) {
    return 2;
  }

  size_t workspace_size = ZSTD_estimateCCtxSize(1);
  if (ZSTD_isError(workspace_size)) {
    return 3;
  }
  void *workspace = malloc(workspace_size);
  if (workspace == NULL) {
    return 4;
  }
  ZSTD_CCtx *context = ZSTD_initStaticCCtx(workspace, workspace_size);
  unsigned char compressed[256];
  size_t result =
      context == NULL
          ? 0
          : ZSTD_compressCCtx(
                context, compressed, sizeof(compressed), input, sizeof(input), 1
            );
  free(workspace);
  if (result == 0 || ZSTD_isError(result) || result < 4 ||
      memcmp(compressed, "\x28\xb5\x2f\xfd", 4) != 0) {
    return 5;
  }
  return 0;
}
