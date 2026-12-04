/*
**	Generals - Mbed TLS configuration for online play (not part of upstream Mbed TLS)
**	Licensed under GPL v3 (see LICENSE.md).
**
**	The whole build configuration of the bundled Mbed TLS 3.6 (game/vendor/mbedtls, unmodified).
**	It replaces upstream's include/mbedtls/mbedtls_config.h: the file
**	game/vendor/mbedtls-config/mbedtls/mbedtls_config.h includes this one, and that directory is
**	put BEFORE vendor/mbedtls/include on the include path of every file (C and C++) that uses
**	Mbed TLS, so "mbedtls/mbedtls_config.h" resolves here everywhere and the library and its
**	callers always agree on the configuration (P2P_MBEDTLS_CONFIG lets callers check that).
**
**	What it enables, and nothing more:
**	- TLS 1.2 and TLS 1.3, client side only (secure WebSocket connections to Nostr relays);
**	- X.509 certificate parsing and chain verification (PEM bundle from memory, no files);
**	- AEAD cipher suites only: AES-GCM and ChaCha20-Poly1305, with ECDHE key exchange on
**	  x25519, secp256r1 and secp384r1; RSA (PKCS#1 v1.5 and PSS) and ECDSA verification;
**	- SHA-256/384/512, HMAC, HKDF and the raw ChaCha20 cipher (NIP-44);
**	- PSA Crypto (TLS 1.3 needs it), CTR_DRBG seeded from the platform entropy source.
**	Not enabled: server side, sockets (net_sockets), file system access, threading, DTLS,
**	renegotiation, session tickets, CBC/CCM suites, static RSA and (EC)DH key exchanges, SHA-1/MD5.
**
**	PSA Crypto: call psa_crypto_init() once before the first TLS 1.3 handshake. Without
**	MBEDTLS_THREADING_C the PSA and TLS layers must be used from one thread at a time.
*/
#ifndef P2P_MBEDTLS_CONFIG
#define P2P_MBEDTLS_CONFIG 1

/* ---------------------------------------------------------------- system */
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
#define MBEDTLS_PLATFORM_C

/* ---------------------------------------------------------------- symmetric ciphers */
#define MBEDTLS_AES_C
#define MBEDTLS_AESNI_C	/* hardware AES (constant time) where the CPU has it */
#define MBEDTLS_AESCE_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_CIPHER_C

/* ---------------------------------------------------------------- hashes, MAC, KDF */
#define MBEDTLS_MD_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA256_C
/* the ARMv8 SHA-256 instructions when the processor has them (Apple Silicon, most ARM Linux): the
   Nostr proof of work hashes a lot; elsewhere the plain C version is used */
#define MBEDTLS_SHA256_USE_ARMV8_A_CRYPTO_IF_PRESENT
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_HKDF_C

/* ---------------------------------------------------------------- random numbers */
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C

/* ---------------------------------------------------------------- public key */
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C

/* ---------------------------------------------------------------- PSA Crypto (TLS 1.3) */
#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_KEY_STORE_DYNAMIC

/* ---------------------------------------------------------------- X.509 */
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT

/* ---------------------------------------------------------------- TLS (client only) */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_ALPN
#define MBEDTLS_SSL_ALL_ALERT_MESSAGES

/* modern AEAD suites only, strongest first */
#define MBEDTLS_SSL_CIPHERSUITES \
	MBEDTLS_TLS1_3_AES_256_GCM_SHA384, \
	MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256, \
	MBEDTLS_TLS1_3_AES_128_GCM_SHA256, \
	MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, \
	MBEDTLS_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384, \
	MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, \
	MBEDTLS_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, \
	MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, \
	MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256

/* ---------------------------------------------------------------- misc */
#define MBEDTLS_ERROR_C

#endif
