/* AES-CCM on the chip's AES hardware (ccm_hw.h). uds-ccmp.c's AES in C takes some 1.3 ms for a 150-byte frame on the ESP32-C6, and
 * two boards' cartridges put three of those on the way of each byte each way. This is the same CCM as uds-ccmp.c's (802.11 CCMP:
 * a 13-byte nonce, an 8-byte tag, a two-byte length field): the CBC-MAC over B0, the length-prefixed AAD and the message, each
 * zero-padded to whole blocks; the message under the CTR keystream from counter 1; the tag under counter 0's block. */
#include "ccm_hw.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "aes/esp_aes.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <mgba/internal/gb/sio/uds-ccmp.h>

#define BLOCK 16
#define MAX_AAD 64 /* uds-ccmp.c's own limit (802.11's AAD is 22 bytes): beyond it the two would not agree */
#define MAX_MESSAGE 2304
#define MAC_BYTES (BLOCK + BLOCK * ((2 + MAX_AAD + BLOCK - 1) / BLOCK) + BLOCK * ((MAX_MESSAGE + BLOCK - 1) / BLOCK))

/* The CBC-MAC's input and output. Only the wrapper task encrypts and decrypts (and ccm_hw_install, before it starts). */
static uint8_t s_mac_in[MAC_BYTES], s_mac_out[MAC_BYTES];

static bool mac(esp_aes_context *aes, const uint8_t nonce[UDS_CCM_NONCE], const uint8_t *aad, size_t aad_length,
                const uint8_t *message, size_t length, uint8_t tag[BLOCK])
{
    if (aad_length > MAX_AAD || length > MAX_MESSAGE) return false;
    uint8_t *p = s_mac_in;
    p[0] = (uint8_t)((aad_length ? 0x40 : 0) | (((UDS_CCM_TAG - 2) / 2) << 3) | 1);
    memcpy(&p[1], nonce, UDS_CCM_NONCE);
    p[14] = (uint8_t)(length >> 8);
    p[15] = (uint8_t)length;
    size_t n = BLOCK;
    if (aad_length) {
        const size_t padded = (2 + aad_length + BLOCK - 1) / BLOCK * BLOCK;
        memset(&p[n], 0, padded);
        p[n] = (uint8_t)(aad_length >> 8);
        p[n + 1] = (uint8_t)aad_length;
        memcpy(&p[n + 2], aad, aad_length);
        n += padded;
    }
    const size_t padded = (length + BLOCK - 1) / BLOCK * BLOCK;
    memcpy(&p[n], message, length);
    memset(&p[n + length], 0, padded - length);
    n += padded;
    uint8_t iv[BLOCK] = {0};
    if (esp_aes_crypt_cbc(aes, ESP_AES_ENCRYPT, n, iv, s_mac_in, s_mac_out) != 0) return false;
    memcpy(tag, &s_mac_out[n - BLOCK], BLOCK);
    return true;
}

/* out = in under the keystream from counter 1; counter 0's block to s0. */
static bool keystream(esp_aes_context *aes, const uint8_t nonce[UDS_CCM_NONCE], const uint8_t *in, size_t length, uint8_t *out,
                      uint8_t s0[BLOCK])
{
    uint8_t counter[BLOCK] = {1}; /* L - 1 */
    memcpy(&counter[1], nonce, UDS_CCM_NONCE);
    if (esp_aes_crypt_ecb(aes, ESP_AES_ENCRYPT, counter, s0) != 0) return false;
    if (!length) return true;
    counter[15] = 1;
    uint8_t stream[BLOCK];
    size_t offset = 0;
    return esp_aes_crypt_ctr(aes, length, &offset, counter, stream, in, out) == 0;
}

static bool hw_encrypt(const uint8_t key[16], const uint8_t nonce[UDS_CCM_NONCE], const uint8_t *aad, size_t aad_length,
                       const uint8_t *plain, size_t length, uint8_t *out)
{
    esp_aes_context aes;
    esp_aes_init(&aes);
    uint8_t tag[BLOCK], s0[BLOCK];
    const bool done = esp_aes_setkey(&aes, key, 128) == 0 && mac(&aes, nonce, aad, aad_length, plain, length, tag) &&
                      keystream(&aes, nonce, plain, length, out, s0);
    esp_aes_free(&aes);
    if (!done) return false;
    for (unsigned i = 0; i < UDS_CCM_TAG; ++i) out[length + i] = tag[i] ^ s0[i];
    return true;
}

static bool hw_decrypt(const uint8_t key[16], const uint8_t nonce[UDS_CCM_NONCE], const uint8_t *aad, size_t aad_length,
                       const uint8_t *in, size_t length, uint8_t *out, bool *match)
{
    esp_aes_context aes;
    esp_aes_init(&aes);
    uint8_t tag[BLOCK], s0[BLOCK];
    const bool done = esp_aes_setkey(&aes, key, 128) == 0 && keystream(&aes, nonce, in, length, out, s0) &&
                      mac(&aes, nonce, aad, aad_length, out, length, tag);
    esp_aes_free(&aes);
    if (!done) return false;
    uint8_t diff = 0;
    for (unsigned i = 0; i < UDS_CCM_TAG; ++i) diff |= (uint8_t)(in[length + i] ^ tag[i] ^ s0[i]);
    *match = diff == 0;
    return true;
}

static const struct UDSCcmBackend kBackend = {.encrypt = hw_encrypt, .decrypt = hw_decrypt};

/* The check's frames: message lengths around the block edges and up to the longest frame, with no AAD, 802.11's 22 bytes, and
   uds-ccmp.c's most. Their bytes come from a fixed generator, so that a failure can be repeated. */
static const uint16_t kLengths[] = {0, 1, 15, 16, 17, 31, 32, 33, 100, 111, 112, 113, 127, 128, 129, 200, 255, 256, 257, 600, 1440, 2304};
static const uint8_t kAadLengths[] = {22, 0, 7, 64};
#define TYPICAL_LENGTH 111 /* the payload of a 151-byte frame: one unit (gbwrap.c's latency figures) */
#define TIMED_HW 50
#define TIMED_SW 5

static uint32_t next_random(uint32_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

static void fill(uint32_t *state, uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)next_random(state);
}

/* One frame both ways: the hardware's sealed frame must be the code's to the byte, open to the message with its tag accepted, and
   refuse it with a bit of the tag changed. Returns what failed, or NULL. */
static const char *check(uint32_t *state, size_t length, size_t aad_length, uint8_t *message, uint8_t *expected, uint8_t *got)
{
    uint8_t key[16], nonce[UDS_CCM_NONCE], aad[MAX_AAD];
    fill(state, key, sizeof(key));
    fill(state, nonce, sizeof(nonce));
    fill(state, aad, aad_length);
    fill(state, message, length);
    udsCcmEncrypt(key, nonce, aad, aad_length, message, length, expected);
    if (!hw_encrypt(key, nonce, aad, aad_length, message, length, got)) return "the hardware refused to encrypt";
    if (memcmp(expected, got, length + UDS_CCM_TAG)) return "the sealed frames differ";
    bool match = false;
    if (!hw_decrypt(key, nonce, aad, aad_length, expected, length, got, &match)) return "the hardware refused to decrypt";
    if (!match) return "the hardware refused the code's tag";
    if (memcmp(message, got, length)) return "the opened frames differ";
    expected[length + (length % UDS_CCM_TAG)] ^= 0x10;
    if (!hw_decrypt(key, nonce, aad, aad_length, expected, length, got, &match) || match) return "the hardware took a wrong tag";
    return NULL;
}

bool ccm_hw_install(void)
{
    udsCcmSetBackend(NULL);
    uint8_t *message = malloc(MAX_MESSAGE), *expected = malloc(MAX_MESSAGE + UDS_CCM_TAG), *got = malloc(MAX_MESSAGE + UDS_CCM_TAG);
    if (!message || !expected || !got) {
        free(message);
        free(expected);
        free(got);
        ESP_LOGW("ccm_hw", "no memory to check the AES hardware: AES stays in software");
        return false;
    }
    uint32_t state = 0x2D2D2D2Du;
    const char *failure = NULL;
    size_t failed_length = 0, failed_aad = 0;
    unsigned checked = 0;
    for (unsigned a = 0; a < sizeof(kAadLengths) && !failure; ++a) {
        for (unsigned l = 0; l < sizeof(kLengths) / sizeof(kLengths[0]) && !failure; ++l) {
            failure = check(&state, kLengths[l], kAadLengths[a], message, expected, got);
            failed_length = kLengths[l];
            failed_aad = kAadLengths[a];
            ++checked;
        }
    }
    uint32_t hw_us = 0, sw_us = 0;
    if (!failure) {
        uint8_t key[16], nonce[UDS_CCM_NONCE], aad[22];
        fill(&state, key, sizeof(key));
        fill(&state, nonce, sizeof(nonce));
        fill(&state, aad, sizeof(aad));
        fill(&state, message, TYPICAL_LENGTH);
        int64_t start = esp_timer_get_time();
        for (unsigned i = 0; i < TIMED_HW; ++i) hw_encrypt(key, nonce, aad, sizeof(aad), message, TYPICAL_LENGTH, got);
        hw_us = (uint32_t)((esp_timer_get_time() - start) / TIMED_HW);
        start = esp_timer_get_time();
        for (unsigned i = 0; i < TIMED_SW; ++i) udsCcmEncrypt(key, nonce, aad, sizeof(aad), message, TYPICAL_LENGTH, expected);
        sw_us = (uint32_t)((esp_timer_get_time() - start) / TIMED_SW);
    }
    free(message);
    free(expected);
    free(got);
    if (failure) {
        ESP_LOGW("ccm_hw", "AES hardware check failed on frame %u (%u bytes, %u of AAD): %s; AES stays in software", checked,
                 (unsigned)failed_length, (unsigned)failed_aad, failure);
        return false;
    }
    udsCcmSetBackend(&kBackend);
    ESP_LOGW("ccm_hw", "AES hardware matched the software on %u frames: in use (a %u-byte frame: %lu us, against %lu us)", checked,
             TYPICAL_LENGTH, (unsigned long)hw_us, (unsigned long)sw_us);
    return true;
}
