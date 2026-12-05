#ifndef BROADCAST_H
#define BROADCAST_H

#include <stdint.h>
#include <stddef.h>
#include "nvs_storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Protocol constants */
#define BCAST_HASH_LEN          10      /* HMAC-SHA256 truncated to 10 bytes */
#define BCAST_PAYLOAD_FULL      9       /* full payload: 72 bits, Byte1-9 (GRO=1) */
#define BCAST_PAYLOAD_SHORT     4       /* short payload: 32 bits, Byte1-4 (GRO=0) */
#define BCAST_FRAME_MAX         (BCAST_PAYLOAD_FULL + BCAST_HASH_LEN)   /* 19 bytes */
#define BCAST_FRAME_SHORT       (BCAST_PAYLOAD_SHORT + BCAST_HASH_LEN) /* 14 bytes */

/* Device-wide broadcast configuration — same as device_cfg_t in nvs_storage.h,
 * kept in RAM at runtime, persisted to NVS only on shutdown. */
typedef device_cfg_t bcast_cfg_t;

/* Build one broadcast frame into buf.
 * Frame = payload (4 or 9 bytes depending on cfg->gro) || hash (10 bytes).
 * Returns total frame length (14 or 19), or -1 on error.
 * buf must be at least BCAST_FRAME_MAX bytes. */
int bcast_build_frame(const bcast_cfg_t *cfg, uint8_t *buf);

/* Helper: pack num_bits of value into buf at bit_offset (MSB-first, big-endian bit order) */
void bcast_put_bits(uint8_t *buf, int bit_offset, uint32_t value, int num_bits);

#ifdef __cplusplus
}
#endif

#endif /* BROADCAST_H */
