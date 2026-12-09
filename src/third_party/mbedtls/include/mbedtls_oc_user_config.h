/* OpenCodeNX's changes to Mbed TLS's default configuration (read at the end
 * of mbedtls/mbedtls_config.h through MBEDTLS_USER_CONFIG_FILE): what node's
 * tls needs (TLS 1.2 and 1.3, both sides, ALPN, SNI, tickets, the usual
 * curves, RSA and ECDSA certificates) and its crypto (ciphers, keys,
 * signatures, key generation), nothing for DTLS or files, and the app's own
 * randomness (src/core/nxsh_tls.cpp: mbedtls_hardware_poll). */

/* Randomness: the console's (csrng) or the host's, never a file. */
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT

/* Several shells can run node at once, each on a thread of its own. */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD

/* Ciphers and modes neither TLS nor node's crypto uses (crypto keeps XTS,
 * CCM, RIPEMD-160, SHA-3 and every curve; it does CFB, OFB and key wrap
 * itself). */
#undef MBEDTLS_CIPHER_PADDING_ONE_AND_ZEROS
#undef MBEDTLS_CIPHER_PADDING_ZEROS_AND_LEN
#undef MBEDTLS_CIPHER_PADDING_ZEROS
#undef MBEDTLS_CAMELLIA_C
#undef MBEDTLS_ARIA_C
#undef MBEDTLS_CMAC_C
#undef MBEDTLS_NIST_KW_C
#undef MBEDTLS_CIPHER_MODE_CFB
#undef MBEDTLS_CIPHER_MODE_OFB
#undef MBEDTLS_PADLOCK_C

/* Key exchanges: certificates only (no PSK, no static ECDH). */
#undef MBEDTLS_KEY_EXCHANGE_PSK_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_DHE_PSK_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_ECDHE_PSK_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_RSA_PSK_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_ECDH_ECDSA_ENABLED
#undef MBEDTLS_KEY_EXCHANGE_ECDH_RSA_ENABLED
#undef MBEDTLS_ECJPAKE_C

/* No DTLS, no renegotiation, nothing to save a context with. */
#undef MBEDTLS_SSL_PROTO_DTLS
#undef MBEDTLS_SSL_DTLS_CONNECTION_ID
#undef MBEDTLS_SSL_DTLS_CONNECTION_ID_COMPAT
#undef MBEDTLS_SSL_DTLS_ANTI_REPLAY
#undef MBEDTLS_SSL_DTLS_HELLO_VERIFY
#undef MBEDTLS_SSL_DTLS_CLIENT_PORT_REUSE
#undef MBEDTLS_SSL_COOKIE_C
#undef MBEDTLS_SSL_CONTEXT_SERIALIZATION
#undef MBEDTLS_SSL_RENEGOTIATION
#undef MBEDTLS_SSL_MAX_FRAGMENT_LENGTH

/* Files, sockets and clocks are the app's. */
#undef MBEDTLS_FS_IO
#undef MBEDTLS_NET_C
#undef MBEDTLS_TIMING_C
#undef MBEDTLS_PSA_CRYPTO_STORAGE_C
#undef MBEDTLS_PSA_ITS_FILE_C

/* Writing certificates and requests, LMS, PKCS#7 (crypto's keys are
 * generated, and written by src/core/nxsh_crypto.cpp and crypto's JS). */
#undef MBEDTLS_X509_CSR_PARSE_C
#undef MBEDTLS_X509_CREATE_C
#undef MBEDTLS_X509_CRT_WRITE_C
#undef MBEDTLS_X509_CSR_WRITE_C
#undef MBEDTLS_PEM_WRITE_C
#undef MBEDTLS_PKCS7_C
#undef MBEDTLS_LMS_C
#undef MBEDTLS_PK_RSA_ALT_SUPPORT

/* Diagnostics and self tests. */
#undef MBEDTLS_DEBUG_C
#undef MBEDTLS_SELF_TEST
#undef MBEDTLS_VERSION_FEATURES
#undef MBEDTLS_VERSION_C


/* The Switch is no platform Mbed TLS knows a millisecond clock for:
 * src/core/nxsh_tls.cpp gives it one. */
#if defined(__SWITCH__)
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#endif

/* Its symbols renamed, beside the system Mbed TLS (see the file). */
#include "mbedtls_oc_rename.h"
