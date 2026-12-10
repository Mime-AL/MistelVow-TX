#include "broadcast.h"
#include "psa/crypto.h"
#include <string.h>

/* HMAC-SHA256 via PSA Crypto (mbedTLS 3.6 / tf-psa-crypto has no public
 * mbedtls/sha256.h; PSA is the supported API in ESP-IDF 6.x).
 * Requires psa_crypto_init() to have been called (done in app_main). */
static void hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *msg, size_t msg_len,
                        uint8_t out[32])
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));

    psa_key_id_t kid = PSA_KEY_ID_NULL;
    if (psa_import_key(&attr, key, key_len, &kid) != PSA_SUCCESS) {
        return;
    }
    size_t out_len = 0;
    psa_mac_compute(kid, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                    msg, msg_len, out, 32, &out_len);
    psa_destroy_key(kid);
}

/* Pack num_bits of value into buf starting at bit_offset, MSB-first within each byte.
 * bit_offset 0 = MSB of buf[0]. */
void bcast_put_bits(uint8_t *buf, int bit_offset, uint32_t value, int num_bits)
{
    for (int i = 0; i < num_bits; i++) {
        int pos = bit_offset + i;                 /* absolute bit position */
        int byte_idx = pos / 8;
        int bit_idx  = 7 - (pos % 8);             /* MSB first in byte */
        uint32_t bit = (value >> (num_bits - 1 - i)) & 1;
        if (bit) {
            buf[byte_idx] |=  (1 << bit_idx);
        } else {
            buf[byte_idx] &= ~(1 << bit_idx);
        }
    }
}

/* Build payload (4 or 9 bytes) + 10-byte HMAC hash into buf.
 * Layout (MSB-first, 0-based bit offsets; Byte N covers bits 8*(N-1)..8*N-1):
 *   Byte1 (bit  0- 7) : Device ID (bit 0-3, 4 bit) | Epoch high 4 (bit 4-7)
 *   Byte2 (bit  8-15) : Epoch low 8 (epoch is 12 bit total, low 12 bits of cfg->epoch)
 *   Byte3 (bit 16-23) : Counter (8 bit)
 *   Byte4 (bit 24-31) : Channel state + flash (8 bit):
 *                       bit 24    = GRO
 *                       bit 25-29 = CH A-E on/off
 *                       bit 30    = flash (0 = trigger flash, 1 = no flash / config transfer)
 *                       bit 31    = 0 (always)
 *   Byte5-9 (bit 32-71): CH A-E output level, one byte each: [fine:2][lamp:1][coarse:5]
 *                       — only when GRO=1
 * HMAC-SHA256 over the payload, truncated to 10 bytes, appended right after the payload
 * (Byte10-19 in the full frame, Byte5-14 in the short frame).
 */
int bcast_build_frame(const bcast_cfg_t *cfg, uint8_t *buf)
{
    int payload_len;

    if (cfg->gro) {
        memset(buf, 0, BCAST_PAYLOAD_FULL);
        payload_len = BCAST_PAYLOAD_FULL;
    } else {
        memset(buf, 0, BCAST_PAYLOAD_SHORT);
        payload_len = BCAST_PAYLOAD_SHORT;
    }

    /* Header fields (always present) */
    bcast_put_bits(buf, 0,  cfg->devid & 0xF, 4);
    bcast_put_bits(buf, 4,  cfg->epoch & 0xFFF, 12);
    bcast_put_bits(buf, 16, cfg->counter & 0xFF, 8);

    /* Channel state + flash: bit24 = GRO, bit25-29 = CH A-E on/off,
     * bit30 = flash (0=trigger, 1=no-flash), bit31 = 0 */
    uint8_t chstate = 0;
    if (cfg->gro)   chstate |= 0x40;                 /* bit 24 of Byte4 -> chstate bit 6 */
    for (int i = 0; i < NUM_CHANNELS; i++) {
        if (cfg->ch[i].onoff) {
            chstate |= (1 << (5 - i));                /* bit 25 = CH A (0x20), ..., bit 29 = CH E (0x02) */
        }
    }
    if (cfg->flash) chstate |= 0x01;                  /* bit 30 of Byte4 -> chstate bit 0 */
    bcast_put_bits(buf, 24, chstate, 7);              /* bits 24-30; bit 31 stays 0 */

    /* Power levels: one byte per channel at Byte5-9, [fine:2][lamp:1][coarse:5]
     * (only in full payload; bit 31 of Byte4 stays 0) */
    if (cfg->gro) {
        for (int i = 0; i < NUM_CHANNELS; i++) {
            uint8_t pwr = (uint8_t)(((cfg->ch[i].fine & 0x3) << 6)
                                  | ((cfg->ch[i].lamp & 0x1) << 5)
                                  | (cfg->ch[i].coarse & 0x1F));
            bcast_put_bits(buf, 32 + i * 8, pwr, 8);
        }
    }

    /* HMAC-SHA256 over the payload, truncate to 10 bytes, append after payload */
    uint8_t full_mac[32];
    hmac_sha256(cfg->psk, PSK_LEN, buf, payload_len, full_mac);
    memcpy(buf + payload_len, full_mac, BCAST_HASH_LEN);

    return payload_len + BCAST_HASH_LEN;
}
