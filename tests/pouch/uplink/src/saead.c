/*
 * Copyright (c) 2026 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <psa/crypto.h>

#include <pouch/pouch.h>
#include <pouch/transport/certificate.h>
#include <pouch/uplink.h>

#include "mocks/transport.h"
#include "utils.h"

static const uint8_t device_certificate[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBgjCCASmgAwIBAgIUQNXz9qm6myJhWCdYCITecBW9EBgwCgYIKoZIzj0EAwIw\n"
    "FjEUMBIGA1UEAwwLdGVzdC1kZXZpY2UwIBcNMjYwNDI3MDk0OTAxWhgPMjA1MzA5\n"
    "MTIwOTQ5MDFaMBYxFDASBgNVBAMMC3Rlc3QtZGV2aWNlMFkwEwYHKoZIzj0CAQYI\n"
    "KoZIzj0DAQcDQgAEwMqSusKDP8LaveJ+VzoQcjZR1iRd2fYXGT2YZTsUDUt/EA4D\n"
    "7ko1zfF/Zxvnn6m6zwR7MyPI22aIkjTZDlkuQ6NTMFEwHQYDVR0OBBYEFOypnG6+\n"
    "ocTukHi0ZPs6INJRaUgSMB8GA1UdIwQYMBaAFOypnG6+ocTukHi0ZPs6INJRaUgS\n"
    "MA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZIzj0EAwIDRwAwRAIga9xl5E5lQEkQjemQ\n"
    "Rfx7WEEL/aG8l126eX2w6UrK0dcCICKJ/gI6fZoSXVi4OqPMrECpc1YNPMmYU0kx\n"
    "VGrSmm3S\n"
    "-----END CERTIFICATE-----\n";

static const uint8_t server_certificate[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBgzCCASmgAwIBAgIURxDkm0plS4VLqXRo7DA8JHJtlr4wCgYIKoZIzj0EAwIw\n"
    "FjEUMBIGA1UEAwwLdGVzdC1zZXJ2ZXIwIBcNMjYwNDI3MDk0NDMwWhgPMjA1MzA5\n"
    "MTIwOTQ0MzBaMBYxFDASBgNVBAMMC3Rlc3Qtc2VydmVyMFkwEwYHKoZIzj0CAQYI\n"
    "KoZIzj0DAQcDQgAEwMqSusKDP8LaveJ+VzoQcjZR1iRd2fYXGT2YZTsUDUt/EA4D\n"
    "7ko1zfF/Zxvnn6m6zwR7MyPI22aIkjTZDlkuQ6NTMFEwHQYDVR0OBBYEFOypnG6+\n"
    "ocTukHi0ZPs6INJRaUgSMB8GA1UdIwQYMBaAFOypnG6+ocTukHi0ZPs6INJRaUgS\n"
    "MA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZIzj0EAwIDSAAwRQIhAKeaD9+gifLVH3VD\n"
    "6I2MgNOKktAHsmBLOxjNWEVthb5PAiBAHsQBkZpT9XqHyUFhO2/rF67smUcvqYOe\n"
    "ud6sz776vQ==\n"
    "-----END CERTIFICATE-----\n";

static const uint8_t device_private_key[] = {
    0xc5, 0x69, 0xed, 0xcb, 0x40, 0x0d, 0xa2, 0xe5, 0x88, 0x7d, 0xcb, 0xa1, 0x1f, 0x3a, 0x81, 0x72,
    0xb4, 0xb8, 0xc6, 0x63, 0x90, 0x68, 0xd6, 0x41, 0xbf, 0x01, 0xbd, 0x7f, 0x48, 0x4b, 0xcd, 0x20,
};

static void *suite_setup(void)
{
    psa_status_t status = psa_crypto_init();
    zassert_equal(status, PSA_SUCCESS, "psa_crypto_init failed: %d", (int) status);

    psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attrs, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attrs, 256);
    psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_DERIVE);
    psa_set_key_algorithm(&attrs, PSA_ALG_ECDH);

    psa_key_id_t private_key = PSA_KEY_ID_NULL;
    status = psa_import_key(&attrs, device_private_key, sizeof(device_private_key), &private_key);
    psa_reset_key_attributes(&attrs);
    zassert_equal(status, PSA_SUCCESS, "private key import failed: %d", (int) status);

    const struct pouch_cert server_cert = POUCH_CERTIFICATE(server_certificate);
    zassert_ok(pouch_server_certificate_set(&server_cert), "setting server certificate failed");

    const struct pouch_config config = {
        .certificate = POUCH_CERTIFICATE(device_certificate),
        .private_key = private_key,
    };
    zassert_ok(pouch_init(&config), "pouch_init failed");

    return NULL;
}

ZTEST_SUITE(uplink_saead, NULL, suite_setup, NULL, transport_reset, NULL);

ZTEST(uplink_saead, test_stream_multiblock_default_pool)
{
    transport_session_start();

    struct pouch_stream *stream =
        pouch_uplink_stream_open("test/path", POUCH_CONTENT_TYPE_OCTET_STREAM, POUCH_NO_WAIT);
    zassert_not_null(stream, "Failed to open stream");

    uint8_t data[CONFIG_POUCH_BLOCK_SIZE + 50];
    memset(data, 0xa5, sizeof(data));

    size_t written = pouch_stream_write(stream, data, sizeof(data), POUCH_NO_WAIT);
    int close_err = pouch_stream_close(stream, POUCH_NO_WAIT);

    // Let the real SAEAD processing run:
    k_sleep(K_MSEC(10));

    uint8_t buf[2 * CONFIG_POUCH_BLOCK_SIZE + 200];
    size_t len = sizeof(buf);
    enum pouch_result result = transport_pull_data(buf, &len);

    zassert_equal(written, sizeof(data), "Unexpected write length %d", written);
    zassert_ok(close_err, "Failed to close stream: %d", close_err);
    zassert_equal(result, POUCH_NO_MORE_DATA, "Unexpected result %d", result);
    zassert_true(len > 0, "Expected encrypted uplink data");
    uint8_t *block = skip_pouch_header(buf, &len);
    /* The expected data size is:
     * block overhead x2:
     *   block size: 2 bytes
     *   block ID: 1 byte
     *   auth tag (CONFIG_POUCH_AUTH_TAG_LEN): 16 bytes
     * stream entry header:
     *   content type: 2 bytes
     *   path length: 1 byte
     *   path ("test/path"): 9 bytes
     * payload: CONFIG_BLOCK_SIZE + 50 = 562 bytes
     * Total: 2 * (2 + 1 + CONFIG_POUCH_AUTH_TAG_LEN) + 2 + 1 + 9 + CONFIG_BLOCK_SIZE + 50
     * = 612 bytes
     */
    size_t stream_header_size = 2 + 1 + strlen("test/path");
    size_t expected_pouch_size =
        stream_header_size + sizeof(data) + 2 * (2 + 1 + CONFIG_POUCH_AUTH_TAG_LEN);

    zassert_equal(len,
                  expected_pouch_size,
                  "Buffer doesn't match block data sizes: %d != %d",
                  len,
                  expected_pouch_size);
    uint16_t block1_len = sys_get_be16(block);
    zassert_equal(block1_len,
                  1 + CONFIG_POUCH_BLOCK_SIZE
                      + CONFIG_POUCH_AUTH_TAG_LEN,  // stream ID + data + auth tag
                  "Unexpected block size for first stream block: %d",
                  block1_len);
    // the second block:
    block += 2 + block1_len;  // block len does not include itself
    uint16_t block2_len = sys_get_be16(block);
    zassert_equal(block2_len,
                  1 + sizeof(data) - (CONFIG_POUCH_BLOCK_SIZE - stream_header_size)
                      + CONFIG_POUCH_AUTH_TAG_LEN,
                  "Unexpected block size for second stream block: %d",
                  block2_len);
}
