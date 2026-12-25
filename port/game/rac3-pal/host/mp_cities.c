/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The city list: the hub's game servers as the game's cities (its "locations"), and the city the
 * game picked. The game shows one line per city on its city select screen; here each is a game
 * server the hub lists or the player added (mp_known.c), with its region.
 *
 * Owns the table of region names. The list itself lives in `lobby` (mp_lobby.c); the hub's
 * PACKET_SERVERS and PACKET_REGIONS fill it (mp_packets.c). */

#include "mp_known.h"
#include "mp_net_internal.h"
#include "mp_rules.h"
#include "mpui/words.h"

/* ---- What the city list shows: the game server's name and its region ---- */

/* The region codes game servers register with (Server REGION: every ISO 3166-1 alpha-2 code, then
 * EU and LOCAL, in the Server's Regions.java order), each with a short label (ISO alpha-3) and the
 * name the game shows, in plain ASCII for the game's font. The same list as the rac1/rac2
 * multiplayer mod's (openrac-mods multiplayer/src/regions.cpp). A code not listed is shown as it
 * came. */
static const struct {
    const char* code;
    const char* label;
    const char* name;
} NET_REGION_NAMES[] = {
    // clang-format off
    {"AD", "AND", "Andorra"},
    {"AE", "ARE", "United Arab Emirates"},
    {"AF", "AFG", "Afghanistan"},
    {"AG", "ATG", "Antigua and Barbuda"},
    {"AI", "AIA", "Anguilla"},
    {"AL", "ALB", "Albania"},
    {"AM", "ARM", "Armenia"},
    {"AO", "AGO", "Angola"},
    {"AQ", "ATA", "Antarctica"},
    {"AR", "ARG", "Argentina"},
    {"AS", "ASM", "American Samoa"},
    {"AT", "AUT", "Austria"},
    {"AU", "AUS", "Australia"},
    {"AW", "ABW", "Aruba"},
    {"AX", "ALA", "Aland Islands"},
    {"AZ", "AZE", "Azerbaijan"},
    {"BA", "BIH", "Bosnia and Herzegovina"},
    {"BB", "BRB", "Barbados"},
    {"BD", "BGD", "Bangladesh"},
    {"BE", "BEL", "Belgium"},
    {"BF", "BFA", "Burkina Faso"},
    {"BG", "BGR", "Bulgaria"},
    {"BH", "BHR", "Bahrain"},
    {"BI", "BDI", "Burundi"},
    {"BJ", "BEN", "Benin"},
    {"BL", "BLM", "St. Barthelemy"},
    {"BM", "BMU", "Bermuda"},
    {"BN", "BRN", "Brunei"},
    {"BO", "BOL", "Bolivia"},
    {"BQ", "BES", "Caribbean Netherlands"},
    {"BR", "BRA", "Brazil"},
    {"BS", "BHS", "Bahamas"},
    {"BT", "BTN", "Bhutan"},
    {"BV", "BVT", "Bouvet Island"},
    {"BW", "BWA", "Botswana"},
    {"BY", "BLR", "Belarus"},
    {"BZ", "BLZ", "Belize"},
    {"CA", "CAN", "Canada"},
    {"CC", "CCK", "Cocos (Keeling) Islands"},
    {"CD", "COD", "Congo - Kinshasa"},
    {"CF", "CAF", "Central African Republic"},
    {"CG", "COG", "Congo - Brazzaville"},
    {"CH", "CHE", "Switzerland"},
    {"CI", "CIV", "Cote d'Ivoire"},
    {"CK", "COK", "Cook Islands"},
    {"CL", "CHL", "Chile"},
    {"CM", "CMR", "Cameroon"},
    {"CN", "CHN", "China"},
    {"CO", "COL", "Colombia"},
    {"CR", "CRI", "Costa Rica"},
    {"CU", "CUB", "Cuba"},
    {"CV", "CPV", "Cape Verde"},
    {"CW", "CUW", "Curacao"},
    {"CX", "CXR", "Christmas Island"},
    {"CY", "CYP", "Cyprus"},
    {"CZ", "CZE", "Czechia"},
    {"DE", "DEU", "Germany"},
    {"DJ", "DJI", "Djibouti"},
    {"DK", "DNK", "Denmark"},
    {"DM", "DMA", "Dominica"},
    {"DO", "DOM", "Dominican Republic"},
    {"DZ", "DZA", "Algeria"},
    {"EC", "ECU", "Ecuador"},
    {"EE", "EST", "Estonia"},
    {"EG", "EGY", "Egypt"},
    {"EH", "ESH", "Western Sahara"},
    {"ER", "ERI", "Eritrea"},
    {"ES", "ESP", "Spain"},
    {"ET", "ETH", "Ethiopia"},
    {"FI", "FIN", "Finland"},
    {"FJ", "FJI", "Fiji"},
    {"FK", "FLK", "Falkland Islands"},
    {"FM", "FSM", "Micronesia"},
    {"FO", "FRO", "Faroe Islands"},
    {"FR", "FRA", "France"},
    {"GA", "GAB", "Gabon"},
    {"GB", "GBR", "United Kingdom"},
    {"GD", "GRD", "Grenada"},
    {"GE", "GEO", "Georgia"},
    {"GF", "GUF", "French Guiana"},
    {"GG", "GGY", "Guernsey"},
    {"GH", "GHA", "Ghana"},
    {"GI", "GIB", "Gibraltar"},
    {"GL", "GRL", "Greenland"},
    {"GM", "GMB", "Gambia"},
    {"GN", "GIN", "Guinea"},
    {"GP", "GLP", "Guadeloupe"},
    {"GQ", "GNQ", "Equatorial Guinea"},
    {"GR", "GRC", "Greece"},
    {"GS", "SGS", "South Georgia and South Sandwich Islands"},
    {"GT", "GTM", "Guatemala"},
    {"GU", "GUM", "Guam"},
    {"GW", "GNB", "Guinea-Bissau"},
    {"GY", "GUY", "Guyana"},
    {"HK", "HKG", "Hong Kong SAR China"},
    {"HM", "HMD", "Heard and McDonald Islands"},
    {"HN", "HND", "Honduras"},
    {"HR", "HRV", "Croatia"},
    {"HT", "HTI", "Haiti"},
    {"HU", "HUN", "Hungary"},
    {"ID", "IDN", "Indonesia"},
    {"IE", "IRL", "Ireland"},
    {"IL", "ISR", "Israel"},
    {"IM", "IMN", "Isle of Man"},
    {"IN", "IND", "India"},
    {"IO", "IOT", "British Indian Ocean Territory"},
    {"IQ", "IRQ", "Iraq"},
    {"IR", "IRN", "Iran"},
    {"IS", "ISL", "Iceland"},
    {"IT", "ITA", "Italy"},
    {"JE", "JEY", "Jersey"},
    {"JM", "JAM", "Jamaica"},
    {"JO", "JOR", "Jordan"},
    {"JP", "JPN", "Japan"},
    {"KE", "KEN", "Kenya"},
    {"KG", "KGZ", "Kyrgyzstan"},
    {"KH", "KHM", "Cambodia"},
    {"KI", "KIR", "Kiribati"},
    {"KM", "COM", "Comoros"},
    {"KN", "KNA", "St. Kitts and Nevis"},
    {"KP", "PRK", "North Korea"},
    {"KR", "KOR", "South Korea"},
    {"KW", "KWT", "Kuwait"},
    {"KY", "CYM", "Cayman Islands"},
    {"KZ", "KAZ", "Kazakhstan"},
    {"LA", "LAO", "Laos"},
    {"LB", "LBN", "Lebanon"},
    {"LC", "LCA", "St. Lucia"},
    {"LI", "LIE", "Liechtenstein"},
    {"LK", "LKA", "Sri Lanka"},
    {"LR", "LBR", "Liberia"},
    {"LS", "LSO", "Lesotho"},
    {"LT", "LTU", "Lithuania"},
    {"LU", "LUX", "Luxembourg"},
    {"LV", "LVA", "Latvia"},
    {"LY", "LBY", "Libya"},
    {"MA", "MAR", "Morocco"},
    {"MC", "MCO", "Monaco"},
    {"MD", "MDA", "Moldova"},
    {"ME", "MNE", "Montenegro"},
    {"MF", "MAF", "St. Martin"},
    {"MG", "MDG", "Madagascar"},
    {"MH", "MHL", "Marshall Islands"},
    {"MK", "MKD", "North Macedonia"},
    {"ML", "MLI", "Mali"},
    {"MM", "MMR", "Myanmar (Burma)"},
    {"MN", "MNG", "Mongolia"},
    {"MO", "MAC", "Macao SAR China"},
    {"MP", "MNP", "Northern Mariana Islands"},
    {"MQ", "MTQ", "Martinique"},
    {"MR", "MRT", "Mauritania"},
    {"MS", "MSR", "Montserrat"},
    {"MT", "MLT", "Malta"},
    {"MU", "MUS", "Mauritius"},
    {"MV", "MDV", "Maldives"},
    {"MW", "MWI", "Malawi"},
    {"MX", "MEX", "Mexico"},
    {"MY", "MYS", "Malaysia"},
    {"MZ", "MOZ", "Mozambique"},
    {"NA", "NAM", "Namibia"},
    {"NC", "NCL", "New Caledonia"},
    {"NE", "NER", "Niger"},
    {"NF", "NFK", "Norfolk Island"},
    {"NG", "NGA", "Nigeria"},
    {"NI", "NIC", "Nicaragua"},
    {"NL", "NLD", "Netherlands"},
    {"NO", "NOR", "Norway"},
    {"NP", "NPL", "Nepal"},
    {"NR", "NRU", "Nauru"},
    {"NU", "NIU", "Niue"},
    {"NZ", "NZL", "New Zealand"},
    {"OM", "OMN", "Oman"},
    {"PA", "PAN", "Panama"},
    {"PE", "PER", "Peru"},
    {"PF", "PYF", "French Polynesia"},
    {"PG", "PNG", "Papua New Guinea"},
    {"PH", "PHL", "Philippines"},
    {"PK", "PAK", "Pakistan"},
    {"PL", "POL", "Poland"},
    {"PM", "SPM", "St. Pierre and Miquelon"},
    {"PN", "PCN", "Pitcairn Islands"},
    {"PR", "PRI", "Puerto Rico"},
    {"PS", "PSE", "Palestinian Territories"},
    {"PT", "PRT", "Portugal"},
    {"PW", "PLW", "Palau"},
    {"PY", "PRY", "Paraguay"},
    {"QA", "QAT", "Qatar"},
    {"RE", "REU", "Reunion"},
    {"RO", "ROU", "Romania"},
    {"RS", "SRB", "Serbia"},
    {"RU", "RUS", "Russia"},
    {"RW", "RWA", "Rwanda"},
    {"SA", "SAU", "Saudi Arabia"},
    {"SB", "SLB", "Solomon Islands"},
    {"SC", "SYC", "Seychelles"},
    {"SD", "SDN", "Sudan"},
    {"SE", "SWE", "Sweden"},
    {"SG", "SGP", "Singapore"},
    {"SH", "SHN", "St. Helena"},
    {"SI", "SVN", "Slovenia"},
    {"SJ", "SJM", "Svalbard and Jan Mayen"},
    {"SK", "SVK", "Slovakia"},
    {"SL", "SLE", "Sierra Leone"},
    {"SM", "SMR", "San Marino"},
    {"SN", "SEN", "Senegal"},
    {"SO", "SOM", "Somalia"},
    {"SR", "SUR", "Suriname"},
    {"SS", "SSD", "South Sudan"},
    {"ST", "STP", "Sao Tome and Principe"},
    {"SV", "SLV", "El Salvador"},
    {"SX", "SXM", "Sint Maarten"},
    {"SY", "SYR", "Syria"},
    {"SZ", "SWZ", "Eswatini"},
    {"TC", "TCA", "Turks and Caicos Islands"},
    {"TD", "TCD", "Chad"},
    {"TF", "ATF", "French Southern Territories"},
    {"TG", "TGO", "Togo"},
    {"TH", "THA", "Thailand"},
    {"TJ", "TJK", "Tajikistan"},
    {"TK", "TKL", "Tokelau"},
    {"TL", "TLS", "Timor-Leste"},
    {"TM", "TKM", "Turkmenistan"},
    {"TN", "TUN", "Tunisia"},
    {"TO", "TON", "Tonga"},
    {"TR", "TUR", "Turkiye"},
    {"TT", "TTO", "Trinidad and Tobago"},
    {"TV", "TUV", "Tuvalu"},
    {"TW", "TWN", "Taiwan"},
    {"TZ", "TZA", "Tanzania"},
    {"UA", "UKR", "Ukraine"},
    {"UG", "UGA", "Uganda"},
    {"UM", "UMI", "U.S. Outlying Islands"},
    {"US", "USA", "United States"},
    {"UY", "URY", "Uruguay"},
    {"UZ", "UZB", "Uzbekistan"},
    {"VA", "VAT", "Vatican City"},
    {"VC", "VCT", "St. Vincent and Grenadines"},
    {"VE", "VEN", "Venezuela"},
    {"VG", "VGB", "British Virgin Islands"},
    {"VI", "VIR", "U.S. Virgin Islands"},
    {"VN", "VNM", "Vietnam"},
    {"VU", "VUT", "Vanuatu"},
    {"WF", "WLF", "Wallis and Futuna"},
    {"WS", "WSM", "Samoa"},
    {"YE", "YEM", "Yemen"},
    {"YT", "MYT", "Mayotte"},
    {"ZA", "ZAF", "South Africa"},
    {"ZM", "ZMB", "Zambia"},
    {"ZW", "ZWE", "Zimbabwe"},
    {"EU", "EU", "Europe"},
    {"LOCAL", "LAN", "Local network"},
    // clang-format on
};

/* Returns nonzero when `a` and `b` are the same text, the case of ASCII letters ignored. */
static int net_same_text(const char* a, const char* b) {
    /* The texts are compared a character at a time, letters folded to upper case. */
    for (; *a != 0 && *b != 0; a++, b++) {
        const int x = *a >= 'a' && *a <= 'z' ? *a - 32 : *a;
        const int y = *b >= 'a' && *b <= 'z' ? *b - 32 : *b;

        /* The first different character ends the match. */
        if (x != y) {
            return 0;
        }
    }

    return *a == *b;
}

/* Region CODE's row of NET_REGION_NAMES, -1 when it is not listed. */
static int net_region(const char* code) {
    /* The table is searched in order; it is read only when the city list is built. */
    for (size_t i = 0; i < sizeof NET_REGION_NAMES / sizeof NET_REGION_NAMES[0]; i++) {
        /* Region codes are matched without regard to case. */
        if (net_same_text(code, NET_REGION_NAMES[i].code)) {
            return (int)i;
        }
    }

    return -1;
}

/* City K as the game shows it, at most MAX characters (NET_CITY_TEXT or NET_CITY_LONG_TEXT):
 * "<server name> (<region>)", or the region alone when the server has no name. A long one gives
 * the region's short label ("USA") in place of its name, then shortens the server's name. */
void mp_net_city_text(int k, int max, char* out, size_t size) {
    const char* code = lobby.regions[k].name;
    const int row = net_region(code);
    const char* region = row >= 0 ? NET_REGION_NAMES[row].name : code;
    const char* label = row >= 0 ? NET_REGION_NAMES[row].label : code;
    const char* server = lobby.regions[k].server;
    const int length = (int)strlen(server);
    char text[NET_CITY_LONG_TEXT + 1];

    /* A server with no name shows its region alone, in full when it fits. */
    if (server[0] == 0) {
        snprintf(text, sizeof text, "%.*s", max, (int)strlen(region) <= max ? region : label);
    } else if (length + (int)strlen(region) + 3 <= max) {
        snprintf(text, sizeof text, "%s (%s)", server, region);
    } else {
        const int room = max - (int)strlen(label) - 3;

        /* Too little room is left for a useful part of the name, so the name alone is shown,
         * cut. */
        if (room < 4) {
            snprintf(text, sizeof text, "%.*s", max, server);
        } else {
            snprintf(text, sizeof text, "%.*s (%s)", room, server, label);
        }
    }

    snprintf(out, size, "%s", text);
}

/* ---- The player's own servers among the cities ---- */

/* The name and the region of a server whose owner set neither. */
#define LOCAL_NAME "LOCAL"
#define OFFICIAL_DOMAIN ".openrac.dev"

const char* mp_net_city_host(const net_city* city) {
    return city->host[0] ? city->host : net_login.host;
}

const char* mp_net_city_region(const net_city* city) {
    return net_same_text(city->name, LOCAL_NAME) ? "" : city->name;
}

int mp_net_city_own(const net_city* city) {
    return city->id >= OWN_CITY_FIRST;
}

void mp_net_address(char out[MP_ADDRESS_BYTES], const char* host, int port) {
    snprintf(out, MP_ADDRESS_BYTES, strchr(host, ':') ? "[%.253s]:%d" : "%.253s:%d", host, port);
}

int mp_net_official(const char* host) {
    const size_t length = strlen(host), domain = sizeof OFFICIAL_DOMAIN - 1;

    return length > domain && net_same_text(host + length - domain, OFFICIAL_DOMAIN);
}

void mp_net_server_name(const char* host, int port, const char* name, char out[64]) {
    if (name[0] && !net_same_text(name, LOCAL_NAME)) {
        snprintf(out, 64, "%s", name);
    } else if (mp_net_official(host)) {
        snprintf(out, 64, "%s", openrac_say("OpenRAC server"));
    } else {
        snprintf(out, 64, strchr(host, ':') ? "[%.50s]:%d" : "%.55s:%d", host, port);
    }
}

int mp_net_city_at(const char* host, int port) {
    for (int i = 0; i < lobby.regions_count; i++) {
        if (lobby.regions[i].port == port
            && net_same_text(mp_net_city_host(&lobby.regions[i]), host)) {
            return i;
        }
    }

    return -1;
}

int mp_net_first_city(void) {
    for (int i = 0; i < lobby.regions_count; i++) {
        if (!mp_net_city_own(&lobby.regions[i])) {
            return i;
        }
    }

    return 0;
}

int mp_net_hub_cities(void) {
    int count = 0;

    for (int i = 0; i < lobby.regions_count; i++) {
        count += !mp_net_city_own(&lobby.regions[i]);
    }

    return count;
}

/* Returns a new id for a city of the player's. */
static int32_t own_city_id(void) {
    static int32_t used;

    used = used == INT32_MAX - OWN_CITY_FIRST ? 1 : used + 1;

    return OWN_CITY_FIRST + used;
}

/* Lists `known` as a city. */
static void add_own_city(const mp_known_server* known) {
    if (lobby.regions_count == NET_CITIES) {
        return;
    }

    net_city* city = &lobby.regions[lobby.regions_count++];

    *city = (net_city){.id = own_city_id(), .port = known->port, .games = -1, .ping = -1};
    snprintf(city->host, sizeof city->host, "%s", known->host);
    snprintf(city->server, sizeof city->server, "%s", known->name);
}

void mp_net_own_cities(int all) {
    int count;
    const mp_known_server* known = mp_known(&count);

    /* The oldest first: one added later leaves the others their places in the game's list. Of all
     * the servers known, the newest that fit. */
    for (int i = (all && count > NET_CITIES ? NET_CITIES : count) - 1; i >= 0; i--) {
        if ((all || known[i].added) && mp_net_city_at(known[i].host, known[i].port) < 0) {
            add_own_city(&known[i]);
        }
    }

    mp_net_city_snapshot();
}

/* Gives the city `k` the id `id` in the game's list too, so its LocationID stays. */
static void rename_city(int k, int32_t id) {
    for (int i = 0; i < NET_CITIES; i++) {
        if (lobby.city_ids[i] == lobby.regions[k].id) {
            lobby.city_ids[i] = id;
        }
    }

    lobby.regions[k].id = id;
}

int mp_net_adopt_city(int32_t id, const char* host, int port) {
    const int k = mp_net_city_at(host[0] ? host : net_login.host, port);

    if (k < 0 || !mp_net_city_own(&lobby.regions[k])) {
        return -1;
    }

    rename_city(k, id);

    return k;
}

int mp_net_keep_city(int k) {
    net_city* city = &lobby.regions[k];

    if (!mp_known_added(mp_net_city_host(city), city->port)) {
        return 0;
    }

    rename_city(k, own_city_id());
    city->live = 0;

    return 1;
}

void mp_net_remove_city(int k) {
    memmove(
        &lobby.regions[k],
        &lobby.regions[k + 1],
        sizeof lobby.regions[0] * (size_t)(lobby.regions_count - k - 1)
    );
    lobby.regions_count--;

    /* The city picked and the one connected to are indices: they follow the rows that moved up. */
    if (net_login.picked == k) {
        mp_rules_close();
        net_login.picked = -2;
    } else if (net_login.picked > k) {
        net_login.picked--;
    }

    if (net_login.region == k) {
        net_login.region = -1;

        if (!room.in) {
            mp_net_srv_close();
            mp_net_lobby_forget_server();
        }
    } else if (net_login.region > k) {
        net_login.region--;
    }
}

/* A server's offer ends with the digest of its rules, after the eight-byte resume token. */
int mp_net_offer_policy(reader offer, char policy[65]) {
    policy[0] = 0;

    /* A server without rules has nothing to accept. */
    if (offer.n == 0 || offer.n == OFFER_RESUME_BYTES) {
        return 1;
    }

    if (offer.n != OFFER_RESUME_BYTES + OFFER_POLICY_BYTES) {
        return 0;
    }

    offer.p += OFFER_RESUME_BYTES;
    offer.n -= OFFER_RESUME_BYTES;

    return mp_net_field(&offer, policy, 65) && strspn(policy, "0123456789abcdef") == 64;
}

/* func_L39_006C87E8 keeps the highlighted LocationID across a list refresh. Reserve
 * surviving IDs first. Only then may a new server occupy a vacated filter bit. */
void mp_net_city_snapshot(void) {
    int32_t ids[NET_CITIES] = {0};
    for (int i = 0; i < lobby.regions_count; i++) {
        const int32_t id = lobby.regions[i].id;

        if (id < 0) {
            ids[i] = id;
        } else {
            for (int j = 0; j < NET_CITIES; j++) {
                if (lobby.city_ids[j] == id) {
                    ids[j] = id;
                    break;
                }
            }
        }
    }
    memcpy(lobby.city_ids, ids, sizeof ids);
    lobby.city_count = lobby.regions_count;
    for (int i = 0; i < lobby.regions_count; i++) {
        if (mp_net_city_slot(i) < 0) {
            /* The player's own fill the list from its end: the hub's keep the places they have
             * without them. */
            const int own = mp_net_city_own(&lobby.regions[i]);

            for (int j = 0; j < NET_CITIES; j++) {
                int32_t* place = &lobby.city_ids[own ? NET_CITIES - 1 - j : j];

                if (!*place) {
                    *place = lobby.regions[i].id;
                    break;
                }
            }
        }
    }
}

/* The CY channel number and LocationID must describe the same server after a removal. */
int mp_net_city_slot(int k) {
    const int32_t id = lobby.regions[k].id;
    if (!lobby.city_count || id < 0) {
        return k;
    }
    for (int i = 0; i < NET_CITIES; i++) {
        if (lobby.city_ids[i] == id) {
            return i;
        }
    }
    return -1;
}
