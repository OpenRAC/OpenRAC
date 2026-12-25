/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game thread's nonblocking TCP stream for an OpenRAC service. A stream owns its socket and
 * TLS state. No packet framing or login data belongs here. */
#ifndef OPENRAC_TRANSPORT_H
#define OPENRAC_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One stream, used by one game thread until close. */
typedef struct openrac_transport openrac_transport;

/* One single-use session ticket in memory for this link's next connection. */
typedef struct openrac_ticket openrac_ticket;

/* Establishes TCP within timeout_ms per address. Only an exact private endpoint in plain_server
 * permits clear text. The caller owns ticket, initially NULL, until close. TLS progresses on reads
 * and writes. Returns NULL on failure. */
openrac_transport* openrac_transport_connect(
    const char* host,
    const char* port,
    int timeout_ms,
    const char* plain_server,
    openrac_ticket** ticket
);

/* Require this SHA-256 SPKI fingerprint before any application data or new pin. */
void openrac_transport_expect_key(openrac_transport* stream, const char* key);

/* SHA-256 of the entire authenticated leaf certificate, or NULL on a plain link. */
const char* openrac_transport_certificate(const openrac_transport* stream);

/* The authenticated peer's TLS public key fingerprint, or NULL without TLS. */
const char* openrac_transport_peer_key(const openrac_transport* stream);

/* Writes the SHA-256 of `size` bytes at `data` as 64 lowercase hex digits and a zero. Returns 0 when
 * it cannot be computed. */
int openrac_transport_hash(const void* data, size_t size, char out[65]);

/* Erases a link's saved ticket and clears its slot. */
void openrac_transport_forget(openrac_ticket** ticket);

/* Reads up to size bytes. Returns a byte count, -1 to retry or 0 to close. */
int openrac_transport_read(openrac_transport* stream, uint8_t* data, size_t size);

/* Sends one tick. Returns the accepted prefix length, -1 to retry or 0 to close.
 * Keep the unsent prefix intact for the next call. More bytes may follow it. */
int openrac_transport_write(openrac_transport* stream, const uint8_t* data, size_t size);

/* A terminal error for the player, or NULL on an ordinary disconnect. */
const char* openrac_transport_error(const openrac_transport* stream);

/* True only after TLS authentication. A legacy TCP link can play as a guest. */
int openrac_transport_secure(const openrac_transport* stream);

/* Numeric peer of the authenticated stream. UDP must follow the selected address even
 * when a hostname has several answers, or changes after login. */
typedef struct openrac_peer {
    uint8_t ip[16];
    int ipv6;
    uint32_t scope;
} openrac_peer;

int openrac_transport_peer(const openrac_transport* stream, openrac_peer* peer);

/* Returns the negotiated protocol once the peer is authenticated, otherwise NULL. */
const char* openrac_transport_protocol(const openrac_transport* stream);

/* Releases the socket and TLS state, including a handshake still in progress. */
void openrac_transport_close(openrac_transport* stream);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_TRANSPORT_H */
