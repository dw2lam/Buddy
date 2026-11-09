#include "rtsp_rsa.h"

#include <string.h>

#include "esp_log.h"
#include <stdlib.h>

#include "mbedtls/bignum.h"
#include "psa/crypto.h"
#include "rtsp_rsa_key.h"
#include "sodium/utils.h" // sodium_base642bin, sodium_bin2base64

static const char *TAG = "rtsp_rsa";

// Well-known AirPlay RSA private key (public knowledge, used by all receivers)
/* The key itself is in rtsp_rsa_key.h, as its modulus and private exponent. */

/* Buddy: Mbed TLS 4 (ESP-IDF v6) dropped the PK/RSA/CTR-DRBG APIs used here
 * upstream, so the two private-key operations are done on the numbers
 * directly: out = in^d mod n, with the padding by hand. */
#define RSA_LEN 256

static int rsa_private(const uint8_t in[RSA_LEN], uint8_t out[RSA_LEN]) {
  mbedtls_mpi n, d, x, y;
  mbedtls_mpi_init(&n);
  mbedtls_mpi_init(&d);
  mbedtls_mpi_init(&x);
  mbedtls_mpi_init(&y);
  int ret = mbedtls_mpi_read_string(&n, 16, AIRPORT_RSA_N);
  if (!ret) ret = mbedtls_mpi_read_string(&d, 16, AIRPORT_RSA_D);
  if (!ret) ret = mbedtls_mpi_read_binary(&x, in, RSA_LEN);
  if (!ret && mbedtls_mpi_cmp_mpi(&x, &n) >= 0) ret = -1;
  if (!ret) ret = mbedtls_mpi_exp_mod(&y, &x, &d, &n, NULL);
  if (!ret) ret = mbedtls_mpi_write_binary(&y, out, RSA_LEN);
  mbedtls_mpi_free(&n);
  mbedtls_mpi_free(&d);
  mbedtls_mpi_free(&x);
  mbedtls_mpi_free(&y);
  return ret;
}

static void sha1(const uint8_t *in, size_t len, uint8_t out[20]) {
  size_t olen;
  psa_crypto_init();   /* once; later calls return at once */
  psa_hash_compute(PSA_ALG_SHA_1, in, len, out, 20, &olen);
}

/* MGF1 with SHA-1, XORed into buf. */
static void mgf1_xor(uint8_t *buf, size_t len, const uint8_t *seed, size_t seed_len) {
  uint8_t in[RSA_LEN + 4], h[20];
  memcpy(in, seed, seed_len);
  for (uint32_t c = 0, done = 0; done < len; c++) {
    in[seed_len] = (uint8_t)(c >> 24);
    in[seed_len + 1] = (uint8_t)(c >> 16);
    in[seed_len + 2] = (uint8_t)(c >> 8);
    in[seed_len + 3] = (uint8_t)c;
    sha1(in, seed_len + 4, h);
    for (size_t i = 0; i < 20 && done < len; i++) buf[done++] ^= h[i];
  }
}

// Simple base64 decode using libsodium
static int b64_decode(const char *b64, uint8_t *out, size_t out_size,
                      size_t *out_len) {
  // Apple base64 may lack padding — libsodium handles that with _IGNORE variant
  if (sodium_base642bin(out, out_size, b64, strlen(b64), "\r\n \t", out_len,
                        NULL, sodium_base64_VARIANT_ORIGINAL_NO_PADDING) != 0) {
    // Try with padding variant
    if (sodium_base642bin(out, out_size, b64, strlen(b64), "\r\n \t", out_len,
                          NULL, sodium_base64_VARIANT_ORIGINAL) != 0) {
      return -1;
    }
  }
  return 0;
}

// Simple base64 encode using libsodium, strip trailing '='
static int b64_encode(const uint8_t *data, size_t data_len, char *out,
                      size_t out_size) {
  char *result = sodium_bin2base64(out, out_size, data, data_len,
                                   sodium_base64_VARIANT_ORIGINAL_NO_PADDING);
  return result ? 0 : -1;
}

int rsa_apple_challenge_response(const char *challenge_b64, uint32_t ip_addr,
                                 const uint8_t mac[6], char *out_b64,
                                 size_t out_b64_size) {
  // Decode challenge
  uint8_t challenge[32];
  size_t challenge_len = 0;
  if (b64_decode(challenge_b64, challenge, sizeof(challenge), &challenge_len) !=
      0) {
    ESP_LOGE(TAG, "Failed to decode Apple-Challenge");
    return -1;
  }

  // Build response data: challenge + IP(4) + MAC(6), padded to 32 bytes
  uint8_t data[32];
  memset(data, 0, sizeof(data));
  size_t pos = 0;

  if (challenge_len > 22) {
    challenge_len = 22; // Max room for challenge if IP + MAC must fit
  }
  memcpy(data + pos, challenge, challenge_len);
  pos += challenge_len;

  memcpy(data + pos, &ip_addr, 4);
  pos += 4;

  memcpy(data + pos, mac, 6);
  // pos is now at most 32, rest is zero-padded

  // RSA PKCS1 v1.5 "private encrypt" — equivalent to OpenSSL's
  // RSA_private_encrypt(..., RSA_PKCS1_PADDING).
  // mbedtls_rsa_pkcs1_sign with MBEDTLS_MD_NONE applies type-1 padding
  // (0x00 0x01 0xFF..0xFF 0x00 <data>) then the private key operation.
  uint8_t em[RSA_LEN];
  size_t rsa_len = RSA_LEN;
  uint8_t *rsa_out = malloc(rsa_len);
  if (!rsa_out) {
    return -1;
  }
  /* Type 1 padding: 00 01 FF..FF 00 data */
  em[0] = 0x00;
  em[1] = 0x01;
  memset(em + 2, 0xFF, RSA_LEN - 3 - 32);
  em[RSA_LEN - 33] = 0x00;
  memcpy(em + RSA_LEN - 32, data, 32);
  int ret = rsa_private(em, rsa_out);
  if (ret != 0) {
    ESP_LOGE(TAG, "RSA sign failed: -0x%04x", -ret);
    free(rsa_out);
    return -1;
  }

  // Base64 encode result without padding
  ret = b64_encode(rsa_out, rsa_len, out_b64, out_b64_size);
  free(rsa_out);

  if (ret != 0) {
    ESP_LOGE(TAG, "Failed to base64-encode RSA response");
    return -1;
  }

  return 0;
}

int rsa_decrypt_aes_key(const char *encrypted_b64, uint8_t *out_key,
                        size_t out_key_size, size_t *out_key_len) {
  // Decode the base64 RSA-encrypted key
  uint8_t encrypted[512];
  size_t encrypted_len = 0;
  if (b64_decode(encrypted_b64, encrypted, sizeof(encrypted), &encrypted_len) !=
      0) {
    ESP_LOGE(TAG, "Failed to decode RSA-encrypted AES key");
    return -1;
  }

  ESP_LOGI(TAG, "RSA-encrypted AES key: %zu bytes (expected 256)",
           encrypted_len);

  // RSA OAEP-SHA1 decrypt (RAOP uses OAEP padding for the AES key)
  if (encrypted_len != RSA_LEN) {
    ESP_LOGE(TAG, "RSA AES key: %zu bytes", encrypted_len);
    return -1;
  }
  uint8_t em[RSA_LEN];
  if (rsa_private(encrypted, em) != 0 || em[0] != 0) {
    ESP_LOGE(TAG, "RSA AES key decrypt failed");
    return -1;
  }
  uint8_t *seed = em + 1, *db = em + 21;
  size_t db_len = RSA_LEN - 21;
  mgf1_xor(seed, 20, db, db_len);
  mgf1_xor(db, db_len, seed, 20);
  uint8_t lhash[20];
  sha1((const uint8_t *)"", 0, lhash);
  size_t i = 20;
  while (i < db_len && db[i] == 0) i++;
  if (memcmp(db, lhash, 20) != 0 || i >= db_len || db[i] != 0x01) {
    ESP_LOGE(TAG, "RSA AES key: bad OAEP padding");
    return -1;
  }
  i++;
  size_t olen = db_len - i;
  if (olen > out_key_size) {
    return -1;
  }
  memcpy(out_key, db + i, olen);
  *out_key_len = olen;
  ESP_LOGI(TAG, "Decrypted AES key: %zu bytes", olen);
  return 0;
}
