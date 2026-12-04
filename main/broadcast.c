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

/* Build payload (4 or 10 bytes) + 10-byte HMAC hash into buf.
 * Layout (MSB-first, 80 bits full / 32 bits short):
 *   bit  0- 3 : Device ID      (4 bit)
 *   bit  4-15 : Epoch          (12 bit, low 12 bits of cfg->epoch)
 *   bit 16-23 : Counter        (8 bit)
 *   bit 24-29 : Channel state  (6 bit: bit24 = GRO, bit25-29 = CH A-E on/off)
 *   bit 30-31 : 0 (short payload padding)
 *   bit 30-79 : 5 x power level (10 bit each: [fine:2][coarse:8]) — only when GRO=1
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

    /* Channel state: bit24 = GRO flag, bit25-29 = CH A-E on/off */
    uint8_t chstate = 0;
    if (cfg->gro) chstate |= 0x20;                 /* bit 24 */
    for (int i = 0; i < NUM_CHANNELS; i++) {
        if (cfg->ch[i].onoff) {
            chstate |= (1 << (4 - i));             /* bit 25 = CH A (0x10), ..., bit 29 = CH E (0x01) */
        }
    }
    bcast_put_bits(buf, 24, chstate, 6);

    /* Power levels: 5 x 10 bit starting at bit 30 (only in full payload) */
    if (cfg->gro) {
        for (int i = 0; i < NUM_CHANNELS; i++) {
            uint16_t pwr = ((cfg->ch[i].fine & 0x3) << 8) | (cfg->ch[i].coarse & 0xFF);
            bcast_put_bits(buf, 30 + i * 10, pwr, 10);
        }
    }

    /* HMAC-SHA256 over the payload, truncate to 10 bytes, append after payload */
    uint8_t full_mac[32];
    hmac_sha256(cfg->psk, PSK_LEN, buf, payload_len, full_mac);
    memcpy(buf + payload_len, full_mac, BCAST_HASH_LEN);

    return payload_len + BCAST_HASH_LEN;
}
