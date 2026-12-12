#!/usr/bin/env python3
"""A tiny fake BitTorrent tracker for local testing.

It answers every announce with the same three peers and prints what the
client sent. Not for real use."""

import sys
import urllib.parse
from http.server import BaseHTTPRequestHandler, HTTPServer

PEERS = [("10.0.0.5", 51413), ("127.0.0.1", 6881), ("192.168.1.10", 6882)]


def compact(peers):
    out = bytearray()
    for ip, port in peers:
        out += bytes(int(part) for part in ip.split("."))
        out += port.to_bytes(2, "big")
    return bytes(out)


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        if url.path != "/announce":
            self.send_error(404)
            return

        # latin-1 maps every byte value 0-255 to one character, so the raw
        # bytes of info_hash and peer_id survive the round trip.
        query = dict(urllib.parse.parse_qsl(url.query, keep_blank_values=True,
                                            encoding="latin-1"))
        print("announce from", self.client_address[0])
        print("  info_hash:", query.get("info_hash", "").encode("latin-1").hex())
        print("  peer_id:  ", query.get("peer_id", "").encode("latin-1"))
        for key in ("port", "uploaded", "downloaded", "left", "compact", "event"):
            print(f"  {key}: {query.get(key)}")
        sys.stdout.flush()

        peers = compact(PEERS)
        body = (b"d8:completei1e10:incompletei2e8:intervali1800e5:peers"
                + str(len(peers)).encode() + b":" + peers + b"e")
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass  # we print our own, more useful lines


if __name__ == "__main__":
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 6969
    server = HTTPServer(("127.0.0.1", port), Handler)
    print(f"fake tracker on http://127.0.0.1:{port}/announce  (Ctrl+C to stop)")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass