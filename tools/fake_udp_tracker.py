#!/usr/bin/env python3
"""A tiny fake BitTorrent UDP tracker (BEP 15) for local testing.

usage: fake_udp_tracker.py [port] [--drop N] [--error TEXT]

  port          UDP port to listen on (default 6969)
  --drop N      ignore the first N datagrams, so you can watch the client retransmit
  --error TEXT  answer every connect request with an error packet carrying TEXT

It answers every announce with the same three peers and prints what the
client sent. Not for real use."""

import random
import socket
import struct
import sys
import time

PROTOCOL_ID = 0x41727101980
CONNECTION_LIFETIME = 60.0  # seconds, as in BEP 15
PEERS = [("10.0.0.5", 51413), ("127.0.0.1", 6881), ("192.168.1.10", 6882)]
EVENTS = {0: "none", 1: "completed", 2: "started", 3: "stopped"}


def compact(peers):
    out = bytearray()
    for ip, port in peers:
        out += bytes(int(part) for part in ip.split("."))
        out += struct.pack(">H", port)
    return bytes(out)


def take_option(args, name, convert):
    """Removes '--name value' from args and returns convert(value), or None."""
    if name not in args:
        return None
    i = args.index(name)
    if i + 1 >= len(args):
        sys.exit(f"{name} needs a value")
    value = args[i + 1]
    del args[i:i + 2]
    return convert(value)


def say(text):
    print(text, flush=True)


def main():
    args = sys.argv[1:]
    drop = take_option(args, "--drop", int) or 0
    error_text = take_option(args, "--error", str)
    port = int(args[0]) if args else 6969

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("127.0.0.1", port))
    say(f"fake UDP tracker on 127.0.0.1:{port}  (Ctrl+C to stop)")

    issued = {}  # connection id -> the time it was issued
    count = 0
    try:
        while True:
            data, addr = sock.recvfrom(2048)
            count += 1
            prefix = f"#{count} from port {addr[1]}:"

            if count <= drop:
                say(f"{prefix} {len(data)} bytes -- DROPPED on purpose")
                continue
            if len(data) < 16:
                say(f"{prefix} {len(data)} bytes -- too short, ignored")
                continue

            first, action, transaction = struct.unpack(">QII", data[:16])

            if action == 0 and first == PROTOCOL_ID and len(data) == 16:
                if error_text is not None:
                    say(f"{prefix} connect request -> sending an error packet")
                    sock.sendto(struct.pack(">II", 3, transaction) + error_text.encode(), addr)
                    continue
                connection_id = random.getrandbits(64)
                issued[connection_id] = time.monotonic()
                say(f"{prefix} connect request -> connection id {connection_id:#018x}")
                sock.sendto(struct.pack(">IIQ", 0, transaction, connection_id), addr)

            elif action == 1 and len(data) >= 98:
                issued_at = issued.get(first)
                if issued_at is None or time.monotonic() - issued_at > CONNECTION_LIFETIME:
                    say(f"{prefix} announce with an unknown or expired connection id")
                    sock.sendto(struct.pack(">II", 3, transaction)
                                + b"connection id expired or unknown", addr)
                    continue

                info_hash = data[16:36]
                peer_id = data[36:56]
                downloaded, left, uploaded = struct.unpack(">QQQ", data[56:80])
                event, _ip, _key, num_want = struct.unpack(">IIIi", data[80:96])
                (listen_port,) = struct.unpack(">H", data[96:98])

                say(f"{prefix} announce request")
                say(f"    info_hash:  {info_hash.hex()}")
                say(f"    peer_id:    {peer_id!r}")
                say(f"    downloaded: {downloaded}, left: {left}, uploaded: {uploaded}")
                say(f"    event: {EVENTS.get(event, event)}, port: {listen_port}, "
                    f"num_want: {num_want}")

                # action, transaction id, interval, leechers, seeders, then the peers
                reply = struct.pack(">IIIII", 1, transaction, 1800, 2, 1) + compact(PEERS)
                sock.sendto(reply, addr)

            else:
                say(f"{prefix} {len(data)} bytes -- not a valid request, ignored")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()