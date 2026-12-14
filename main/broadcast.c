#include "broadcast.h"
#include "psa/crypto.h"
#include <string.h>

/* HMAC-SHA256 via PSA Crypto (mbedTLS 3.6 / tf-psa-crypto has no public
 * mbedtls/sha256.h; PSA is the supported API in ESP-IDF 6.x).
 * Requires psa_crypto_init() to have been called (done in app_main).
 *
 * The PSK is imported ONCE (bcast_hmac_set_key) and the key id is cached —
 * psa_import_key/psa_destroy_key on every frame would dominate the build time.
 * The key swap is RCU-style: import the new key, publish its id, then destroy
 * the old one, so a concurrent hmac_sha256() that already loaded the old id
 * still completes (single core: the id store/load is atomic). */
static psa_key_id_t s_hmac_key = PSA_KEY_ID_NULL;

esp_err_t bcast_hmac_set_key(const uint8_t psk[PSK_LEN])
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_HMAC(PSA_ALG_SHA_256));

    psa_key_id_t new_id = PSA_KEY_ID_NULL;
    if (psa_import_key(&attr, psk, PSK_LEN, &new_id) != PSA_SUCCESS) {
        return ESP_ERR_INVALID_STATE;
    }
    psa_key_id_t old = s_hmac_key;
    s_hmac_key = new_id;
    if (old != PSA_KEY_ID_NULL) {
        psa_destroy_key(old);
    }
    return ESP_OK;
}

static int hmac_sha256(const uint8_t *msg, size_t msg_len, uint8_t out[32])
{
    psa_key_id_t kid = s_hmac_key;
    if (kid == PSA_KEY_ID_NULL) return -1;
    size_t out_len = 0;
    if (psa_mac_compute(kid, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                        msg, msg_len, out, 32, &out_len) != PSA_SUCCESS
        || out_len != 32) {
        return -1;
    }
    return 0;
}

/* Build payload (4 or 9 bytes depending on gro) + 10-byte HMAC hash into buf.
 * Layout (MSB-first bit numbering; Byte N covers bits 8*(N-1)..8*N-1):
 *   Byte1 (bit  0- 7) : Device ID (bit 0-3, 4 bit, high nibble) | Epoch high 4 (bit 4-7)
 *   Byte2 (bit  8-15) : Epoch low 8 (epoch is 12 bit total, low 12 bits of cfg->epoch)
 *   Byte3 (bit 16-23) : Counter (8 bit)
 *   Byte4 (bit 24-31) : Channel state + flash (8 bit):
 *                       bit 24    = gro
 *                       bit 25-29 = CH A-E on/off
 *                       bit 30    = flash (0 = trigger flash, 1 = no flash / config transfer)
 *                       bit 31    = 0 (always)
 *   Byte5-9 (bit 32-71): CH A-E output level, one byte each: [fine:2][lamp:1][coarse:5]
 *                       — only when gro=1
 * HMAC-SHA256 over the payload, truncated to 10 bytes, appended right after the payload
 * (Byte10-19 in the full frame, Byte5-14 in the short frame).
 *
 * The payload is byte-aligned, so it is written as whole bytes directly
 * (buf[3] = chstate << 1, because bit 24 is the MSB of Byte4). */
int bcast_build_frame(const bcast_cfg_t *cfg, uint8_t gro, uint8_t flash, uint8_t *buf)
{
    int payload_len = gro ? BCAST_PAYLOAD_FULL : BCAST_PAYLOAD_SHORT;
    memset(buf, 0, payload_len);

    /* Header fields (always present) */
    buf[0] = (uint8_t)(((cfg->devid & 0xF) << 4) | ((cfg->epoch >> 8) & 0xF));
    buf[1] = (uint8_t)(cfg->epoch & 0xFF);
    buf[2] = (uint8_t)(cfg->counter & 0xFF);

    /* Channel state + flash, packed into chstate then shifted into Byte4:
     * chstate bit6 = gro, bit5..1 = CH A-E on/off, bit0 = flash. */
    uint8_t chstate = 0;
    if (gro)   chstate |= 0x40;                      /* bit 24 of Byte4 -> chstate bit 6 */
    for (int i = 0; i < NUM_CHANNELS; i++) {
        if (cfg->ch[i].onoff) {
            chstate |= (uint8_t)(1 << (5 - i));       /* bit 25 = CH A (0x20), ..., bit 29 = CH E (0x02) */
        }
    }
    if (flash) chstate |= 0x01;                        /* bit 30 of Byte4 -> chstate bit 0 */
    buf[3] = (uint8_t)(chstate << 1);                  /* bits 24-30 -> Byte4 bit7..1; bit 31 stays 0 */

    /* Power levels: one byte per channel at Byte5-9, [fine:2][lamp:1][coarse:5]
     * (only in full payload; bit 31 of Byte4 stays 0) */
    if (gro) {
        for (int i = 0; i < NUM_CHANNELS; i++) {
            buf[4 + i] = (uint8_t)(((cfg->ch[i].fine & 0x3) << 6)
                                 | ((cfg->ch[i].lamp & 0x1) << 5)
                                 | (cfg->ch[i].coarse & 0x1F));
        }
    }

    /* HMAC-SHA256 over the payload, truncate to 10 bytes, append after payload */
    uint8_t full_mac[32];
    if (hmac_sha256(buf, payload_len, full_mac) != 0) {
        return -1;
    }
    memcpy(buf + payload_len, full_mac, BCAST_HASH_LEN);

    return payload_len + BCAST_HASH_LEN;
}
