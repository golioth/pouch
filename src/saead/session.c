/*
 * Copyright (c) 2025 Golioth, Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "session.h"

#include "../block.h"
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <errno.h>
#include <mbedtls/base64.h>
#include <pouch/port.h>
#include <psa/crypto.h>

POUCH_LOG_REGISTER(saead_session, CONFIG_POUCH_COMMON_LOG_LEVEL);

/**
 * String length required to base64 encode a buffer of a given length, excluding the 0 terminator.
 */
#define BASE64_STRLEN(buflen) (4 * DIV_ROUND_UP(buflen, 3))

#define NONCE_LEN 12
#define INFO_MAX_LEN (12 + BASE64_STRLEN(SESSION_ID_LEN) + 1)
#define SAEAD_KEY_SIZE(alg) ((alg) == PSA_ALG_CHACHA20_POLY1305 ? 32 : 16)

#define SESSION_KEY_TYPE(alg) \
    ((alg) == PSA_ALG_CHACHA20_POLY1305 ? PSA_KEY_TYPE_CHACHA20 : PSA_KEY_TYPE_AES)

void session_end(struct session *session)
{
    if (!pouch_atomic_test_and_clear_bit(session->flags, SAEAD_SESSION_ACTIVE))
    {
        return;
    }

    (void) psa_destroy_key(session->key);
    session->key = PSA_KEY_ID_NULL;
}

int session_id_generate(struct session_id *id)
{
    psa_status_t status;

    id->initiator = POUCH_ROLE_DEVICE;

    if (id->type == SESSION_ID_TYPE_RANDOM)
    {
        status = psa_generate_random(id->value.random, sizeof(id->value.random));
        if (status != PSA_SUCCESS)
        {
            POUCH_LOG_ERR("Failed to generate session ID: %d", (int) status);
            return -EIO;
        }

        return 0;
    }

    status = psa_generate_random(id->value.sequential.tag, sizeof(id->value.sequential.tag));
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Failed to generate session ID tag: %d", (int) status);
        return -EIO;
    }

    id->value.sequential.seqnum++;

    return 0;
}

static ssize_t session_key_info_build(const struct session_id *id,
                                      psa_algorithm_t algorithm,
                                      uint8_t max_block_size_log,
                                      char *buf)
{
    char session_id[BASE64_STRLEN(SESSION_ID_LEN) + 1];
    size_t id_len = 0;

    int err = mbedtls_base64_encode((unsigned char *) session_id,
                                    sizeof(session_id),
                                    &id_len,
                                    (const void *) &id->value,
                                    sizeof(id->value));
    if (err)
    {
        return -EIO;
    }

    session_id[id_len] = '\0';

    return sprintf(buf,
                   "E0:%c:%s:C%c%c:%02X",
                   id->initiator == POUCH_ROLE_DEVICE ? 'D' : 'S',
                   session_id,
                   algorithm == PSA_ALG_CHACHA20_POLY1305 ? 'C' : 'A',
                   id->type == SESSION_ID_TYPE_SEQUENTIAL ? 'S' : 'R',
                   max_block_size_log);
}

psa_key_id_t session_key_generate(const struct session_id *id,
                                  psa_algorithm_t algorithm,
                                  uint8_t max_block_size_log,
                                  psa_key_id_t private_key,
                                  const struct pubkey *pubkey,
                                  psa_key_usage_t usage)
{
    psa_key_derivation_operation_t operation = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_key_attributes_t key_attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t key = PSA_KEY_ID_NULL;
    psa_status_t status;

    if (pubkey->len == 0)
    {
        POUCH_LOG_ERR("Missing server key");
        return PSA_KEY_ID_NULL;
    }

    // ECDH + HKDF with SHA-256:
    status = psa_key_derivation_setup(
        &operation,
        PSA_ALG_KEY_AGREEMENT(PSA_ALG_ECDH, PSA_ALG_HKDF(PSA_ALG_SHA_256)));
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Couldn't set up key derivation: %d", (int) status);
        goto exit;
    }

    // Perform the ECDH key agreement, and feed the shared secret directly into the HKDF:
    status = psa_key_derivation_key_agreement(&operation,
                                              PSA_KEY_DERIVATION_INPUT_SECRET,
                                              private_key,
                                              pubkey->data,
                                              pubkey->len);
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Failed key agreement: %d", (int) status);
        goto exit;
    }

    uint8_t info[INFO_MAX_LEN];
    ssize_t info_len = session_key_info_build(id, algorithm, max_block_size_log, (char *) info);
    if (info_len < 0)
    {
        POUCH_LOG_ERR("Failed session key build: %zd", info_len);
        goto exit;
    }

    status =
        psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_INFO, info, info_len);
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Failed info input: %d", (int) status);
        goto exit;
    }

    psa_set_key_lifetime(&key_attributes, PSA_KEY_LIFETIME_VOLATILE);
    psa_set_key_type(&key_attributes, SESSION_KEY_TYPE(algorithm));
    psa_set_key_bits(&key_attributes, SAEAD_KEY_SIZE(algorithm) * 8);
    psa_set_key_algorithm(&key_attributes, algorithm);
    psa_set_key_usage_flags(&key_attributes, usage);

    status = psa_key_derivation_output_key(&key_attributes, &operation, &key);
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Failed key derivation: %d", (int) status);
        goto exit;
    }

exit:
    // Release the derivation context. Does not invalidate the key.
    (void) psa_key_derivation_abort(&operation);
    return key;
}

int session_pouch_start(struct session *session, pouch_id_t pouch_id)
{
    if (!pouch_atomic_test_bit(session->flags, SAEAD_SESSION_ACTIVE))
    {
        return -EBUSY;
    }

    session->pouch.id = pouch_id;
    session->pouch.block_index = 0;

    pouch_atomic_set_bit(session->flags, SAEAD_SESSION_POUCH_OPEN);

    return 0;
}

static void nonce_generate(const struct session *session,
                           enum pouch_role sender,
                           uint8_t nonce[NONCE_LEN])
{
    pouch_put_be16(session->pouch.id, &nonce[0]);
    pouch_put_be16(session->pouch.block_index, &nonce[2]);
    nonce[4] = sender;
    memset(&nonce[5], 0, NONCE_LEN - 5);
}

static bool pouch_is_open(const struct session *session)
{
    if (!pouch_atomic_test_bit(session->flags, SAEAD_SESSION_ACTIVE))
    {
        POUCH_LOG_ERR("Not in a session");
        return false;
    }

    if (!pouch_atomic_test_bit(session->flags, SAEAD_SESSION_POUCH_OPEN))
    {
        POUCH_LOG_ERR("Pouch has been closed");
        return false;
    }

    return true;
}

struct pouch_buf *session_encrypt_block(struct session *session, struct pouch_buf *block)
{
    if (!pouch_is_open(session))
    {
        return NULL;
    }

    struct pouch_buf *encrypted = buf_alloc(MAX_CIPHERTEXT_BLOCK_SIZE);
    if (encrypted == NULL)
    {
        POUCH_LOG_ERR("Couldn't allocate encrypted block");
        return NULL;
    }

    uint8_t nonce[NONCE_LEN];
    nonce_generate(session, POUCH_ROLE_DEVICE, nonce);

    POUCH_LOG_DBG("Session key: %d", (int) session->key);

    struct pouch_bufview plaintext;
    pouch_bufview_init(&plaintext, block);

    uint16_t plaintext_len;
    int err = pouch_bufview_read_be16(&plaintext, &plaintext_len);
    if (err)
    {
        POUCH_LOG_ERR("Failed to read plaintext length: %d", err);
        buf_free(encrypted);
        return NULL;
    }

    if (plaintext_len != pouch_bufview_available(&plaintext))
    {
        POUCH_LOG_ERR("Invalid plaintext length: %u", (unsigned int) plaintext_len);
        buf_free(encrypted);
        return NULL;
    }

    size_t encrypted_len = plaintext_len + AUTH_TAG_LEN;
    block_size_write(encrypted, encrypted_len);
    uint8_t *ciphertext = buf_claim(encrypted, encrypted_len);
    size_t ciphertext_len;

    psa_status_t status =
        psa_aead_encrypt(session->key,
                         session->algorithm,
                         nonce,
                         sizeof(nonce),
                         session->pouch.ad,
                         session->pouch.block_index > 0 ? sizeof(session->pouch.ad) : 0,
                         pouch_bufview_read(&plaintext, plaintext_len),
                         plaintext_len,
                         ciphertext,
                         encrypted_len,
                         &ciphertext_len);
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Couldn't encrypt: %d", (int) status);
        buf_free(encrypted);
        return NULL;
    }

    if (ciphertext_len != encrypted_len)
    {
        POUCH_LOG_ERR("Unexpected length");
        buf_free(encrypted);
        return NULL;
    }

    if (session->pouch.block_index == UINT16_MAX)
    {
        // This pouch is now full, and we shouldn't accept any more blocks for it.
        pouch_atomic_clear_bit(session->flags, SAEAD_SESSION_POUCH_OPEN);
        return encrypted;
    }

    // prepare for the next block:
    memcpy(&session->pouch.ad, &ciphertext[plaintext_len], AUTH_TAG_LEN);
    session->pouch.block_index++;

    return encrypted;
}

struct pouch_buf *session_block_buf_alloc(void)
{
    return buf_alloc(MAX_PLAINTEXT_BLOCK_SIZE);
}

int session_decrypt_block(struct session *session,
                          const struct pouch_buf *block,
                          struct pouch_buf *decrypted)
{
    if (!pouch_is_open(session))
    {
        return -ENOLINK;
    }

    uint8_t nonce[NONCE_LEN];
    nonce_generate(session, POUCH_ROLE_SERVER, nonce);

    struct pouch_bufview ciphertext;
    pouch_bufview_init(&ciphertext, block);

    uint16_t ciphertext_len;
    int err = pouch_bufview_read_be16(&ciphertext, &ciphertext_len);
    if (err)
    {
        POUCH_LOG_ERR("Failed to read ciphertext length: %d", err);
        return err;
    }

    if (ciphertext_len <= AUTH_TAG_LEN || ciphertext_len != pouch_bufview_available(&ciphertext))
    {
        POUCH_LOG_ERR("Invalid ciphertext length: %u", (unsigned int) ciphertext_len);
        return -EINVAL;
    }

    size_t payload_len = ciphertext_len - AUTH_TAG_LEN;

    block_size_write(decrypted, payload_len);

    size_t plaintext_len;

    psa_status_t status =
        psa_aead_decrypt(session->key,
                         session->algorithm,
                         nonce,
                         sizeof(nonce),
                         session->pouch.ad,
                         session->pouch.block_index > 0 ? sizeof(session->pouch.ad) : 0,
                         pouch_bufview_read(&ciphertext, payload_len),
                         ciphertext_len,
                         buf_claim(decrypted, payload_len),
                         payload_len,
                         &plaintext_len);
    if (status != PSA_SUCCESS)
    {
        POUCH_LOG_ERR("Failed decryption: %d", (int) status);
        return status;
    }

    if (plaintext_len != payload_len)
    {
        POUCH_LOG_ERR("Unexpected length");
        return -EINVAL;
    }

    if (session->pouch.block_index == UINT16_MAX)
    {
        // This pouch is now full, and we can't add any more blocks to it.
        pouch_atomic_clear_bit(session->flags, SAEAD_SESSION_POUCH_OPEN);
        return 0;
    }

    // prepare for the next block:
    pouch_bufview_memcpy(&ciphertext, &session->pouch.ad, AUTH_TAG_LEN);
    session->pouch.block_index++;

    pouch_atomic_set_bit(session->flags, SAEAD_SESSION_VALID);

    return 0;
}

int session_match(const struct session *session,
                  const struct session_id *id,
                  uint8_t max_block_size_log,
                  psa_algorithm_t algorithm)
{
    if (!pouch_atomic_test_bit(session->flags, SAEAD_SESSION_VALID))
    {
        // session ID and parameters are unset.
        return 0;
    }

    if (!session_id_is_equal(id, &session->id))
    {
        // not the same session
        return 0;
    }

    if (max_block_size_log != session->max_block_size_log || session->algorithm != algorithm)
    {
        // parameters have changed.
        return -EINVAL;
    }

    // everything matches
    return 1;
}
