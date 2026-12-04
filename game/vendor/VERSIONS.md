# Bundled libraries (game/vendor)

Third-party code used by online play, copied here unmodified from the official releases (only
the files the build needs). Nothing is installed on the system. play.sh builds the C files
listed in `sources.txt`. Added 2026-12-03.

| Library | Version | Licence | Directory |
|---|---|---|---|
| Monocypher | 4.0.3 | BSD-2-Clause or CC0-1.0 (`monocypher/LICENCE.md`) | `monocypher/` |
| libsecp256k1 | 0.8.0 | MIT (`secp256k1/COPYING`) | `secp256k1/` |
| Mbed TLS | 3.6.8 (3.6 LTS) | Apache-2.0 or GPL-2.0-or-later (`mbedtls/LICENSE`) | `mbedtls/` |
| Mozilla root certificates (curl's `cacert.pem`) | 2026-12-03 04:12:02 GMT | MPL-2.0 (`cacert/LICENSE-MPL-2.0.txt`) | `cacert/` |

Our own file, not upstream code: `mbedtls-config/` (the Mbed TLS build configuration).

## Monocypher 4.0.3
- Source: https://monocypher.org/download/monocypher-4.0.3.tar.gz (released 2026-06-15; the
  latest of the 4.0 line, which replaced 4.0.2 with a fix for an EdDSA timing leak; the API is
  unchanged from 4.0.2).
- SHA-256 of the archive: `8cc9bc341a66249016db9bd70e9142d8d0aef9945973744b1ac05dbc55d8ee66`
- Verified: SHA-512 of the archive matches the published
  https://monocypher.org/download/monocypher-4.0.3.tar.gz.sha512
  (`40904ada5c7ee4f7741733e38b69a30a4b0561cbffba5ffe7c2dce16136d540251ec0d9056ff606510d3b5b708fb8a40db7e0870d4a0b2dc17ba2bfb880f8965`).
  The project publishes no signatures, so this checks transfer integrity against the same server.
- Files: `src/monocypher.c`, `src/monocypher.h` (placed directly in `monocypher/`),
  `LICENCE.md`, `AUTHORS.md`. The optional Ed25519 files are not used.
- Tests run: the tarball's `tests/test.c` (all tests OK).

## libsecp256k1 0.8.0
- Source: https://github.com/bitcoin-core/secp256k1, tag `v0.8.0` (commit
  `6e2c8bc4ecdc6e71dbe7a368f360d8d453ce435d`), and the release archive
  https://github.com/bitcoin-core/secp256k1/releases/download/v0.8.0/libsecp256k1-0.8.0.tar.gz
- SHA-256 of the archive: `dd685546f9e717b9adde329acd5a4cd8083d40f710fdb0a603ee5a83f908132b`
- Verified: the signed tag `v0.8.0` and the archive's detached signature (`.tar.gz.sig`) both
  have a good GnuPG signature by Sebastian Falbesoner, key
  `6A8F 9C26 6528 E25A EB1D 7731 C237 1D91 CB71 6EA7`, which is one of the maintainer keys listed in
  the project's SECURITY.md (key fetched from keys.openpgp.org into a temporary keyring). The
  archive's contents are identical to the tag.
- Files: `include/` (secp256k1.h, _preallocated, _ecdh, _extrakeys, _schnorrsig),
  `src/secp256k1.c`, `src/precomputed_ecmult.c`, `src/precomputed_ecmult_gen.c`, the library
  headers of `src/` (not the test and benchmark ones) and `src/modules/{ecdh,extrakeys,schnorrsig}/main_impl.h`, `COPYING`.
- Modules: ecdh, extrakeys, schnorrsig (`-DENABLE_MODULE_*=1` in sources.txt). Users of the
  headers define `SECP256K1_STATIC` (static linking; needed on Windows).
- Tests run: the project's `src/tests.c` (with and without VERIFY) and the BIP-340 test vectors.

## Mbed TLS 3.6.8
- Source: https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2
  (the official release file; tag `mbedtls-3.6.8` / `v3.6.8`, commit
  `82e69999f91126589a28b70dd75b69fbcabe2711`, released 2026-11-16).
- SHA-256 of the archive: `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`
- Verified: matches the SHA-256 published in the release notes and in the release's
  `mbedtls-3.6.8-sha256sum.txt`. The release tags are annotated but not GPG-signed and the project
  publishes no signature for the archive, so no signature check was possible. As a further check,
  every file of `include/` and `library/` in the archive is identical to the git tag.
- Files: `include/` (complete), `library/*.h` and the `library/*.c` files this configuration
  compiles (listed in sources.txt), `LICENSE`.
- Configuration: `mbedtls-config/p2p_mbedtls_config.h` (TLS 1.2/1.3 client only, X.509, AES-GCM
  and ChaCha20-Poly1305, ECDHE on x25519/secp256r1/secp384r1, RSA and ECDSA verification,
  SHA-256/384/512, HMAC, HKDF, PSA Crypto, CTR_DRBG with the platform entropy source; no server, no
  sockets, no file system, no threading, no SHA-1). `mbedtls-config/mbedtls/mbedtls_config.h`
  replaces the upstream configuration for every file compiled with `-Ivendor/mbedtls-config`
  ahead of `-Ivendor/mbedtls/include`. Call `psa_crypto_init()` before the first TLS 1.3
  handshake; without MBEDTLS_THREADING_C use PSA and TLS from one thread at a time.
- Tests run: the self tests of SHA-256/512, AES, GCM, ChaCha20, Poly1305, ChaChaPoly, CTR_DRBG,
  entropy, ECP, RSA, bignum and base64; parsing of `cacert.pem`; TLS 1.3 and TLS 1.2 handshakes
  with certificate verification against public servers, and a wrong host name refused.

## Mozilla root certificates (cacert.pem)
- Source: https://curl.se/ca/cacert.pem ("Certificate data from Mozilla as of: Thu Dec 3
  04:12:02 2026 GMT", 113 certificates).
- SHA-256: `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`
- Verified: matches https://curl.se/ca/cacert.pem.sha256.
- `LICENSE-MPL-2.0.txt`: the MPL 2.0 text from https://www.mozilla.org/media/MPL/2.0/index.txt.
- With this Mbed TLS configuration 109 of the 113 roots load: 3 roots self-signed with SHA-1
  (Certum Trusted Network CA, TWCA Root Certification Authority, ACCVRAIZ1) and 1 with a P-521
  key (e-Szigno TLS Root CA 2023) are skipped; `mbedtls_x509_crt_parse` returns their number (4),
  which is not an error.
