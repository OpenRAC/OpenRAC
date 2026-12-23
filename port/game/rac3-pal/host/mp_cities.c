/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The city list: the hub's game servers as the game's cities (its "locations"), and the city the
 * game picked. The game shows one line per city on its city select screen; here each is a game
 * server approved in the launcher or listed by the hub, with its region.
 *
 * Owns the table of region names. The list itself lives in `lobby` (mp_lobby.c); the hub's
 * PACKET_SERVERS and PACKET_REGIONS fill it (mp_packets.c). */

#include "mp_city_status.h"
#include "mp_net_internal.h"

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

/* The launcher's snapshot is immutable for a play. A hub login can also use its approvals,
 * but a hub watch must never overwrite the key to which a player gave consent. */
static net_city approved[NET_CITIES];
static int approved_count;
static int have_status;

/* Report the current list length, independent of the selected slot. */
int mp_city_status_count(void) {
    return lobby.regions_count;
}

/* A hub row can reuse the reviewed sample for its exact endpoint. */
int mp_city_status_read(int row, mp_city_status* result) {
    if (!result || row < 0 || row >= lobby.regions_count || row >= NET_CITIES) {
        return 0;
    }
    const net_city* city = &lobby.regions[row];
    const char* host = city->host[0] ? city->host : net_login.host;
    *result = (mp_city_status){city->name, city->server, host, city->port, city->players, -1, 0};
    for (int i = 0; have_status && i < approved_count; i++) {
        const net_city* sample = &approved[i];
        if (sample->port == city->port && !strcmp(sample->host, host)
            && (!city->key[0] || !strcmp(city->key, sample->key))) {
            result->locked = sample->locked;
            result->ping_ms = sample->ping_ms;
            break;
        }
    }
    return 1;
}

/* Read a complete field. Truncating a host or a fingerprint can redirect a login. */
static int catalog_field(const char** cursor, char* out, size_t size, int last) {
    const char* text = *cursor;
    size_t n = 0;
    while (text[n] && text[n] != '\n' && text[n] != '\t') {
        if (n + 1 >= size || text[n] < ' ' || text[n] > '~') {
            return 0;
        }
        n++;
    }
    if ((text[n] == '\t') == last) {
        return 0;
    }
    memcpy(out, text, n);
    out[n] = 0;
    *cursor = text + n + !last;
    return 1;
}

/* Catalog v1 uses unsigned decimal fields, including a zero-based slot. */
static int catalog_number(const char** cursor, int last) {
    char number[6];
    if (!catalog_field(cursor, number, sizeof number, last) || !number[0]
        || strspn(number, "0123456789") != strlen(number)) {
        return -1;
    }
    return atoi(number);
}

static int catalog_hash(const char** cursor, char out[65]) {
    return catalog_field(cursor, out, 65, 0) && strspn(out, "0123456789abcdef") == 64;
}

/* Require the whole table, unique keys, unique slots and an existing first city.
 * An invalid catalog must not fall through to another server or send it a proof. */
static int read_catalog(const char* text, net_city* rows, int* length, int* first) {
    *length = 0;
    *first = -1;
    if (!text) {
        return 1;
    }
    if (catalog_number(&text, 0) != 1) {
        return 0;
    }
    const int selected = catalog_number(&text, 1);
    if (selected < 0 || selected > NET_CITIES) {
        return 0;
    }
    int picked = -1;
    int count = 0;
    while (*text) {
        if (*text++ != '\n' || count == NET_CITIES) {
            return 0;
        }
        net_city* city = &rows[count];
        memset(city, 0, sizeof *city);
        city->id = catalog_number(&text, 0) + 1;
        if (city->id <= 0 || city->id > NET_CITIES
            || !catalog_field(&text, city->host, sizeof city->host, 0) || !city->host[0]
            || strspn(
                   city->host, "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.:-"
               ) != strlen(city->host)) {
            return 0;
        }
        city->port = catalog_number(&text, 0);
        if (city->port < 1 || city->port > 65535 || !catalog_hash(&text, city->key)
            || !catalog_hash(&text, city->policy) || !catalog_field(&text, city->name, 6, 0)
            || !city->name[0]
            || strspn(city->name, "ABCDEFGHIJKLMNOPQRSTUVWXYZ") != strlen(city->name)
            || !catalog_field(&text, city->server, 33, 1)) {
            return 0;
        }
        for (int j = 0; j < count; j++) {
            if (city->id == rows[j].id || !strcmp(city->key, rows[j].key)
                || (city->port == rows[j].port && !strcmp(city->host, rows[j].host))) {
                return 0;
            }
        }
        if (city->id == selected) {
            picked = count;
        }
        count++;
    }
    if (selected && picked < 0) {
        return 0;
    }
    *length = count;
    *first = picked;
    return 1;
}

/* The network setup page precedes login. Preview its actual destination without
 * changing any live session or replacing the active policy table. */
int mp_net_catalog_host(const char* text, char* host, size_t size) {
    net_city rows[NET_CITIES];
    int count, picked;
    if (!read_catalog(text, rows, &count, &picked) || picked < 0) {
        return 0;
    }
    snprintf(host, size, "%s", rows[picked].host);
    return 1;
}

/* Reviewed favourites can be probed without altering a login or its accepted policy. */
const net_city* mp_net_favourites(int* count) {
    *count = approved_count;
    return approved;
}

/* Each sidecar row must match its catalogue slot and pinned key. */
static int city_status(const char* text, net_city* cities, int length) {
    if (!text) {
        return 1;
    }
    if (catalog_number(&text, 1) != 1) {
        return 0;
    }
    for (int i = 0; i < length; i++) {
        char hash[65];
        if (*text++ != '\n' || catalog_number(&text, 0) + 1 != cities[i].id
            || !catalog_hash(&text, hash) || strcmp(hash, cities[i].key)) {
            return 0;
        }
        cities[i].locked = catalog_number(&text, 0);
        cities[i].ping_ms = catalog_number(&text, 1);
        if ((unsigned)cities[i].locked > 1 || (unsigned)cities[i].ping_ms > 65535) {
            return 0;
        }
    }
    return !*text;
}

/* Only matching status rows can describe a reviewed catalogue. */
int mp_net_catalog_load(const char* text) {
    mp_servers_close();
    int picked;
    net_login.catalog = net_login.catalog_session = 0;
    const char* metadata = text ? openrac_env_string("OPENRAC_SERVER_STATUS") : NULL;
    have_status = 0;
    if (!read_catalog(text, approved, &approved_count, &picked)
        || !city_status(metadata, approved, approved_count)) {
        approved_count = 0;
        return 0;
    }
    have_status = metadata != NULL;
    const int count = approved_count;
    const int selected = picked < 0 ? 0 : approved[picked].id;
    if (selected) {
        memcpy(lobby.regions, approved, (size_t)count * sizeof approved[0]);
        lobby.regions_count = count;
        net_login.catalog = 1;
        net_login.picked = picked;
        net_login.tried_ms = 0;
        mp_net_city_snapshot();
    }
    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: catalog count=%d selected=%d\n", count, selected);
    }
    return 1;
}

/* A game service appends its policy after the eight-byte resume token. A catalog
 * login always requires this extension. Older offers are valid on the legacy routes. */
int mp_net_policy_ok(const char* key, reader offer) {
    if (offer.n == 0 || offer.n == OFFER_RESUME_BYTES) {
        return !net_login.catalog;
    }
    if (!key || offer.n != OFFER_RESUME_BYTES + OFFER_POLICY_BYTES) {
        return 0;
    }
    offer.p += OFFER_RESUME_BYTES;
    offer.n -= OFFER_RESUME_BYTES;
    if (mp_net_rd_u16(&offer) != 64) {
        return 0;
    }
    for (int i = 0; i < approved_count; i++) {
        if (!strcmp(key, approved[i].key)) {
            return !memcmp(offer.p, approved[i].policy, offer.n);
        }
    }
    return 0;
}

/* func_L39_006C87E8 keeps the highlighted LocationID across a list refresh. Reserve
 * surviving IDs first. Only then may a new server occupy a vacated filter bit. */
void mp_net_city_snapshot(void) {
    int32_t ids[NET_CITIES] = {0};
    for (int i = 0; i < lobby.regions_count; i++) {
        const int32_t id = lobby.regions[i].id;
        if (net_login.catalog) {
            ids[id - 1] = id;
        } else if (id < 0) {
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
            for (int j = 0; j < NET_CITIES; j++) {
                if (!lobby.city_ids[j]) {
                    lobby.city_ids[j] = lobby.regions[i].id;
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
