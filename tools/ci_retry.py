# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""
Network calls tried again in CI (forge.py, github_release.py): a lost name lookup, a refused or
broken connection, a busy server. A call that may have changed something on the server (a POST
that timed out or got a 5xx) is not sent twice; one that never reached it is. Waits come from
CI_RETRY_WAIT (seconds before the second try, default 10; then 3 and 6 times that).
"""

import errno
import http.client
import os
import re
import socket
import subprocess
import sys
import time
import urllib.error

BUSY = {429, 500, 502, 503, 504}

# What git prints when the network failed, not the request (an unknown ref, a refused push).
GIT_NETWORK = re.compile(
    r"Could not resolve host|Failed to connect|Connection (timed out|reset|refused)|Operation timed out"
    r"|RPC failed|early EOF|unexpected disconnect|The requested URL returned error: (429|5\d\d)"
    r"|TLS connection was non-properly terminated|SSL_ERROR|gnutls_handshake|schannel|CONNECT tunnel failed",
    re.IGNORECASE)


def waits():
    first = float(os.environ.get("CI_RETRY_WAIT") or 10)
    return [first, first * 3, first * 6]


def never_reached(error):
    """True when the request never got to the server: safe to send again whatever it does."""
    reason = getattr(error, "reason", error)
    return isinstance(reason, (socket.gaierror, ConnectionRefusedError)) or (
        isinstance(reason, OSError) and reason.errno in (errno.ENETUNREACH, errno.EHOSTUNREACH))


def call(what, attempt, idempotent):
    """ATTEMPT(), again after a network failure. IDEMPOTENT: sending it twice changes nothing more
    (GET, PUT, PATCH, DELETE); else only a call that never reached the server is sent again."""
    for wait in [*waits(), None]:
        try:
            return attempt()
        except urllib.error.HTTPError as error:
            if wait is None or not idempotent or error.code not in BUSY:
                raise
            why = f"HTTP {error.code}"
        except (urllib.error.URLError, OSError, http.client.HTTPException) as error:
            if wait is None or not (idempotent or never_reached(error)):
                raise
            why = str(getattr(error, "reason", error))
        print(f"{what}: {why}; again in {wait:g}s", file=sys.stderr)
        time.sleep(wait)
    return None  # not reached: the last try returns or raises


def git(command):
    """Runs git COMMAND (a list), again when it failed on the network. Its return code."""
    for wait in [*waits(), None]:
        done = subprocess.run(command, stderr=subprocess.PIPE, text=True, errors="replace")
        sys.stderr.write(done.stderr)
        if done.returncode == 0 or wait is None or not GIT_NETWORK.search(done.stderr):
            return done.returncode
        print(f"git: network failure; again in {wait:g}s", file=sys.stderr)
        time.sleep(wait)
    return 1  # not reached
