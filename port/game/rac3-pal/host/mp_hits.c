/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Direct hits between players on different consoles.
 *
 * Game: func_L39_005B5FD0 and func_L39_005B60C8 (damage_queue, damage_queue_add) queue a hit for a
 * moby, and func_L39_00626D38 (hero_take_hit_mp) takes it out in the player's update. Every console
 * runs every shot, but only the target's own console does the damage. There the target is a round
 * trip further on than the shooter saw it, so a good hit is often a miss. Only the flux rifle sends
 * what it hit.
 *
 * Here the shooter's console sends each direct hit it queues for a remote player (a claim). The
 * target's console finds where that player was when the shooter saw it. If that was not long ago, the
 * claim is queued as the game's own damage, so shields, teams and the time after a hit count as
 * always. A shooter who claims decides alone: the target's console no longer queues the hits of its
 * own copy of the shot. With too much delay it decides again, as in the original game.
 *
 * Explosions, rockets and mines stay with the target, who can still jump away. */
#include "mp_hits.h"

#include <math.h>
#include <string.h>

#include "mp_log.h"
#include "mp_net_internal.h"

#define MOBY_CLASS 0xAAu
#define HERO_POSITION 0xA0u
#define HERO_IS_LOCAL 0x1A14u
#define HERO_ATTACKER 0x24CCu
#define HERO_WEAPON 0x24D0u
#define HERO_MOBY 0x2524u
#define HERO_VEHICLE 0x2528u
#define HERO_SLOT 0x2544u
#define HERO_NET 0x2558u

#define VEHICLE_MOBY 0x2D0u
#define VEHICLE_DRIVER 0x2D8u
#define VEHICLE_GUNNER 0x2DCu

/* The game's names for what hit a player (func_L39_00626998). */
enum {
    HIT_BULLET = 1,
    HIT_SHOTGUN = 2,
    HIT_LAVA = 7,
    HIT_WRENCH = 10,
    HIT_KINDS = 11
};

/* A damage record (damage_queue's second argument). */
#define RECORD_PUSH 0x00u
#define RECORD_SOURCE 0x10u
#define RECORD_FLAGS 0x14u
#define RECORD_KIND 0x18u /* two bytes and the source's class */
#define RECORD_DAMAGE 0x1Cu
#define RECORD_PUSHED 0x20u
#define RECORD_POWER 0x24u
#define RECORD_BYTES 0x30u
/* A place for one record: the end of the scratchpad, put back afterwards. */
#define RECORD_PLACE (GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE - RECORD_BYTES)

#define HISTORY 64      /* frames, about a second */
#define NEAR 2.0f       /* units between the place that was hit and one the player was at */
#define LATE 27         /* frames, 450 ms: the way there and back with the playback, and 200 ms */
#define LATE_FOR_ONE 45 /* a first late claim still counts */
#define TRUST_AGAIN 5   /* good claims in a row after a late one */
#define PENDING 32
#define SAME_MS 400   /* a hit of both consoles */
#define STREAM_MS 50  /* the lava gun and the wrench hit on every frame */
#define SWING_MS 250  /* one swing of the wrench */
#define STREAMS 16    /* that many players hit by them at once */
#define STREAM_HITS 8 /* in one claim on a vehicle, which each of them hurts */
#define NOTES 8
#define WRENCH_REACH 10.0f
/* The flags of these weapons' hits. Others would do what no gun does. */
#define HIT_FLAGS 0x1110001u

/* A claim as it is sent, little endian. */
struct claim {
    uint8_t target, shooter, weapon;
    uint8_t what; /* CLAIM_ bits */
    uint8_t kind[4];
    uint32_t number, flags;
    float damage, power;
    float push[4];
    float seen[3]; /* where the shooter saw the target */
};

/* What one hit can do and how many claims a second come at most: with the better version of the
 * weapon, from close by, on two players at once. The damage is that of the game's weapon table,
 * which is the same on both discs and every map. */
static const struct {
    float damage;
    int burst, rate;
} k_limits[HIT_KINDS] = {
    [HIT_BULLET] = {3, 10, 16},
    [HIT_SHOTGUN] = {15, 12, 12},
    [HIT_LAVA] = {10, 24, 45},
    [HIT_WRENCH] = {9, 24, 45},
};

#define CLAIM_PUSHED 1u  /* the hit pushes */
#define CLAIM_VEHICLE 2u /* it is the vehicle the target rides in */

_Static_assert(sizeof(struct claim) == 52, "a claim has no holes");

static struct {
    /* This console's players as targets. */
    struct {
        float at[HISTORY][3];
        uint32_t frame;
    } was[ROOM_MAX];

    /* The others as shooters. */
    struct shooter {
        int claims;              /* its console sends claims */
        int late;                /* claims to come in time before they decide again */
        gaddr source[HIT_KINDS]; /* the moby its last hit came from, by weapon */

        struct notes {
            /* Hits that only one of the two told of so far: its claim or this console's own copy. */
            struct note {
                int64_t ms; /* 0 for a free place */
                int target, claim, counted;
            } note[NOTES];

            unsigned next;
            float claims_left;
            int64_t claims_ms;
        } notes[HIT_KINDS];
    } from[ROOM_MAX];

    struct claim pending[PENDING];
    unsigned count;
    uint32_t sent;

    /* What this console's players hit on every frame. */
    struct stream {
        int64_t sent_ms;
        int32_t member;
        int waiting; /* `claim` is not sent yet */
        struct claim claim;
    } streams[STREAMS];

    gaddr credit; /* the claim's source and weapon while its damage is done */
    int credit_weapon[ROOM_MAX];
} hits;

void rac3_mp_hits_reset(void) {
    memset(&hits, 0, sizeof hits);
}

static int is_direct(int weapon) {
    return weapon > 0 && weapon < HIT_KINDS && k_limits[weapon].damage > 0;
}

static int is_stream(int weapon) {
    return weapon == HIT_LAVA || weapon == HIT_WRENCH;
}

/* The players who decide about a hit on a moby: the one whose body it is, or the riders of the vehicle.
 * Returns how many. */
static int targets_of(gaddr moby, gaddr* out) {
    int n = 0;

    for (int slot = 0; slot < ROOM_MAX && n < 2; slot++) {
        const gaddr player = mp_net_map_player(slot);

        if (!player) {
            continue;
        }

        if (GREF(gaddr, player + HERO_MOBY) == moby) {
            out[0] = player;
            return 1;
        }

        const gaddr vehicle = GREF(gaddr, player + HERO_VEHICLE);

        if (vehicle && GREF(gaddr, vehicle + VEHICLE_MOBY) == moby
            && (GREF(gaddr, vehicle + VEHICLE_DRIVER) == player
                || GREF(gaddr, vehicle + VEHICLE_GUNNER) == player)) {
            out[n++] = player;
        }
    }

    return n;
}

static gaddr player_by_uid(int32_t uid) {
    for (int slot = 0; slot < ROOM_MAX; slot++) {
        const gaddr player = mp_net_map_player(slot);

        if (player && GREF(int32_t, player) == uid) {
            return player;
        }
    }

    return 0;
}

/* Who and what is behind a hit of `source` on `target`, as the game sees it. Returns the shooter,
 * or 0 for a team mate or no player. Leaves the target's own words alone. */
static gaddr find_shooter(const struct mp_hits_map* map, gaddr target, gaddr source, int* weapon) {
    const int32_t attacker = GREF(int32_t, target + HERO_ATTACKER);
    const int32_t before = GREF(int32_t, target + HERO_WEAPON);
    gaddr shooter = 0;

    GREF(int32_t, target + HERO_ATTACKER) = -1;
    GREF(int32_t, target + HERO_WEAPON) = -1;

    if (source && map->attacker((int)target, (int)source, 0)) {
        shooter = player_by_uid(GREF(int32_t, target + HERO_ATTACKER));
        *weapon = GREF(int32_t, target + HERO_WEAPON);
    }

    GREF(int32_t, target + HERO_ATTACKER) = attacker;
    GREF(int32_t, target + HERO_WEAPON) = before;

    return shooter;
}

static void send_claim(int32_t member, struct claim* c) {
    c->number = ++hits.sent;

    if (rac3_mp_hits_valid((const uint8_t*)c, sizeof *c)) {
        mp_net_send_claim(member, (const uint8_t*)c, sizeof *c);
    }
}

static void send_stream(struct stream* s, int64_t now) {
    send_claim(s->member, &s->claim);
    s->sent_ms = now;
    s->waiting = 0;
}

/* The stream of the claim's shooter, target and weapon, or else the one longest silent. */
static struct stream* find_stream(const struct claim* c, int64_t now) {
    struct stream* oldest = &hits.streams[0];

    for (int i = 0; i < STREAMS; i++) {
        struct stream* s = &hits.streams[i];

        if (s->sent_ms && s->claim.shooter == c->shooter && s->claim.target == c->target
            && s->claim.weapon == c->weapon) {
            return s;
        }

        if (s->sent_ms < oldest->sent_ms) {
            oldest = s;
        }
    }

    if (oldest->waiting) {
        send_stream(oldest, now);
    }

    oldest->sent_ms = 0;

    return oldest;
}

/* A weapon that hits on every frame claims less often. A player is safe for a while after a hit, so
 * the last one is enough. A vehicle is not, so its claim has the damage of all. */
static void stream_claim(int32_t member, struct claim* c) {
    const int64_t now = mp_net_host_ms();
    struct stream* s = find_stream(c, now);

    /* The game lets the wrench hurt a player again after 6 frames. A swing ends before that, but
     * the claims of its frames can come further apart than they were sent. So a swing has one. */
    if (c->weapon == HIT_WRENCH && !(c->what & CLAIM_VEHICLE) && now - s->sent_ms < SWING_MS) {
        return;
    }

    if (s->waiting && c->what & s->claim.what & CLAIM_VEHICLE) {
        c->damage = fminf(c->damage + s->claim.damage, STREAM_HITS * k_limits[c->weapon].damage);
    }

    s->claim = *c;
    s->member = member;
    s->waiting = 1;

    if (now - s->sent_ms >= STREAM_MS) {
        send_stream(s, now);
    }
}

/* Claims a hit on the player of session `member`, or on the vehicle it rides in. */
static void claim_hit(
    int32_t member, gaddr target, gaddr moby, gaddr shooter, int weapon, struct claim c
) {
    const int slot = GREF(int32_t, target + HERO_SLOT);

    if (slot < 0 || slot >= ROOM_MAX) {
        return;
    }

    if (GREF(gaddr, target + HERO_MOBY) != moby) {
        c.what |= CLAIM_VEHICLE;
    }

    c.target = (uint8_t)slot;
    c.shooter = (uint8_t)GREF(int32_t, shooter + HERO_SLOT);
    c.weapon = (uint8_t)weapon;
    memcpy(c.seen, G(target + HERO_POSITION), sizeof c.seen);

    if (is_stream(weapon)) {
        stream_claim(member, &c);
    } else {
        send_claim(member, &c);
    }
}

/* The newest hit on `target` that only the other side told of: a claim, or this console's copy. */
static struct note* find_note(struct notes* notes, int target, int claim, int64_t now) {
    struct note* found = NULL;

    for (int i = 0; i < NOTES; i++) {
        struct note* n = &notes->note[i];

        if (n->ms && now - n->ms < SAME_MS && n->target == target && n->claim == claim
            && (!found || n->ms >= found->ms)) {
            found = n;
        }
    }

    return found;
}

static void add_hit_note(struct notes* notes, int target, int claim, int counted, int64_t now) {
    notes->note[notes->next++ % NOTES] = (struct note){now, target, claim, counted};
}

/* This console's own copy of a shot hit its player. Returns whether that counts. */
static int own_hit(struct shooter* from, int weapon, int target) {
    const int64_t now = mp_net_host_ms();
    const int counts = !from->claims || from->late;
    struct notes* notes = &from->notes[weapon];
    struct note* claim = find_note(notes, target, 1, now);

    /* Here the claims are fewer than the hits. */
    if (is_stream(weapon)) {
        if (!counts || (claim && claim->counted && now - claim->ms < STREAM_MS)) {
            return 0;
        }
    } else if (claim) {
        const int done = claim->counted;

        claim->ms = 0;
        return !done;
    }

    add_hit_note(notes, target, 0, counts, now);

    return counts;
}

/* Decides about a hit of `source` on `moby`. `c` holds its damage, push and flags. */
static int queue_hit(const struct mp_hits_map* map, gaddr moby, gaddr source, struct claim* c) {
    gaddr targets[2];
    const int count = srv.state_repeat ? targets_of(moby, targets) : 0;
    int weapon = -1;
    gaddr here = 0; /* the first of them on this console */
    const gaddr shooter = count ? find_shooter(map, targets[0], source, &weapon) : 0;

    if (!shooter || !is_direct(weapon)) {
        return 1;
    }

    const int shooter_here = GREF(uint8_t, shooter + HERO_IS_LOCAL);
    int32_t told = 0;

    for (int i = 0; i < count; i++) {
        const gaddr net = GREF(gaddr, targets[i] + HERO_NET);
        const member* m = net ? mp_net_room_member_at(GREF(int32_t, net)) : NULL;

        if (GREF(uint8_t, targets[i] + HERO_IS_LOCAL)) {
            here = here ? here : targets[i];
        } else if (shooter_here && m && m->id != told) {
            /* Two riders of one console need one claim. */
            told = m->id;
            claim_hit(m->id, targets[i], moby, shooter, weapon, *c);
        }
    }

    const int slot = GREF(int32_t, shooter + HERO_SLOT);
    const int target = here ? GREF(int32_t, here + HERO_SLOT) : -1;

    if (shooter_here || target < 0 || slot < 0 || slot >= ROOM_MAX) {
        return 1;
    }

    hits.from[slot].source[weapon] = source;

    return own_hit(&hits.from[slot], weapon, target);
}

int rac3_mp_hits_queue(const struct mp_hits_map* map, gaddr moby, gaddr record) {
    struct claim c = {
        .what = GREF(int32_t, record + RECORD_PUSHED) & CLAIM_PUSHED,
        .flags = GREF(uint32_t, record + RECORD_FLAGS),
        .damage = GREF(float, record + RECORD_DAMAGE),
        .power = GREF(float, record + RECORD_POWER),
    };

    memcpy(c.kind, G(record + RECORD_KIND), sizeof c.kind);
    memcpy(c.push, G(record + RECORD_PUSH), sizeof c.push);

    return queue_hit(map, moby, GREF(gaddr, record + RECORD_SOURCE), &c);
}

int rac3_mp_hits_add(
    const struct mp_hits_map* map, gaddr moby, gaddr source, int flags, gaddr push, float damage
) {
    struct claim c = {.flags = (uint32_t)flags, .damage = damage, .power = damage};

    memcpy(c.push, G(push), sizeof c.push);
    c.what = hypotf(hypotf(c.push[0], c.push[1]), c.push[2]) > 0.0001f ? CLAIM_PUSHED : 0;

    return queue_hit(map, moby, source, &c);
}

int rac3_mp_hits_valid(const uint8_t* body, size_t length) {
    struct claim c;

    if (length != sizeof c) {
        return 0;
    }

    memcpy(&c, body, sizeof c);

    if (!is_direct(c.weapon)) {
        return 0;
    }

    const int most = is_stream(c.weapon) && c.what & CLAIM_VEHICLE ? STREAM_HITS : 1;
    int ok = c.target < ROOM_MAX && c.shooter < ROOM_MAX && c.target != c.shooter
             && c.what <= (CLAIM_PUSHED | CLAIM_VEHICLE) && !(c.flags & ~HIT_FLAGS) && c.damage > 0
             && c.damage < most * k_limits[c.weapon].damage + 0.01f && isfinite(c.power);

    for (int i = 0; i < 4; i++) {
        ok = ok && isfinite(c.push[i]) && fabsf(c.push[i]) < 10000.0f;
    }

    for (int i = 0; i < 3; i++) {
        ok = ok && c.seen[i] >= 0 && c.seen[i] <= 1024.0f;
    }

    return ok;
}

/* Whether a player shoots no faster than the weapon can. */
static int in_rate(int shooter, int weapon) {
    struct notes* notes = &hits.from[shooter].notes[weapon];
    const int64_t now = mp_net_host_ms();
    const float since = (float)(now - notes->claims_ms) * 0.001f;

    if (!notes->claims_ms || since * k_limits[weapon].rate > k_limits[weapon].burst) {
        notes->claims_left = k_limits[weapon].burst;
    } else {
        notes->claims_left =
            fminf(notes->claims_left + since * k_limits[weapon].rate, k_limits[weapon].burst);
    }

    notes->claims_ms = now;

    if (notes->claims_left < 1) {
        return 0;
    }

    notes->claims_left--;

    return 1;
}

static int is_local(int slot) {
    const gaddr player = mp_net_map_player(slot);

    return player && GREF(uint8_t, player + HERO_IS_LOCAL);
}

void rac3_mp_hits_receive(const uint8_t* body, size_t length) {
    struct claim c;

    if (!rac3_mp_hits_valid(body, length)) {
        return;
    }

    memcpy(&c, body, sizeof c);

    /* A full list is a flood. */
    if (hits.count < PENDING && is_local(c.target) && in_rate(c.shooter, c.weapon)) {
        hits.pending[hits.count++] = c;
    }
}

static float distance(const float* a, const float* b) {
    return hypotf(hypotf(a[0] - b[0], a[1] - b[1]), a[2] - b[2]);
}

/* How many frames ago the player was where the shooter saw it, or -1. */
static int seen_ago(int slot, const float* seen) {
    const uint32_t now = hits.was[slot].frame;

    for (uint32_t ago = 0; ago < HISTORY && ago < now; ago++) {
        if (distance(hits.was[slot].at[(now - ago) % HISTORY], seen) < NEAR) {
            return (int)ago;
        }
    }

    return -1;
}

/* Does the claim's damage to the player. */
static void hurt(
    const struct mp_hits_map* map, gaddr player, gaddr shooter, const struct claim* c
) {
    const gaddr vehicle = GREF(gaddr, player + HERO_VEHICLE);
    const gaddr moby =
        GREF(gaddr, c->what & CLAIM_VEHICLE ? vehicle + VEHICLE_MOBY : player + HERO_MOBY);
    const struct shooter* from = &hits.from[c->shooter];
    gaddr source = from->source[c->weapon];
    int weapon = -1;
    uint8_t saved[RECORD_BYTES];

    /* The weapon's moby, when this console knows it. The shooter's body has the same owner. */
    if (!source || find_shooter(map, player, source, &weapon) != shooter || weapon != c->weapon) {
        source = GREF(gaddr, shooter + HERO_MOBY);
    }

    memcpy(saved, G(RECORD_PLACE), sizeof saved);
    memset(G(RECORD_PLACE), 0, RECORD_BYTES);
    memcpy(G(RECORD_PLACE + RECORD_PUSH), c->push, sizeof c->push);
    memcpy(G(RECORD_PLACE + RECORD_KIND), c->kind, sizeof c->kind);
    GREF(gaddr, RECORD_PLACE + RECORD_SOURCE) = source;
    GREF(uint32_t, RECORD_PLACE + RECORD_FLAGS) = c->flags;
    GREF(float, RECORD_PLACE + RECORD_DAMAGE) = c->damage;
    GREF(int32_t, RECORD_PLACE + RECORD_PUSHED) = c->what & CLAIM_PUSHED;
    GREF(float, RECORD_PLACE + RECORD_POWER) = c->power;
    hits.credit = source;
    hits.credit_weapon[c->target] = c->weapon;
    map->queue(moby, RECORD_PLACE);
    memcpy(G(RECORD_PLACE), saved, sizeof saved);
}

/* Whether a claim comes too late to count, and with it the next ones. */
static int too_late(struct shooter* from, int own, int ago) {
    if (ago >= 0 && ago <= LATE) {
        return from->late && --from->late;
    }

    from->late = TRUST_AGAIN;

    return own || ago < 0 || ago > LATE_FOR_ONE;
}

/* Decides about a claim. Returns why it does not count, or NULL. */
static const char* judge(const struct claim* c, gaddr player, gaddr shooter, int ago) {
    struct shooter* from = &hits.from[c->shooter];
    struct notes* notes = &from->notes[c->weapon];
    const int64_t now = mp_net_host_ms();
    /* Until now this console did its own hits of that shooter. */
    const int own = !from->claims || from->late;

    if (!shooter || GREF(uint8_t, shooter + HERO_IS_LOCAL)) {
        return "shooter";
    }

    from->claims = 1;

    if ((c->what & CLAIM_VEHICLE) && !GREF(gaddr, player + HERO_VEHICLE)) {
        return "no vehicle";
    }

    if (c->weapon == HIT_WRENCH
        && distance((const float*)G(shooter + HERO_POSITION), c->seen) > WRENCH_REACH) {
        return "reach";
    }

    const int late = too_late(from, own, ago);
    struct note* hit = find_note(notes, c->target, 0, now);

    if (is_stream(c->weapon)) {
        if (hit && now - hit->ms < STREAM_MS) {
            return "done";
        }
    } else if (hit) {
        /* This console saw the hit too. It counted then, or it waited for this claim. */
        hit->ms = 0;
        return hit->counted ? "done" : NULL;
    }

    add_hit_note(notes, c->target, 1, !late, now);

    return late ? "late" : NULL;
}

void rac3_mp_hits_update(const struct mp_hits_map* map, gaddr player) {
    const int slot = GREF(int32_t, player + HERO_SLOT);

    if (slot < 0 || slot >= ROOM_MAX || !GREF(uint8_t, player + HERO_IS_LOCAL)) {
        return;
    }

    const uint32_t frame = ++hits.was[slot].frame;

    memcpy(hits.was[slot].at[frame % HISTORY], G(player + HERO_POSITION), 3 * sizeof(float));
    hits.credit = 0;

    /* What this player hit since its last claims. */
    for (int i = 0; i < STREAMS; i++) {
        struct stream* s = &hits.streams[i];
        const int64_t now = mp_net_host_ms();

        if (s->waiting && s->claim.shooter == slot && now - s->sent_ms >= STREAM_MS) {
            send_stream(s, now);
        }
    }

    unsigned still = 0;
    int vehicle_hit = 0, by = 0;

    for (unsigned i = 0; i < hits.count; i++) {
        const struct claim c = hits.pending[i];
        const int from = c.shooter << 8 | c.weapon;

        /* The game keeps only the strongest hit of a frame. A player is safe for a while after it
         * anyway. A vehicle is not, so the next claim waits for the next frame, unless it is of the
         * same shot: a shotgun hits twice from close by. */
        const int waits =
            vehicle_hit && c.what & CLAIM_VEHICLE && (from != by || c.weapon != HIT_SHOTGUN);

        if (c.target != slot || waits) {
            hits.pending[still++] = c;
            continue;
        }

        const gaddr shooter = mp_net_map_player(c.shooter);
        const int ago = seen_ago(slot, c.seen);
        const char* refused = judge(&c, player, shooter, ago);

        if (!refused) {
            vehicle_hit |= c.what & CLAIM_VEHICLE;
            by = from;
            hurt(map, player, shooter, &c);
        }

        if (mp_net_log()) {
            rac3_mp_log(
                "[info] rac3: claim from=%d to=%d weapon=%d damage=%.2f ago=%d %s\n",
                c.shooter,
                c.target,
                c.weapon,
                (double)c.damage,
                ago,
                refused ? refused : "counts"
            );
        }
    }

    hits.count = still;
}

void rac3_mp_hits_credit(gaddr player, gaddr source) {
    const int slot = GREF(int32_t, player + HERO_SLOT);

    /* The shooter's body does not say which weapon it was. */
    if (hits.credit && source == hits.credit && slot >= 0 && slot < ROOM_MAX) {
        GREF(int32_t, player + HERO_WEAPON) = hits.credit_weapon[slot];
    }
}
