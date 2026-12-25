/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game's functions the port stands in for, other than DME's (mp_dme.c) and the net objects'
 * (mp_netobj.c): the network adaptor and its configuration (ezNetCnf, ezNetCtl), SCE-RT's platform
 * sockets and rt_msg_client, Medius (connect, send, update), DNAS, the network modules' load, the
 * NETWORK STARTUP page, the online profiles, and DME's heap hooks.
 *
 * Each function is named by its address in the game (mp_func_<address>, the decomp's func_<address>),
 * and the rows of mp/libraries.tsv that name this file say how the generated code calls it. */

#include "mp_net_internal.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"

/* ---- The NETWORK STARTUP page (level 39's 0x0067D758) ---- */

/* The page's globals: its state ($gp - 0x175C on PAL, - 0x177C on NTSC-U), the message state's
 * next states on Cross (two words) and on Triangle, and the message it shows (D_00372840, 0x100
 * bytes, which the page prints through a 0xC0-byte buffer, D_00370C40). NTSC-U's from its own
 * f_0067AC48 (the same code: $gp 0x00248140, the message at lui 0x37 + 0x2940). */
#ifdef RAC3_PAL
#define NETCNF_STATE 0x00246864u
#define NETCNF_MESSAGE 0x00372840u
#else
#define NETCNF_STATE 0x002469C4u
#define NETCNF_MESSAGE 0x00372940u
#endif
#define NETCNF_ON_CROSS (NETCNF_STATE + 4u)
#define NETCNF_ON_CROSS_ELSE (NETCNF_STATE + 8u)
#define NETCNF_ON_TRIANGLE (NETCNF_STATE + 12u)
#define NETCNF_LIST_STATE 4     /* the configurations' list */
#define NETCNF_MESSAGE_STATE 11 /* a message, left with Cross or Triangle */
#define NETCNF_MESSAGE_SIZE 0xC0u

/* The combination list: its slots' count (+0), then four slots of 0xC8 bytes from +0x30, the
 * page's rows 1 to 4 (ezNetCnfGetCombination, 0x00137008, is list + 0x30 + 0xC8 (n - 1) for n up
 * to the count, else NULL). A slot's first word is negative when it is empty: its row is hidden
 * and the cursor skips it. +0x08 is the name ezNetCnfGetProperties reads, +0x48 the row's text
 * ("%d. %s"), +0x88 the page's line under the list. */
#define NETCNF_SLOTS 4
#define NETCNF_SLOT 0xC8u
#define NETCNF_SLOT_NAME 0x08u
#define NETCNF_SLOT_ROW 0x48u
#define NETCNF_SLOT_DESCRIPTION 0x88u

/* The network setup page names the same first destination the login uses. */
static void netcnf_server_host(char* out, size_t size) {
    if (mp_net_catalog_host(openrac_env_string("OPENRAC_SERVER_CATALOG"), out, size)) {
        return;
    }
    const char* env = openrac_env_string("OPENRAC_SERVER");

    /* With no OPENRAC_SERVER the page names the default server. */
    if (env == NULL || *env == 0) {
        snprintf(out, size, "%s", HUB_DEFAULT_HOST);
        return;
    }

    const char* close = env[0] == '[' ? strchr(env, ']') : NULL;
    const char* colon = strrchr(env, ':');

    /* A bracketed IPv6 address loses its brackets, and a host:port its port. */
    if (close != NULL) {
        snprintf(out, size, "%.*s", (int)(close - env - 1), env + 1);
    } else if (colon != NULL && strchr(env, ':') == colon) {
        snprintf(out, size, "%.*s", (int)(colon - env), env);
    } else {
        snprintf(out, size, "%s", env);
    }
}

/* sceSifSearchModuleByName: the network adaptor's modules are loaded (the menus' "no network
 * adaptor" test, ezNetCnf's and ezNetCtl's inits).
 *
 * Replaces the game's func_0012C220 (rac3-decomp, src/mp_core/sif/module_loader.c). */
int mp_func_0012C220(gaddr name) {
    (void)name;
    return 1;
}

/* sceDevctl(device, command, argument, its size, buffer, its size): the fileio RPC to a device of
 * the IOP. Leaving multiplayer (0x00195338, EXIT MULTIPLAYER) and the power button's thread
 * (0x001951A0) switch the network adaptor off with "dev9x:" DDIOC_OFF (0x4402), retried while the
 * answer is below 0. No IOP answers the RPC in the port: the translated call found its reply word
 * 0 and returned -11 every time, so the game spun there and drew no frame again. The adaptor that
 * 0x0012C220 says is loaded is switched off at once.
 *
 * Replaces the game's func_0012B610 (rac3-decomp, src/mp_core/storage/fio.c). */
int mp_func_0012B610(
    gaddr device,
    int command,
    gaddr argument,
    unsigned int argument_size,
    gaddr buffer,
    unsigned int buffer_size
) {
    (void)device;
    if (command == 0x4402) {
        mp_net_srv_close();
        mp_net_link_close(&hub);
    }
    (void)argument;
    (void)argument_size;
    (void)buffer;
    (void)buffer_size;

    return 0;
}

/* ezNetCnfGetCombinationList(name, type, list): one configuration, the OpenRAC server, in the first
 * of the page's four slots; the other three are empty, so the page shows one row. Returns the
 * configurations' count.
 *
 * Replaces the game's func_00136ED0 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_00136ED0(gaddr a0, int a1, gaddr list) {
    (void)a0;
    (void)a1;
    memset(G(list), 0, 0x30 + NETCNF_SLOTS * NETCNF_SLOT);
    GREF(int32_t, list) = NETCNF_SLOTS;

    /* Every slot past the first is marked empty, so the page shows one row. */
    for (int n = 1; n < NETCNF_SLOTS; n++) {
        GREF(int32_t, (gaddr)list + 0x30u + NETCNF_SLOT * (gaddr)n) = -1;
    }

    const gaddr slot = (gaddr)list + 0x30u;
    char host[64];
    char row[0x40];

    netcnf_server_host(host, sizeof host);
    openrac_say_with(row, sizeof row, "OpenRAC server ({0})", (const char* const[]){host, NULL});
    put_text((uint8_t*)G(slot + NETCNF_SLOT_NAME), "OpenRAC", 0x40);
    put_text((uint8_t*)G(slot + NETCNF_SLOT_ROW), row, sizeof row);
    put_text((uint8_t*)G(slot + NETCNF_SLOT_DESCRIPTION), openrac_say("OpenRAC server"), 0x31);

    return 1;
}

/* Square on the page (level 39's 0x0067CED8): the console ran the disc's network setup program
 * (cdrom0:\NETGUI\NTGUI.ELF), which the port does not have. The page's own message says where the
 * server is set instead; Cross or Triangle goes back to the list.
 *
 * Replaces the game's func_L39_0067CED8 (rac3-decomp, src/levels/39_multiplayer_menu/gameplay/ascii_to_charset_inplace_b.c). */
void mp_func_L39_0067CED8(void) {
    char host[64];
    char message[256], text[NETCNF_MESSAGE_SIZE];

    netcnf_server_host(host, sizeof host);
    openrac_say_with(
        message,
        sizeof message,
        "Online play starts at {0}. Choose a server in the launcher under Settings > General "
        "> Browse servers.",
        (const char* const[]){host, NULL}
    );
    mp_text_hud(text, sizeof text, message, openrac_online.hud.glyphs);

    /* The page prints the message as a format. */
    for (char* c = text; *c != 0; c++) {
        /* A '%' would be read as a conversion, so it becomes a space. */
        if (*c == '%') {
            *c = ' ';
        }
    }

    put_text((uint8_t*)G(NETCNF_MESSAGE), text, sizeof text);
    GREF(int32_t, NETCNF_STATE) = NETCNF_MESSAGE_STATE;
    GREF(int32_t, NETCNF_ON_CROSS) = NETCNF_LIST_STATE;
    GREF(int32_t, NETCNF_ON_CROSS_ELSE) = 0;
    GREF(int32_t, NETCNF_ON_TRIANGLE) = NETCNF_LIST_STATE;
}

/* Stands in for ezNetCnfGetProperties: the one configuration needs no properties, so it succeeds
 * with 0.
 *
 * Replaces the game's func_001370B8 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_001370B8(gaddr a0, gaddr a1, gaddr a2) {
    (void)a0;
    (void)a1;
    (void)a2;
    return 0;
}

/* Stands in for ezNetCtlSetProperties: there is no adaptor to set up, so it succeeds with 0.
 *
 * Replaces the game's func_00137370 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_00137370(gaddr a0) {
    (void)a0;
    return 0;
}

/* The interface's state as ezNetCtlGetStatus gives it (+0x30): 3 up, 5 down. Up from the start, as it
 * always was here; ezNetCtlDownInterface puts it down and ezNetCtlUpInterface up again. */
#define NETCTL_UP 3
#define NETCTL_DOWN 5
static int32_t netctl_state = NETCTL_UP;

/* ezNetCtlUpInterface: up at once (the connection screen 0x0067D758, the only caller, then waits
 * for 3).
 *
 * Replaces the game's func_00137490 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_00137490(void) {
    netctl_state = NETCTL_UP;

    return 0;
}

/* ezNetCtlDownInterface: down at once. The disconnect (level 39's 0x00688108, Yes to "Disconnect"
 * on the PROFILES page or a logout) waits for the status to read 5, or 30 s: with the status
 * always 3, every disconnect took those 30 s.
 *
 * Replaces the game's func_00137520 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_00137520(void) {
    netctl_state = NETCTL_DOWN;

    return 0;
}

/* ezNetCtlGetStatus(out, ...): the interface's state (+0x30, NETCTL_UP or NETCTL_DOWN), no error
 * (+0x28 = 0).
 *
 * Replaces the game's func_001375B0 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_001375B0(gaddr out, gaddr a1, gaddr a2) {
    (void)a1;
    (void)a2;
    memset(G(out), 0, 0x38);
    GREF(int32_t, out + 0x30) = netctl_state;

    return 0;
}

/* Stands in for ezNetCtlWaitEventTO: no adaptor event is waited for, so it returns 0 at once.
 *
 * Replaces the game's func_00137700 (rac3-decomp, src/mp_core/net/netcnf.c). */
int mp_func_00137700(int a0) {
    (void)a0;
    return 0;
}

/* SCE-RT's platform sockets: the network is up on 127.0.0.1 without libnet; no socket opens (the
 * lobby and the room are this file's).
 *
 * Replaces the game's func_0015FA00 (rac3-decomp, src/mp_core/rt/socket.c). */
int mp_func_0015FA00(void) {
    GREF(uint32_t, NET_TRANSPORT_LOCAL_IP) = 0x0100007Fu;
    GREF(uint32_t, NET_TRANSPORT_UP) = 1;
    return 0;
}

/* SCE-RT's net_shutdown releases the sessions held for reconnects.
 *
 * Replaces the game's func_0015FA68 (rac3-decomp, src/mp_core/rt/socket.c). */
void mp_func_0015FA68(void) {
    openrac_transport_forget(&srv.ticket);
    openrac_transport_forget(&hub.ticket);
}

/* Stands in for SCE-RT's platform net_poll: no socket is open, so it returns 0. */
int mp_func_0015FAA8(void) {
    return 0;
}

/* Stands in for SCE-RT's platform sock_create: `sock` gets a placeholder socket record, and nothing
 * is opened.
 *
 * Replaces the game's func_0015FB40 (rac3-decomp, src/mp_core/rt/socket.c). */
int mp_func_0015FB40(gaddr sock, unsigned int ip, int port, gaddr desc) {
    static gaddr dummy;

    (void)ip;
    (void)port;

    /* rt_msg_client's start opens its shared socket (kind 3); nothing reads or writes it. */
    if (dummy == 0) {
        dummy = openrac_guest_static(0x40);
    }

    GREF(int32_t, dummy + 0x0) = 1;
    GREF(int32_t, dummy + 0x4) = 1;
    GREF(int32_t, dummy + 0xC) = desc != 0 ? GREF(int32_t, desc) : 0;
    GREF(int32_t, sock) = (int32_t)dummy;

    /* The placeholder is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: online: SCE-RT opened a socket (a placeholder)\n");
    }

    return 0;
}

/* Stands in for SCE-RT's platform sock_close: the placeholder socket has nothing to close.
 *
 * Replaces the game's func_0015FC18 (rac3-decomp, src/mp_core/rt/socket.c). */
void mp_func_0015FC18(gaddr sock) {
    (void)sock;
}

/* Stands in for SCE-RT's platform resolve: every name resolves to 127.0.0.1, written at `ip`.
 *
 * Replaces the game's func_00161A18 (rac3-decomp, src/mp_core/rt/platform_socket.c). */
int mp_func_00161A18(gaddr name, gaddr ip) {
    (void)name;
    GREF(uint32_t, ip) = 0x0100007Fu;
    return 0;
}

/* Runs the game's rt_msg_client startup and logs its result.
 *
 * Replaces the game's func_0016A778 (rac3-decomp, src/mp_core/rt/message_api.c). */
int mp_func_0016A778(gaddr params) {
    const int r = mp_func_0016A778__game(params);

    /* The result is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: online: rt_msg_client startup %d\n", r);
    }

    return r;
}

/* ---- Medius ---- */

/* MediusSendLobbyMessage(class, type, size, data): every request of the library.
 *
 * Replaces the game's func_0017DFA8 (rac3-decomp, src/mp_core/medius/connection.c). */
int mp_func_0017DFA8(int cls, int type, int size, gaddr data) {
    /* A request too big for the lobby's buffer is dropped. */
    if (size > 0 && size <= LOBBY_REPLY_MAX) {
        uint8_t req[LOBBY_REPLY_MAX];

        memcpy(req, G(data), (size_t)size);
        mp_net_lobby_request(cls & 0xFF, type & 0xFF, req, (size_t)size);
    }

    return 0;
}

/* MediusConnect(params, out[2], user data): connected at once; the game's callback (params +0xF4)
 * at the next update, as the library's completion would call it.
 *
 * Replaces the game's func_0017DFE0 (rac3-decomp, src/mp_core/medius/connection.c). */
int mp_func_0017DFE0(gaddr params, gaddr out, gaddr ud) {
    const int32_t handle = 0x4F52;

    GREF(int32_t, NET_LOBBY_HANDLE) = handle;
    GREF(int32_t, out) = handle;
    GREF(int32_t, out + 4) = 0;
    lobby.connected = 1;
    lobby.connect_cb = GREF(int32_t, params + 0xF4);
    lobby.connect_ud = ud;
    lobby.connect_due = 1;

    /* The connect is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: online: lobby connect (world %d)\n", GREF(int32_t, params + 0x34)
        );
    }

    return 0;
}

/* Stands in for MediusDisconnect: the lobby handle is cleared and the lobby counts as
 * disconnected.
 *
 * Replaces the game's func_0017E140 (rac3-decomp, src/mp_core/medius/connection.c). */
int mp_func_0017E140(void) {
    GREF(int32_t, NET_LOBBY_HANDLE) = 0;
    lobby.connected = 0;
    return 0;
}

/* MediusUpdate: the server's packets, then the connect callback and the queued replies through
 * the library's dispatcher (it calls the response's handler, which calls the game's callback). */
static int medius_update(int poll_dme, int disconnect) {
    static gaddr buf;

    mp_net_create_page_sync();
    mp_net_pump();

    /* The game's connect callback runs on the update after MediusConnect, as the library would call
     * it. */
    if (lobby.connect_due) {
        lobby.connect_due = 0;

        /* The game may give no connect callback. */
        if (lobby.connect_cb != 0) {
            GFN(void (*)(int, int),
                (gaddr)lobby.connect_cb)(GREF(int32_t, NET_LOBBY_HANDLE), lobby.connect_ud);
        }
    }

    /* The guest buffer for the replies is made on the first update and kept. */
    if (buf == 0) {
        buf = openrac_guest_static(LOBBY_REPLY_MAX + 16);
    }

    mp_net_lobby_dispatch(buf);

    /* Only func_0017E2D0 leaves the DME poll to func_0019B728. */
    const int message = poll_dme ? mp_net_dme_step() : 0;
    if (disconnect && GREF(int32_t, NET_LOBBY_HANDLE + 0x2C) == 1
        && GREF(int32_t, NET_LOBBY_HANDLE + 0x24) == GREF(int32_t, NET_LOBBY_HANDLE + 0x28)) {
        memset(G(NET_LOBBY_HANDLE + 0x24), 0, 12);
        return mp_func_0017E140();
    }
    if (message) {
        GREF(int32_t, NET_LOBBY_HANDLE + 0x30) = message;
        return -10;
    }
    return 0;
}

/* Stands in for one of MediusUpdate's entries: runs medius_update.
 *
 * Replaces the game's func_0017E1A0 (rac3-decomp, src/mp_core/medius/connection.c). */
int mp_func_0017E1A0(void) {
    return medius_update(1, 0);
}

/* Stands in for MediusUpdate: runs medius_update. */
int mp_func_0017E208(void) {
    return medius_update(1, 1);
}

/* Stands in for one of MediusUpdate's entries: runs medius_update.
 *
 * Replaces the game's func_0017E2D0 (rac3-decomp, src/mp_core/medius/connection.c). */
int mp_func_0017E2D0(void) {
    return medius_update(0, 0);
}

/* ---- DNAS (level 39): passed ---- */

/* Stands in for the DNAS library's init: no proxy is used.
 *
 * Replaces the game's func_L39_004B3910 (rac3-decomp, src/levels/39_multiplayer_menu/dnas/dnas_init_workers.c). */
int mp_func_L39_004B3910(int a0, int a1, int a2, int a3, int a4) {
    (void)a0;
    (void)a1;
    (void)a2;
    (void)a3;
    (void)a4;
    GREF(uint8_t, DNAS_PROXY_FLAG) = 0;
    return 0;
}

/* Stands in for the DNAS library's start of authentication, which passes at once.
 *
 * Replaces the game's func_L39_004B3950 (rac3-decomp, src/levels/39_multiplayer_menu/dnas/dnas_init_workers.c). */
int mp_func_L39_004B3950(int params) {
    (void)params;
    return 0;
}

/* DNAS's shutdown, which the DNAS screen calls once DNAS passed, right before it starts the
 * resolver thread: the addresses are written here as well, as the port runs that thread only when
 * the game's scheduling reaches it. */
static void net_write_addresses(void) {
    put_text((uint8_t*)G(NET_SERVER_IP), "127.0.0.1", 32);
    put_text((uint8_t*)G(NET_MASTER_IP), "127.0.0.1", 32);
    put_text((uint8_t*)G(NET_AUSTRALIA_IP), "127.0.0.1", 32);
}

/* Stands in for the DNAS library's shutdown: the servers' addresses are written then.
 *
 * Replaces the game's func_L39_004B3B18 (rac3-decomp, src/levels/39_multiplayer_menu/dnas/dnas_init_workers.c). */
int mp_func_L39_004B3B18(void) {
    net_write_addresses();

    return 0;
}

/* Stands in for the DNAS library's abort: there is nothing to abort.
 *
 * Replaces the game's func_L39_004B3E10 (rac3-decomp, src/levels/39_multiplayer_menu/dnas/dnas_init_workers.c). */
int mp_func_L39_004B3E10(void) {
    return 0;
}

/* The status the DNAS screen polls: type 5, authenticated. */
int mp_func_L39_004B3F28(gaddr status) {
    memset(G(status), 0, 0x10);
    GREF(int32_t, status) = 5;
    return 0;
}

/* Stands in for the DNAS library's proxy setting: no proxy is used.
 *
 * Replaces the game's func_L39_004B3F88 (rac3-decomp, src/levels/39_multiplayer_menu/dnas/dnas_init_workers.c). */
int mp_func_L39_004B3F88(int a0, gaddr a1, unsigned short a2) {
    (void)a0;
    (void)a1;
    (void)a2;
    return 0;
}

/* The DNAS signature the lobby posts after its session begins: none.
 *
 * Replaces the game's func_L39_0067BBE8 (rac3-decomp, src/levels/39_multiplayer_menu/ui/mp_name_field_init.c). */
void mp_func_L39_0067BBE8(gaddr message) {
    (void)message;
}

/* The thread resolving the servers' names: the OpenRAC server's, written as the original writes
 * the addresses it resolves (any non-empty string ends the DNAS screen's wait).
 *
 * Replaces the game's func_L39_0067A7E0 (rac3-decomp, src/levels/39_multiplayer_menu/gameplay/ascii_to_charset_inplace.c). */
void mp_func_L39_0067A7E0(void) {
    net_write_addresses();
    GFN(int (*)(void), RAC3_MADDR(0x001260A0u))();
}

/* ---- The network modules ---- */

/* The front end's load of the network modules (DEV9.IRX, then the pack's NETCNF, INET, ... and
 * the USB keyboard's): the adaptor is looked for (0x001981D8 sets byte +0x2C9 of the net block),
 * nothing is loaded, and the block's state says the modules are in (2).
 *
 * Replaces the game's func_00198248 (rac3-decomp, src/mp_core/net/modules.c). */
int mp_func_00198248(gaddr pack, gaddr iop) {
    (void)pack;
    (void)iop;
    GFN(int (*)(void), RAC3_MADDR(0x001981D8u))();
    GREF(int32_t, NET_BLOCK + 0x120u) = 2;

    return 0;
}

/* sceSifMInitRpc and sceSifMBindRpc (the libnet RPC's): no IOP; the client is bound (+0x24).
 *
 * Replaces the game's func_00192460 (rac3-decomp, src/mp_core/sif/ring_rpc.c). */
void mp_func_00192460(int a0) {
    (void)a0;
}

/* Stands in for sceSifMBindRpc: the client at `client` is marked bound, as no IOP answers. */
int mp_func_00192790(gaddr client, int number, int mode, int a3, int a4, int a5) {
    (void)number;
    (void)mode;
    (void)a3;
    (void)a4;
    (void)a5;
    GREF(int32_t, client + 0x24) = 1;

    return 0;
}

/* The lobby screens' clock in milliseconds (level 39's 0x0067CEA0: timer 0's count over 0x24000),
 * which their waits and retries measure: the host's, from the first call.
 *
 * Replaces the game's func_L39_0067CEA0 (rac3-decomp, src/levels/39_multiplayer_menu/gameplay/ascii_to_charset_inplace_b.c). */
int mp_func_L39_0067CEA0(void) {
    return (int)(mp_func_0012DCB0() / 0x24000ull);
}

/* OPENRAC_RAC3_PROFILE=NAME[:PASSWORD]: an online profile in the first slot of the profile table
 * (0x001FC6B0, eight records of 0x1F0 bytes: +0x1D the account name, +0x3D the password, +0x50
 * bit 0 the password kept, +0xEC in use) when the memory card has none, as the PROFILES screen
 * after DNAS lists them; for scripted runs, whose card is empty and whose profile editor needs the
 * on-screen keyboard. */
static void net_profile_from_env(void) {
    const char* env = openrac_env_string("OPENRAC_RAC3_PROFILE");
    const gaddr table = NET_PROFILES;

    /* The signed player can use PROFILES on an empty card without filling in a password. */
    if (env == NULL || *env == 0) {
        if (!openrac_env_string("OPENRAC_SIGNER")) {
            return;
        }
        env = "Player";
    }

    /* A card with any profile in use keeps its profiles. */
    for (int i = 0; i < 8; i++) {
        /* Byte +0xEC of each record is its in use flag. */
        if (GREF(uint8_t, table + 0x1F0u * (gaddr)i + 0xECu) != 0) {
            return;
        }
    }

    char name[0x20], password[0x13] = "openrac";
    snprintf(name, sizeof name, "%s", env);
    char* colon = strchr(name, ':');

    /* NAME:PASSWORD gives the password after the colon; a bare NAME keeps the default one. */
    if (colon != NULL) {
        *colon = 0;
        snprintf(password, sizeof password, "%s", colon + 1);
    }
    /* The reset this follows cleared the record and gave it the game's defaults. */
    put_text((uint8_t*)G(table + 0x1D), name, 0x20);
    put_text((uint8_t*)G(table + 0x3D), password, 0x13);
    GREF(uint8_t, table + 0x50) = 1;
    GREF(uint8_t, table + 0xEC) = 1;
    static int told;

    /* The profile is logged once, though the reset runs every frame. */
    if (!told) {
        told = 1;
        rac3_mp_log("[info] rac3: online: local profile %s\n", name);
    }
}

/* The DNAS screen's update (level 39's 0x0067ABC8). In its state 10 it waits for the resolver
 * thread it started to write the server's address; the port runs that thread only when the game
 * blocks, which this screen never does, so the addresses are written before it looks.
 *
 * Replaces the game's func_L39_0067ABC8 (rac3-decomp, src/levels/39_multiplayer_menu/ui/mp_dnas_screen_update.c). */
void mp_func_L39_0067ABC8(void) {
    /* The addresses are written before the screen's state 10 looks for them, as no resolver thread
     * runs. */
    if (GREF(int32_t, DNAS_STATE) == 10 && GREF(uint8_t, NET_SERVER_IP) == 0) {
        net_write_addresses();
    }

    mp_func_L39_0067ABC8__game();
}

/* lgAudInit (the USB headset's library, for voice chat): no headset. Its RPC server would answer
 * with the driver's version; with no IOP the library halts in a loop.
 *
 * Replaces the game's func_0018E628 (rac3-decomp, src/mp_core/headset/headset.c). */
int mp_func_0018E628(gaddr a0, gaddr a1) {
    (void)a0;
    (void)a1;
    return -1;
}

/* The online profiles' reset to defaults (0x00195010), which the PROFILES screen runs every frame
 * while the memory card holds no multiplayer save: each record's camera made the port's new
 * profile's (host/mp_fixes.c), then OPENRAC_RAC3_PROFILE's profile.
 *
 * Replaces the game's func_00195010 (rac3-decomp, src/mp_core/mp/system.c). */
void mp_func_00195010(void) {
    mp_func_00195010__game();

    /* Each of the eight records. */
    for (gaddr i = 0; i < 8; i++) {
        rac3_mp_profile_camera_defaults(NET_PROFILES + 0x1F0u * i);
    }

    net_profile_from_env();
}

/* The PROFILES screen's update (level 39's 0x0068C0E0, event 5 back, 6 LOGIN, 7 select; its
 * substate 3 is the list). A scripted run's card holds no multiplayer save, and the screen then
 * takes no SELECT or LOGIN, so with OPENRAC_RAC3_PROFILE the list logs in on its own, once.
 *
 * Replaces the game's func_L39_0068C0E0 (rac3-decomp, src/levels/39_multiplayer_menu/ui/mp_profiles_screen_step.c). */
int mp_func_L39_0068C0E0(gaddr screen, int event) {
    static int done, shown;
    const char* env = openrac_env_string("OPENRAC_RAC3_PROFILE");

    /* The list's first frames check the memory card (and leave the list when it changed), so
     * LOGIN waits until it has been shown for two seconds. */
    shown = GREF(int32_t, PROFILES_SUBSTATE) == 3 ? shown + 1 : 0;

    /* A scripted run presses LOGIN once, after the list has been shown long enough to be stable. */
    if (!done && env != NULL && *env != 0 && event == 0 && shown > 100) {
        done = 1;
        event = 6;
        rac3_mp_log("[info] rac3: online: LOGIN as OPENRAC_RAC3_PROFILE's profile\n");
    }

    return mp_func_L39_0068C0E0__game(screen, event);
}

/* The lobby's pump (0x00195410): every wait loop of the lobby screens calls it for a frame. Its hook
 * runs MediusUpdate only on some screens (the level's net update 0x001959F8), so the host lobby's
 * replies and the connect callback are delivered here too, as the console's library would have
 * delivered them by then.
 *
 * Replaces the game's func_00195410 (rac3-decomp, src/mp_core/net/power.c). */
void mp_func_00195410(void) {
    medius_update(0, 0);
    mp_func_00195410__game();
}

/* DME's allocator and free hooks (0x00198608, 0x00198660, installed through 0x0014ADB8): newlib's
 * malloc within the budget the game gives DME (0xC4000 bytes), which the port's heap does not
 * give it. A heap of that size in the port's statics, first fit, with the sizes kept beside it. */
#define NET_ROOM_HEAP 0xC4000u
#define NET_ROOM_BLOCKS 1024

static struct {
    gaddr base;

    struct {
        uint32_t at, size;
        int used;
    } block[NET_ROOM_BLOCKS];

    int count;
} dme_heap;

/* Allocates `size` bytes for DME from its heap, rounded up to 16; returns the guest address, or 0
 * when it is full.
 *
 * Replaces the game's func_00198608 (rac3-decomp, src/mp_core/net/dme_heap.c). */
gaddr mp_func_00198608(int size) {
    const uint32_t want = ((uint32_t)size + 15u) & ~15u;

    /* The heap is made on the first allocation, as one free block. */
    if (dme_heap.base == 0) {
        dme_heap.base = openrac_guest_static(NET_ROOM_HEAP);
        dme_heap.block[0].at = 0;
        dme_heap.block[0].size = NET_ROOM_HEAP;
        dme_heap.block[0].used = 0;
        dme_heap.count = 1;
    }

    /* First fit: the blocks are searched in address order for a free one that is big enough. */
    for (int i = 0; i < dme_heap.count; i++) {
        /* A used block, or one too small, cannot take the allocation. */
        if (dme_heap.block[i].used || dme_heap.block[i].size < want) {
            continue;
        }

        /* A bigger block is split, its rest left free, while the table has a row for it. */
        if (dme_heap.block[i].size > want && dme_heap.count < NET_ROOM_BLOCKS) {
            memmove(
                &dme_heap.block[i + 2],
                &dme_heap.block[i + 1],
                sizeof dme_heap.block[0] * (size_t)(dme_heap.count - i - 1)
            );
            dme_heap.block[i + 1].at = dme_heap.block[i].at + want;
            dme_heap.block[i + 1].size = dme_heap.block[i].size - want;
            dme_heap.block[i + 1].used = 0;
            dme_heap.block[i].size = want;
            dme_heap.count++;
        }

        dme_heap.block[i].used = 1;
        return dme_heap.base + dme_heap.block[i].at;
    }

    rac3_mp_log("[warning] rac3: online: DME's heap has no 0x%x bytes left\n", (unsigned)size);

    return 0;
}

/* Frees DME's block at `pointer`, merging it with free neighbours; a pointer the heap did not give
 * is ignored.
 *
 * Replaces the game's func_00198660 (rac3-decomp, src/mp_core/net/dme_heap.c). */
void mp_func_00198660(gaddr pointer) {
    /* The block that starts at the pointer is searched for; a null pointer frees nothing. */
    for (int i = 0; pointer != 0 && i < dme_heap.count; i++) {
        /* Only the block that starts at the pointer is freed. */
        if (dme_heap.base + dme_heap.block[i].at != (gaddr)pointer) {
            continue;
        }

        dme_heap.block[i].used = 0;

        /* The free block takes in a free neighbour on either side. */
        if (i + 1 < dme_heap.count && !dme_heap.block[i + 1].used) {
            dme_heap.block[i].size += dme_heap.block[i + 1].size;
            memmove(
                &dme_heap.block[i + 1],
                &dme_heap.block[i + 2],
                sizeof dme_heap.block[0] * (size_t)(dme_heap.count - i - 2)
            );
            dme_heap.count--;
        }

        /* The free block is merged into a free block before it. */
        if (i > 0 && !dme_heap.block[i - 1].used) {
            dme_heap.block[i - 1].size += dme_heap.block[i].size;
            memmove(
                &dme_heap.block[i],
                &dme_heap.block[i + 1],
                sizeof dme_heap.block[0] * (size_t)(dme_heap.count - i - 1)
            );
            dme_heap.count--;
        }

        break;
    }
}
