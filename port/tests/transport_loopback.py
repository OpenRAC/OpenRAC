# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Drive the C client against a local TLS 1.3 server using Mbed TLS's self-signed fixture."""

import hashlib
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import tempfile


def echo(peer):
    """Read the driver's byte pattern and echo irregular chunks."""
    expected = bytes(range(256)) * 256
    data = bytearray()
    while len(data) < len(expected):
        chunk = peer.recv(4096)
        assert chunk
        data.extend(chunk)
    assert data == expected
    for offset in range(0, len(data), 3179):
        peer.sendall(data[offset:offset + 3179])


def exchange(listener, context, home, mode):
    """Exercise the selected transport and confirm which handshakes resumed."""
    port = listener.getsockname()[1]
    with subprocess.Popen([sys.argv[1], str(port), mode], cwd=home) as client:
        for attempt in range(2 if mode == "tls" else 1):
            with listener.accept()[0] as raw:
                raw.settimeout(5)
                # A plaintext peer should see a ClientHello and no retry with application data.
                if mode == "reject":
                    with raw.makefile("rb") as reader:
                        assert reader.read(2) == b"\x16\x03"
                    raw.sendall(b"TLS required\r\n")
                elif mode == "plain":
                    echo(raw)
                elif mode == "issuer":
                    # A private server's unknown CA must not qualify for first-use trust.
                    # On Windows the client's close can reset the socket during the handshake.
                    try:
                        with context.wrap_socket(raw, server_side=True):
                            raise AssertionError("Accepted a leaf issued by an unknown CA")
                    except (ssl.SSLError, ConnectionResetError):
                        pass
                else:
                    with context.wrap_socket(raw, server_side=True) as peer:
                        assert peer.version() == "TLSv1.3"
                        assert peer.session_reused == (attempt == 1)
                        if mode in ("changed", "wrong-key"):
                            # Abruptly closing a rejected peer can reset the socket while
                            # OpenSSL is still writing its final handshake records.
                            try:
                                assert peer.recv(1) == b""
                            except (ConnectionResetError, BrokenPipeError):
                                pass
                        else:
                            echo(peer)
        assert client.wait(timeout=6) == 0


def test_transport():
    """First use, restart, changed pin, no downgrade and an explicit legacy endpoint."""
    fixtures = Path(sys.argv[2])
    cert = fixtures / "server5-selfsigned.crt"
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_3
    context.load_cert_chain(cert, fixtures / "server5.key")
    with tempfile.TemporaryDirectory() as home, socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen()
        listener.settimeout(5)
        key = hashlib.sha256(f"127.0.0.1:{listener.getsockname()[1]}".encode()).hexdigest()
        pin = Path(home) / "tls-pins" / f"{key}.sha256"
        issued = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        issued.minimum_version = ssl.TLSVersion.TLSv1_3
        issued.load_cert_chain(fixtures / "server5.crt", fixtures / "server5.key")
        exchange(listener, issued, home, "issuer")
        assert not pin.exists()
        context.num_tickets = 0
        exchange(listener, context, home, "wrong-key")
        assert not pin.exists()
        context.num_tickets = 2
        exchange(listener, context, home, "tls")
        fingerprint = hashlib.sha256(ssl.PEM_cert_to_DER_cert(cert.read_text())).hexdigest()
        assert pin.read_bytes() == (fingerprint + "\n").encode()
        exchange(listener, context, home, "tls")
        other = b"0" * 64 + b"\n"
        pin.write_bytes(other)
        # The client closes immediately on a pin change. Keep ticket writes from racing its FIN
        # so we can check for EOF before the first application byte.
        context.num_tickets = 0
        exchange(listener, context, home, "changed")
        assert pin.read_bytes() == other
        exchange(listener, context, home, "reject")
        exchange(listener, context, home, "plain")


def test_simultaneous_first_pins():
    """Parallel first visits of one endpoint each see a whole pin."""
    with tempfile.TemporaryDirectory() as home:
        assert subprocess.run([sys.argv[1], "0", "pins"], cwd=home, timeout=20).returncode == 0


if __name__ == "__main__":
    test_transport()
    test_simultaneous_first_pins()
