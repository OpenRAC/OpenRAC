/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The OpenRAC TCP stream. Only connecting the socket waits. The game thread drives the TLS
 * handshake and application I/O from its normal pump, including partial writes under pressure. */
#include "openrac/transport.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>

/* Winsock 2 must precede windows.h so it omits its legacy sockets header. */
#include <windows.h>
typedef SOCKET socket_handle;
#define INVALID_FD INVALID_SOCKET
#define close_socket closesocket
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_handle;
#define INVALID_FD (-1)
#define close_socket close
#endif

#include "openrac/pins.h"
#include "openrac_ca.h"

#include <mbedtls/net_sockets.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <psa/crypto.h>

/* Match the listener's deadline, including peers that never answer. */
#define HANDSHAKE_MS 5000
/* A DNS name or literal, optional IPv6 brackets, colon and decimal port. */
#define ENDPOINT_SIZE 264
/* One SHA-256 digest in hexadecimal with a terminator. */
#define HASH_SIZE 65

/* A reconnect may offer this session only to the original host and port. */
struct openrac_ticket {
    char endpoint[ENDPOINT_SIZE]; /* The same key used for the certificate pin. */
    mbedtls_ssl_session session;  /* Never serialized or written to disk. */
};

/* Each connection owns the memory that mbedTLS may still reference on retry. */
struct openrac_transport {
    socket_handle fd;                             /* Nonblocking for the whole session. */
    int plain;                                    /* Only by explicit endpoint configuration. */
    int ready;                                    /* No login data before authentication. */
    int self_signed;                              /* Pin after CertificateVerify and Finished. */
    int64_t deadline;                             /* Monotonic milliseconds. */
    char endpoint[ENDPOINT_SIZE];                 /* Normalized host and port, never resolved IP. */
    char certificate[HASH_SIZE];
    char expected[HASH_SIZE], peer[HASH_SIZE];    /* SHA-256 of the leaf SubjectPublicKeyInfo. */
    const char* error;                            /* Static text for the player. */
    openrac_ticket** ticket;                      /* The owning link outlives this connection. */
    mbedtls_ssl_config config;                    /* TLS 1.3 only. */
    mbedtls_ssl_context ssl;                      /* Handshake and record state. */
    mbedtls_x509_crt roots;                       /* Pinned Mozilla bundle. */
    uint8_t pending[MBEDTLS_SSL_OUT_CONTENT_LEN]; /* Stable across WANT_WRITE. */
    size_t pending_size;                          /* Prefix still owned by the caller. */
};

/* Wall clock changes must not extend a handshake. */
static int64_t now_ms(void) {
#ifdef _WIN32
    return (int64_t)GetTickCount64();
#else
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
}

/* A signal or an empty socket buffer lets the pump yield until the next frame. */
static int would_block(void) {
#ifdef _WIN32
    return WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAEINTR;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

/* Waits only for the TCP connect. Windows reports refusals in the exception set. */
static int connect_address(socket_handle fd, const struct addrinfo* addr, int timeout_ms) {
    const int one = 1;
#ifdef _WIN32
    u_long nonblocking = 1;

    /* The game must never block on a read or write. */
    if (ioctlsocket(fd, FIONBIO, &nonblocking) != 0) {
        return 0;
    }
#else
    /* select cannot represent descriptors past its bitmap. */
    if (fd >= FD_SETSIZE || fcntl(fd, F_SETFL, O_NONBLOCK) != 0) {
        return 0;
    }
#ifdef SO_NOSIGPIPE
    /* macOS otherwise terminates the game on a write after disconnect. */
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one) != 0) {
        return 0;
    }
#endif
#endif

    /* A short tick must not wait for acknowledgement of the preceding tick. */
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one) != 0) {
        return 0;
    }

    /* A local connection can finish immediately. */
    if (connect(fd, addr->ai_addr, (int)addr->ai_addrlen) == 0) {
        return 1;
    }

#ifdef _WIN32
    const int pending = WSAGetLastError() == WSAEWOULDBLOCK;
#else
    const int pending = errno == EINPROGRESS;
#endif
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_SET(fd, &writable);
    FD_ZERO(&failed);
    FD_SET(fd, &failed);
    struct timeval timeout = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    int error = -1;
    socklen_t length = sizeof error;

    return pending && select((int)fd + 1, NULL, &writable, &failed, &timeout) > 0
           && FD_ISSET(fd, &writable)
           && getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&error, &length) == 0 && error == 0;
}

/* Tries each returned address with the same timeout as the original server link. */
static socket_handle dial(const char* host, const char* port, int timeout_ms) {
    struct addrinfo hints = {0};
    struct addrinfo* found = NULL;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV;

    /* An unresolved name leaves the link closed. */
    if (getaddrinfo(host, port, &hints, &found) != 0) {
        return INVALID_FD;
    }

    socket_handle fd = INVALID_FD;

    /* A name can have both IPv4 and IPv6 addresses. */
    for (const struct addrinfo* at = found; at != NULL; at = at->ai_next) {
        fd = socket(at->ai_family, at->ai_socktype, at->ai_protocol);

        /* This system may lack one address family. */
        if (fd == INVALID_FD) {
            continue;
        }

        /* Keep the first connected socket. */
        if (connect_address(fd, at, timeout_ms)) {
            break;
        }

        close_socket(fd);
        fd = INVALID_FD;
    }

    freeaddrinfo(found);
    return fd;
}

/* Socket callbacks use the native handle width, including 64-bit Winsock. */
static int socket_send(void* context, const unsigned char* data, size_t size) {
    openrac_transport* stream = context;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    const int n = (int)send(stream->fd, (const char*)data, (int)size, flags);

    /* A full kernel queue keeps the record pending. */
    if (n < 0) {
        return would_block() ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    }

    return n;
}

/* Returns EOF unchanged so mbedTLS sees the end of the stream. */
static int socket_receive(void* context, unsigned char* data, size_t size) {
    openrac_transport* stream = context;
    const int n = (int)recv(stream->fd, (char*)data, (int)size, 0);

    /* A read without data must leave the TLS decoder ready to resume. */
    if (n < 0) {
        return would_block() ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    }

    return n;
}

/* Both clients use SHA-256 over the same endpoint text and certificate DER. */
static int hash_hex(const uint8_t* data, size_t size, char out[HASH_SIZE]) {
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[32];

    /* A missing digest cannot stand in for a trusted identity. */
    if (mbedtls_sha256(data, size, digest, 0) != 0) {
        return 0;
    }

    for (size_t i = 0; i < sizeof digest; i++) {
        out[2 * i] = hex[digest[i] >> 4];
        out[2 * i + 1] = hex[digest[i] & 15];
    }

    out[HASH_SIZE - 1] = 0;
    return 1;
}

/* Checks the self-signature as well as the issuer, before allowing a private host's first pin. */
static int self_signed_leaf(mbedtls_x509_crt* cert) {
    /* A missing intermediate or untrusted private CA is not a self-signed leaf. */
    if (cert->issuer_raw.len != cert->subject_raw.len
        || memcmp(cert->issuer_raw.p, cert->subject_raw.p, cert->issuer_raw.len) != 0) {
        return 0;
    }

    const mbedtls_md_type_t type = cert->MBEDTLS_PRIVATE(sig_md);
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(type);
    const mbedtls_x509_buf sig = cert->MBEDTLS_PRIVATE(sig);
    unsigned char digest[MBEDTLS_MD_MAX_SIZE];

    return md != NULL && mbedtls_md(md, cert->tbs.p, cert->tbs.len, digest) == 0
           && mbedtls_pk_verify_ext(
                  cert->MBEDTLS_PRIVATE(sig_pk),
                  cert->MBEDTLS_PRIVATE(sig_opts),
                  &cert->pk,
                  type,
                  digest,
                  mbedtls_md_get_size(md),
                  sig.p,
                  sig.len
              ) == 0;
}

/* Only a private endpoint installs this callback. Expiry, usage and algorithm checks still apply. */
static int private_verify(void* context, mbedtls_x509_crt* cert, int depth, uint32_t* flags) {
    openrac_transport* stream = context;
    const uint32_t allowed = MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_CN_MISMATCH;

    /* A server without DNS may name itself differently from its LAN address. */
    if (depth == 0 && (*flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) && !(*flags & ~allowed)
        && self_signed_leaf(cert)) {
        stream->self_signed = 1;
        *flags = 0;
    }

    return 0;
}

/* The TLS 1.3 stack and its random callback share PSA's system-seeded generator. */
static int random_bytes(void* unused, unsigned char* data, size_t size) {
    (void)unused;
    return psa_generate_random(data, size) == PSA_SUCCESS ? 0 : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

void openrac_transport_forget(openrac_ticket** ticket) {
    /* The server may never have issued a ticket. */
    if (*ticket) {
        mbedtls_ssl_session_free(&(*ticket)->session);
        free(*ticket);
        *ticket = NULL;
    }
}

/* Save only the first ticket for the next reconnect. A failed export just costs a full handshake. */
static void save_ticket(openrac_transport* stream) {
    /* Tickets can arrive more than once on a connection. */
    if (*stream->ticket) {
        return;
    }

    openrac_ticket* ticket = calloc(1, sizeof *ticket);

    /* Session resumption is optional. */
    if (ticket) {
        mbedtls_ssl_session_init(&ticket->session);
        memcpy(ticket->endpoint, stream->endpoint, sizeof ticket->endpoint);
        *stream->ticket = ticket;

        /* Never offer an incomplete session. */
        if (mbedtls_ssl_get_session(&stream->ssl, &ticket->session) != 0) {
            openrac_transport_forget(stream->ticket);
        }
    }
}

/* Loads the same embedded roots on all platforms, without relying on the working directory. */
static int setup_tls(openrac_transport* stream, const char* host, int official) {
    mbedtls_ssl_config* config = &stream->config;

    /* A partially parsed bundle may contain unsupported root algorithms. */
    if (psa_crypto_init() != PSA_SUCCESS
        || mbedtls_x509_crt_parse(&stream->roots, openrac_ca, sizeof openrac_ca) < 0
        || mbedtls_ssl_config_defaults(
               config,
               MBEDTLS_SSL_IS_CLIENT,
               MBEDTLS_SSL_TRANSPORT_STREAM,
               MBEDTLS_SSL_PRESET_DEFAULT
           ) != 0) {
        return 0;
    }

    mbedtls_ssl_conf_min_tls_version(config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_key_exchange_modes(
        config, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ALL
    );
    mbedtls_ssl_conf_tls13_enable_signal_new_session_tickets(
        config, MBEDTLS_SSL_TLS1_3_SIGNAL_NEW_SESSION_TICKETS_ENABLED
    );
    mbedtls_ssl_conf_rng(config, random_bytes, NULL);
    mbedtls_ssl_conf_ca_chain(config, &stream->roots, NULL);
    mbedtls_ssl_conf_authmode(config, MBEDTLS_SSL_VERIFY_REQUIRED);

    /* Official names always require a public chain and a matching hostname. */
    if (!official) {
        mbedtls_ssl_conf_verify(config, private_verify, stream);
    }

    /* The hostname controls certificate checks as well as SNI. */
    if (mbedtls_ssl_setup(&stream->ssl, config) != 0
        || mbedtls_ssl_set_hostname(&stream->ssl, host) != 0) {
        return 0;
    }

    mbedtls_ssl_set_bio(&stream->ssl, stream, socket_send, socket_receive, NULL);
    stream->deadline = now_ms() + HANDSHAKE_MS;
    const openrac_ticket* saved = *stream->ticket;

    /* Mbed TLS copies the session and performs a full handshake if the server declines it. */
    return !saved || strcmp(saved->endpoint, stream->endpoint) != 0
           || mbedtls_ssl_set_session(&stream->ssl, &saved->session) == 0;
}

/* DNS names are case insensitive and an absolute name can end in a dot. */
static int normalize_host(char* out, const char* host) {
    size_t n = strlen(host);

    /* A truncated host would key trust to a different server. */
    if (n == 0 || n > 254 || (n == 254 && host[n - 1] != '.')) {
        return 0;
    }

    /* Ignore the root label for SNI and the official domain check. */
    if (host[n - 1] == '.') {
        n--;
    }

    for (size_t i = 0; i < n; i++) {
        const char c = host[i];

        /* DNS case folding is independent of the player's locale. */
        out[i] = c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
    }

    out[n] = 0;
    return n > 0;
}

/* Match the whole domain label, including regional servers under openrac.dev. */
static int official_host(const char* host) {
    const char suffix[] = ".openrac.dev";
    const size_t n = strlen(host);
    return strcmp(host, suffix + 1) == 0
           || (n >= sizeof suffix && strcmp(host + n - (sizeof suffix - 1), suffix) == 0);
}

openrac_transport* openrac_transport_connect(
    const char* host,
    const char* port,
    int timeout_ms,
    const char* plain_server,
    openrac_ticket** ticket
) {
    char normalized[ENDPOINT_SIZE];
    char* end;
    const unsigned long number = strtoul(port, &end, 10);

    /* Only numeric ports can share the launcher's endpoint key. */
    if (number == 0 || number > UINT16_MAX || *end || !normalize_host(normalized, host)) {
        return NULL;
    }

    openrac_transport* stream = calloc(1, sizeof *stream);

    /* The stream owns all resources from this point on. */
    if (!stream) {
        return NULL;
    }

#ifdef _WIN32
    WSADATA wsa;

    /* Each successful startup is balanced at close. */
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        free(stream);
        return NULL;
    }
#endif
    const int official = official_host(normalized);
    /* Brackets distinguish a literal IPv6 address from the decimal port. */
    const char* format = strchr(normalized, ':') ? "[%s]:%lu" : "%s:%lu";
    const int n = snprintf(stream->endpoint, sizeof stream->endpoint, format, normalized, number);

    stream->plain = !official && plain_server && strcmp(plain_server, stream->endpoint) == 0;
    stream->ticket = ticket;
    stream->fd = dial(host, port, timeout_ms);
    mbedtls_ssl_init(&stream->ssl);
    mbedtls_ssl_config_init(&stream->config);
    mbedtls_x509_crt_init(&stream->roots);

    /* TLS setup failure is terminal. Never reconnect in clear text. */
    if (n <= 0 || (size_t)n >= sizeof stream->endpoint || stream->fd == INVALID_FD
        || (!stream->plain && !setup_tls(stream, normalized, official))) {
        openrac_transport_close(stream);
        return NULL;
    }

    openrac_transport_forget(ticket);
    stream->ready = stream->plain;
    return stream;
}

/* Both TLS directions can need the other socket direction while negotiating. */
static int retry(int result) {
    return result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE;
}

/* Returns 1 when application data can flow, -1 while pending and 0 on a terminal error. */
static int handshake(openrac_transport* stream) {
    /* A failed pin check must keep blocking all subsequent I/O. */
    if (stream->error) {
        return 0;
    }

    /* A trusted connection only needs to negotiate once. */
    if (stream->ready) {
        return 1;
    }

    /* Neither an incomplete record nor a silent socket extends the deadline. */
    if (now_ms() >= stream->deadline) {
        stream->error = "TLS handshake timed out.";
        return 0;
    }

    const int result = mbedtls_ssl_handshake(&stream->ssl);

    /* The next game tick continues this same handshake. */
    if (retry(result)) {
        return -1;
    }

    const mbedtls_x509_crt* leaf = mbedtls_ssl_get_peer_cert(&stream->ssl);
    char endpoint[HASH_SIZE], fingerprint[HASH_SIZE];

    /* A resumed session carries the original leaf. Check its dates and the current pin again. */
    if (result != 0 || !leaf || mbedtls_ssl_get_verify_result(&stream->ssl) != 0
        || mbedtls_x509_time_is_past(&leaf->valid_to)
        || mbedtls_x509_time_is_future(&leaf->valid_from)
        || !hash_hex((const uint8_t*)stream->endpoint, strlen(stream->endpoint), endpoint)
        || !hash_hex(leaf->pk_raw.p, leaf->pk_raw.len, stream->peer)
        || !hash_hex(leaf->raw.p, leaf->raw.len, fingerprint)) {
        stream->error = "TLS 1.3 handshake or certificate verification failed.";
        return 0;
    }

    if (stream->expected[0] && strcmp(stream->peer, stream->expected)) {
        stream->error = "The server key changed. Check the fingerprint in the launcher.";
        return 0;
    }
    stream->error = openrac_check_pin(endpoint, fingerprint, stream->self_signed);
    stream->ready = stream->error == NULL;
    if (stream->ready) {
        memcpy(stream->certificate, fingerprint, sizeof fingerprint);
    }
    return stream->ready;
}

int openrac_transport_read(openrac_transport* stream, uint8_t* data, size_t size) {
    const int ready = handshake(stream);

    /* No game data is readable before the peer is authenticated. */
    if (ready != 1) {
        return ready;
    }

    /* Only explicit legacy endpoints bypass the record decoder. */
    const int n = stream->plain ? socket_receive(stream, data, size)
                                : mbedtls_ssl_read(&stream->ssl, data, size);

    /* Only an authenticated session reaches this point. The next read resumes the record loop. */
    if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
        save_ticket(stream);
        return -1;
    }

    /* The caller pumps pending reads again next tick. */
    if (retry(n)) {
        return -1;
    }

    return n > 0 ? n : 0;
}

int openrac_transport_write(openrac_transport* stream, const uint8_t* data, size_t size) {
    const int ready = handshake(stream);

    /* No queued hello or login may leave during negotiation. */
    if (ready != 1) {
        return ready;
    }

    int n;

    /* The legacy path has no TLS record or retry state. */
    if (stream->plain) {
        n = socket_send(stream, data, size);
    } else {
        /* mbedTLS requires identical arguments after WANT_WRITE, even if the game appended frames. */
        if (stream->pending_size == 0) {
            const int limit = mbedtls_ssl_get_max_out_record_payload(&stream->ssl);

            /* No payload fits if the negotiated record limit is invalid. */
            if (limit <= 0 || (size_t)limit > sizeof stream->pending) {
                return 0;
            }

            stream->pending_size = size < (size_t)limit ? size : (size_t)limit;
            memcpy(stream->pending, data, stream->pending_size);
        }

        n = mbedtls_ssl_write(&stream->ssl, stream->pending, stream->pending_size);
    }

    /* Leave the caller's queue untouched until the TLS record drains. */
    if (retry(n)) {
        return -1;
    }

    stream->pending_size = 0;
    return n > 0 ? n : 0;
}

const char* openrac_transport_error(const openrac_transport* stream) {
    return stream->error;
}

void openrac_transport_expect_key(openrac_transport* stream, const char* key) {
    if (stream->plain || stream->ready || strlen(key) != HASH_SIZE - 1) {
        stream->error = "A listed city requires a verified TLS connection.";
        return;
    }
    memcpy(stream->expected, key, HASH_SIZE);
}

const char* openrac_transport_certificate(const openrac_transport* stream) {
    return openrac_transport_secure(stream) ? stream->certificate : NULL;
}

const char* openrac_transport_peer_key(const openrac_transport* stream) {
    return openrac_transport_secure(stream) ? stream->peer : NULL;
}

int openrac_transport_secure(const openrac_transport* stream) {
    return stream->ready && !stream->plain;
}

/* Copy the address on the game thread. The datagram worker never touches TLS. */
int openrac_transport_peer(const openrac_transport* stream, openrac_peer* peer) {
    struct sockaddr_storage address;
    socklen_t length = sizeof address;
    if (!openrac_transport_secure(stream)
        || getpeername(stream->fd, (struct sockaddr*)&address, &length) != 0) {
        return 0;
    }
    memset(peer, 0, sizeof *peer);
    if (address.ss_family == AF_INET6) {
        const struct sockaddr_in6* a = (const struct sockaddr_in6*)&address;
        peer->ipv6 = 1;
        peer->scope = a->sin6_scope_id;
        memcpy(peer->ip, &a->sin6_addr, 16);
        return 1;
    }
    if (address.ss_family == AF_INET) {
        memcpy(peer->ip, &((const struct sockaddr_in*)&address)->sin_addr, 4);
        return 1;
    }
    return 0;
}

const char* openrac_transport_protocol(const openrac_transport* stream) {
    /* Negotiation is logged only once the certificate has been checked. */
    if (!stream->ready) {
        return NULL;
    }

    return stream->plain ? "legacy TCP" : mbedtls_ssl_get_version(&stream->ssl);
}

void openrac_transport_close(openrac_transport* stream) {
    /* A failed dial never had a socket. */
    if (stream->fd != INVALID_FD) {
        /* Closing must not block the game on a peer's response. */
        if (stream->ready && !stream->plain) {
            mbedtls_ssl_close_notify(&stream->ssl);
        }

        close_socket(stream->fd);
    }

    mbedtls_ssl_free(&stream->ssl);
    mbedtls_ssl_config_free(&stream->config);
    mbedtls_x509_crt_free(&stream->roots);
    mbedtls_platform_zeroize(stream->pending, sizeof stream->pending);
    free(stream);
#ifdef _WIN32
    WSACleanup();
#endif
}
