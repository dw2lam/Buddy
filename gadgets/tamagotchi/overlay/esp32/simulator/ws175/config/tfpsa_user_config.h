/* TF-PSA-Crypto for the simulator: the default configuration, made thread-safe
 * (the chat task and, later, Link's tasks share the PSA key store). */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
