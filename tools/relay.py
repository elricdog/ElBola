#!/usr/bin/env python3
"""ElBola relay: plain-HTTP (LAN) -> HTTPS endpoint proxy.

The ESP32-S3's mbedtls ClientHello is rejected by the TLS terminator in
front of the Basalt endpoint (peer close_notify after certificate
verification), while OpenSSL clients work. This relay lets the device talk
plain HTTP on the LAN and forwards every request to the HTTPS endpoint
using Python/OpenSSL.

Usage:
    python tools/relay.py [--listen 0.0.0.0:9091] [--target https://serveria.smi2000.net:9090]

Then set the device endpoint URL (web Configuracio) to:
    http://192.168.1.155:9091/
"""
import argparse
import http.server
import ssl
import urllib.request
import urllib.error

TARGET = "https://serveria.smi2000.net:9090"


class RelayHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def _proxy(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else None
        url = TARGET.rstrip("/") + self.path
        headers = {}
        for key, value in self.headers.items():
            if key.lower() in ("host", "connection", "content-length", "accept-encoding"):
                continue
            headers[key] = value
        req = urllib.request.Request(url, data=body, method=self.command, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=180) as resp:
                data = resp.read()
                self.send_response(resp.status)
                for key, value in resp.headers.items():
                    if key.lower() in ("connection", "transfer-encoding", "content-length"):
                        continue
                    self.send_header(key, value)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
        except urllib.error.HTTPError as e:
            data = e.read()
            self.send_response(e.code)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except Exception as e:  # noqa: BLE001
            self.send_response(502)
            self.send_header("Content-Length", str(len(str(e))))
            self.end_headers()
            self.wfile.write(str(e).encode())

    do_GET = _proxy
    do_POST = _proxy
    do_PUT = _proxy
    do_DELETE = _proxy

    def log_message(self, fmt, *args):  # noqa: A002
        print(f"[{self.address_string()}] {self.command} {self.path} -> {fmt % args}", flush=True)


def main():
    global TARGET
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", default="0.0.0.0:9091")
    ap.add_argument("--target", default=TARGET)
    args = ap.parse_args()
    TARGET = args.target
    host, port = args.listen.rsplit(":", 1)
    server = http.server.ThreadingHTTPServer((host, int(port)), RelayHandler)
    print(f"ElBola relay: http://{host}:{port} -> {TARGET}")
    server.serve_forever()


if __name__ == "__main__":
    main()
