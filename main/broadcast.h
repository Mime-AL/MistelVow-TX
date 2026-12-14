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
#define BCAST_PAYLOAD_FULL      9       /* full payload: 72 bits, Byte1-9 (gro=1) */
#define BCAST_PAYLOAD_SHORT     4       /* short payload: 32 bits, Byte1-4 (gro=0) */
#define BCAST_FRAME_MAX         (BCAST_PAYLOAD_FULL + BCAST_HASH_LEN)   /* 19 bytes */
#define BCAST_FRAME_SHORT       (BCAST_PAYLOAD_SHORT + BCAST_HASH_LEN) /* 14 bytes */

/* Device-wide broadcast configuration — same as device_cfg_t in nvs_storage.h,
 * kept in RAM at runtime, persisted to NVS only on shutdown. */
typedef device_cfg_t bcast_cfg_t;

/* Build one broadcast frame into buf.
 * Frame = payload (4 or 9 bytes depending on gro) || hash (10 bytes).
 * gro:   0 = short payload (no output levels, 4B + 10B = 14B frame),
 *        1 = full payload (output levels, 9B + 10B = 19B frame).
 *        The gro bit is NOT a stored config — it is decided by the actual
 *        transmission: ISR trigger sends gro=0, parameter broadcasts gro=1.
 * flash: 0 = trigger flash (strobe), 1 = no flash (config transfer).
 * Payload is byte-aligned and written as whole bytes (no per-bit packing).
 * HMAC-SHA256 uses the key cached by bcast_hmac_set_key().
 * Returns total frame length (14 or 19), or -1 on error.
 * buf must be at least BCAST_FRAME_MAX bytes. */
int bcast_build_frame(const bcast_cfg_t *cfg, uint8_t gro, uint8_t flash, uint8_t *buf);

/* Import psk as the cached HMAC-SHA256 key (PSA), replacing any previous key.
 * Must be called after psa_crypto_init() and whenever the PSK changes
 * (boot: once after loading cfg; AT+PSK=: before rebuilding the frame cache).
 * The swap is RCU-style — new key imported and published before the old one
 * is destroyed — so a concurrent frame build using the old key id stays valid.
 * Returns ESP_OK on success. */
esp_err_t bcast_hmac_set_key(const uint8_t psk[PSK_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* BROADCAST_H */
