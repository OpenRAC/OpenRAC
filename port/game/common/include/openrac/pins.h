/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The small filesystem part of the C transport, shared with the launcher's pin format. */
#ifndef OPENRAC_PINS_H
#define OPENRAC_PINS_H

#ifdef __cplusplus
extern "C" {
#endif

/* Checks an existing pin even after a switch to a public CA. Only a self-signed peer creates a
 * pin. The two hashes are lowercase hex. Returns a player-facing error, or NULL on success. */
const char* openrac_check_pin(const char* endpoint_hash, const char* leaf_hash, int self_signed);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_PINS_H */
