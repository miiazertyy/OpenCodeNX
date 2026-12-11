/* OpenCodeNX: what node's tls reads of a handshake that Mbed TLS keeps to
 * itself (src/core/nxsh_tls.cpp): whether it resumed a session, the group of
 * its key exchange, and the alert a peer sent. Not part of Mbed TLS. */

#include "common.h"

#if defined(MBEDTLS_SSL_TLS_C)

#include "ssl_misc.h"

/* 1: this handshake resumes a session (a TLS 1.2 session id or ticket, a
 * TLS 1.3 PSK), 0: it does not, -1: no handshake is going on. */
int oc_tls_hs_resumed(mbedtls_ssl_context *ssl)
{
    mbedtls_ssl_handshake_params *hs = ssl->handshake;
    if (hs == NULL) {
        return -1;
    }
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
    if (ssl->tls_version == MBEDTLS_SSL_VERSION_TLS1_3) {
        return mbedtls_ssl_tls13_key_exchange_mode_with_psk(ssl) ? 1 : 0;
    }
#endif
    return hs->resume ? 1 : 0;
}

/* The TLS group id of the key exchange (x25519 is 29), 0 for none yet. */
int oc_tls_hs_group(mbedtls_ssl_context *ssl)
{
    mbedtls_ssl_handshake_params *hs = ssl->handshake;
    if (hs == NULL) {
        return 0;
    }
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
    if (ssl->tls_version == MBEDTLS_SSL_VERSION_TLS1_3) {
        return hs->offered_group_id;
    }
#endif
#if defined(MBEDTLS_ECDH_C) && !defined(MBEDTLS_USE_PSA_CRYPTO)
#if defined(MBEDTLS_ECDH_LEGACY_CONTEXT)
    if (hs->ecdh_ctx.grp.id != MBEDTLS_ECP_DP_NONE) {
        return mbedtls_ssl_get_tls_id_from_ecp_group_id(hs->ecdh_ctx.grp.id);
    }
#else
    if (hs->ecdh_ctx.grp_id != MBEDTLS_ECP_DP_NONE) {
        return mbedtls_ssl_get_tls_id_from_ecp_group_id(hs->ecdh_ctx.grp_id);
    }
#endif
#endif
    return 0;
}

/* The description of the alert record just read (after
 * MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE), or -1. */
int oc_tls_last_alert(mbedtls_ssl_context *ssl)
{
    if (ssl->in_msg == NULL || ssl->in_msgtype != MBEDTLS_SSL_MSG_ALERT || ssl->in_msglen < 2) {
        return -1;
    }
    return ssl->in_msg[1];
}

/* The alert Mbed TLS sent or is about to send for its own failure, or -1. */
int oc_tls_sent_alert(mbedtls_ssl_context *ssl)
{
    return ssl->alert_type ? ssl->alert_type : -1;
}

/* Whether a message after the handshake (a TLS 1.3 NewSessionTicket) has
 * been noted and waits for the next read to take it in. */
int oc_tls_post_hs_pending(mbedtls_ssl_context *ssl)
{
    return ssl->state > MBEDTLS_SSL_HANDSHAKE_OVER;
}

/* The verify_data of the last Finished message sent (peer 0) or received
 * (peer 1): its length, 0 before there is one. */
size_t oc_tls_finished(mbedtls_ssl_context *ssl, int peer, const unsigned char **data)
{
    peer = peer ? 1 : 0;
    *data = ssl->oc_finished[peer];
    return ssl->oc_finished_len[peer];
}

/* The protocol version of a session (0x0303 TLS 1.2, 0x0304 TLS 1.3). */
int oc_tls_session_version(const mbedtls_ssl_session *s)
{
    return (int) s->tls_version;
}

#endif /* MBEDTLS_SSL_TLS_C */
