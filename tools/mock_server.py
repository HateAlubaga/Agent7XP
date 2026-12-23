#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Локальный OpenAI-совместимый мок (без зависимостей).
   python mock_server.py [port] [--tls]

   Для сквозного теста: /v1/models (GET), /v1/chat/completions (POST stream:false и
   stream:true SSE). Принимает любой "Bearer"-ключ или без него.
"""
import argparse
import json
import os
import ssl
import tempfile
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# Public test-only certificate/key. They are deliberately useful only for the
# localhost smoke test and are not application credentials or a new provider.
LOCALHOST_CERT = """-----BEGIN CERTIFICATE-----
MIIDFjCCAf6gAwIBAgIUTl5CibQNPyRgrmQ5gRAzLRS5FBAwDQYJKoZIhvcNAQEL
BQAwIjEgMB4GA1UEAwwXQWdlbnQ3WFAgbG9jYWxob3N0IHRlc3QwHhcNMjYxMjIw
MjE0ODE2WhcNMzYxMjE3MjE0ODE2WjAiMSAwHgYDVQQDDBdBZ2VudDdYUCBsb2Nh
bGhvc3QgdGVzdDCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBAMa+dKck
5VHKz8MtB1m/M2Enl6wmO8hdKT1TSBlYLp+xVC9/BcK2+EGRQZl3CW3uvvTYqGNe
qR8IRBfqcHuDqwd6fvC5Xz0A2/T2WNXOIwiayYTQA5tiJW8ZgpVuaxYEI9bo7O3l
r4AOjKFVgC1ia31f5SjRrAxbgGtoBjNWf2vHOkyq0JEAc3g9xN7WHR1CIB3BDtb1
2NiqHbrifFc/lSXhnTY0K14tvb9c4clULGpKDg+p8QThuMoogvUPa6HQGmbFWfNZ
urOb3eMro26Iw0QkvvCQKonBoivDtc7JmrReVWKlCQCNJg1RuWdbnnHV07C328bQ
bUiqpZ92dBTXcq8CAwEAAaNEMEIwDwYDVR0TAQH/BAUwAwEB/zAaBgNVHREEEzAR
gglsb2NhbGhvc3SHBH8AAAEwEwYDVR0lBAwwCgYIKwYBBQUHAwEwDQYJKoZIhvcN
AQELBQADggEBAIuLm9RL1TUebdGd1bFw4sNdpcwRHziEOglYns7jXB+seyh4YJQB
QLpcv6YMGOu4GS3GBLKErtajFccJlTcO0rl9rJtmnov3JROvF04su5PgMIoMfUSi
MkarQF9jWi7kcxH7gBk0a86rrm9g/LEvtN7MGepPd4Kqy2Y5+dn9XMPj7KKx8tLJ
svACtc+94BkHbyGynqB3rcEvuFqxwlmTTH0xhi9LjHgtfwsyk7OGDWRNB2E/ZJtf
ZL3fJvndn6TKOWTKRBE3it2daUZA7NG6LLsazFacnmIZgonlS5maDnLrqKYsKN87
TQM1qBJ8cpzfld3Vaym6sOpLS5dGThSJNbQ=
-----END CERTIFICATE-----
"""

LOCALHOST_KEY = """-----BEGIN RSA PRIVATE KEY-----
MIIEpAIBAAKCAQEAxr50pyTlUcrPwy0HWb8zYSeXrCY7yF0pPVNIGVgun7FUL38F
wrb4QZFBmXcJbe6+9NioY16pHwhEF+pwe4OrB3p+8LlfPQDb9PZY1c4jCJrJhNAD
m2IlbxmClW5rFgQj1ujs7eWvgA6MoVWALWJrfV/lKNGsDFuAa2gGM1Z/a8c6TKrQ
kQBzeD3E3tYdHUIgHcEO1vXY2KoduuJ8Vz+VJeGdNjQrXi29v1zhyVQsakoOD6nx
BOG4yiiC9Q9rodAaZsVZ81m6s5vd4yujbojDRCS+8JAqicGiK8O1zsmatF5VYqUJ
AI0mDVG5Z1uecdXTsLfbxtBtSKqln3Z0FNdyrwIDAQABAoIBAA1Jf2gLTe+NdR1x
3btwzoEQ0hGWzsli/RZWAox7Oka/5sZ0IhD2BZvwl6eoby9z1j1tXLikA/+IoHDO
4i1HzL/nvyPd6NGdxJbYf3Dv4qS5IH7qH0ucoK8QUAwogS1MIo9ELE7tW7HehyVk
H3kpStFrf1kex3deCLRllICLKGKupVPqLCx+G/G9p3K2hjhrmANKHrk8eJ2nlUSW
ntEWJX+9/zdZQcBVqywDHup9sstyFxFHm0oD/CDCSMf/n+DB5G0pe2sz8qnvRwKN
xHtafv8G3JtnCavezh9iJVyIn/oS0R3nC3u/sxnsxl1P+bJCmKGvCtCygUCvTcOM
rV5AAbkCgYEA+ewiXFMefla0GhSCj2IEklIA/PlkvY8ztZLZ3qw6XjTISCf8H2bO
NAftm09J3BENcij0x6Bp72z1x9CkIyfd1+qhAH/eG8wUG0AeEgH915QI6qqIYdtH
fGda9qa6bJqSWCKJdiTnICF3iiWO59jErF5yhpw078ho76D60q/NQrkCgYEAy5O3
KWLwN7BMr+GcgRXI4MyIAgLGFGoVKKo3c3iodLxAZLke8kC7y2hdfQMiOST66BGr
wDdCHNA/O263Eh3R0lwDIPDgRRQ7E9TvERw0xzLZNsvKqhmibwY2R7/azJpZblpr
ets6lXDtmEZ7s/vwPG0yHC+GmvdyCI+IV94yTKcCgYEAxpMAmirQx8FMSIyTUCmp
SDkv39CoYpUtmM+dnHdryP5XRD3A7ZJZtK239PcC0IAcFuDD3PlwMnR4tNLqF6TN
d4lNc4AlkiCMuTowqk46ytcsXogw5M+99PKKLAA9j50hOjX20pBvs+/jczh0W3K4
kdxZUus6hGrQNdXKdSyKAsECgYBsfLq2Pnh/ZN9pN1T84YwcaELut2WxyVqfQh6s
1ZcIJq42PwUD2oV5f5OapEnfpBpmA8zAcXI1ArE/zd+XsvZ3IPu12Ufa6E4XYnlI
Z/ykTy+8aNwGzARpIClbER3bvUF9cogmf5/3taeYZ69SmidLPHHg3V7hRI6rizoA
gXPSrwKBgQDa39KN8KS1HXVCxyeI0qEnWG3UiQrWeeh9lkMO4YNpldwzLbEo6Mq5
ePWFYA7sF3HrmXAb1K3AFHvv1kAn5TOpYc6PqF3GCyBZqysIWQkPoc93YHhmOJGh
TU8fnZTuSkgVkMduAwSzoG9rT9S9fM7jnIY3of5gcwGIhFOF2CSv6A==
-----END RSA PRIVATE KEY-----
"""

MODELS = [
    {"id": "local-fast", "owned_by": "local"},
    {"id": "local-smart", "owned_by": "local"},
]

def sse_chunk(payload):
    return ("data: " + json.dumps(payload, ensure_ascii=False) + "\n\n").encode("utf-8")

class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        pass

    def _send(self, code, body_bytes, ctype="application/json; charset=utf-8"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body_bytes)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body_bytes)

    def do_GET(self):
        if self.path == "http://127.0.0.1:1/proxy-check":
            self.send_response(204)
            self.end_headers()
            return
        if self.path.split("?")[0] == "/v1/models":
            self._send(200, json.dumps({"object": "list", "data": MODELS}).encode("utf-8"))
        else:
            self._send(404, b'{"error":{"message":"not found"}}')

    def do_POST(self):
        ln = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(ln).decode("utf-8", "replace") if ln else "{}"
        path = self.path.split("?")[0]
        try:
            req = json.loads(body)
        except Exception:
            req = {}

        if path == "/v1/chat/completions":
            model = req.get("model", "local-fast")
            msgs = req.get("messages", [])
            prompt = ""
            for m in reversed(msgs):
                if m.get("role") == "user" and m.get("content"):
                    prompt = m.get("content")
                    break
            user = str(prompt)

            stream = bool(req.get("stream", False))
            if not stream:
                reply = "PING_OK Привет из локального мока. Ты написал: " + user
                out = {"id": "chatcmpl-local", "object": "chat.completion", "model": model,
                       "choices": [{"index": 0, "message": {"role": "assistant", "content": reply}, "finish_reason": "stop"}]}
                self._send(200, json.dumps(out, ensure_ascii=False).encode("utf-8"))
                return

            # SSE
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "close")
            self.close_connection = True
            self.end_headers()
            pieces = [("PING_OK ", 0), ("streamed ", 1), ("you said [" + user + "]", 2)]
            for txt, idx in pieces:
                payload = {"id": "chatcmpl-local", "object": "chat.completion.chunk", "model": model,
                           "choices": [{"index": 0, "delta": {"role": "assistant", "content": txt}, "finish_reason": None}]}
                self.wfile.write(sse_chunk(payload))
                self.wfile.flush()
                time.sleep(0.05)
            self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
            self.wfile.write(b"data: [DONE]\n\n")
            self.wfile.flush()
        else:
            self._send(404, b'{"error":{"message":"not found"}}')

def localhost_ssl_context():
    cert_fd, cert_path = tempfile.mkstemp(prefix="a7-local-cert-", suffix=".pem")
    key_fd, key_path = tempfile.mkstemp(prefix="a7-local-key-", suffix=".pem")
    try:
        with os.fdopen(cert_fd, "w", encoding="ascii", newline="\n") as f:
            f.write(LOCALHOST_CERT)
        with os.fdopen(key_fd, "w", encoding="ascii", newline="\n") as f:
            f.write(LOCALHOST_KEY)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(cert_path, key_path)
        return context
    finally:
        for path in (cert_path, key_path):
            try:
                os.unlink(path)
            except OSError:
                pass


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Agent7XP localhost-only mock")
    parser.add_argument("port", nargs="?", type=int, default=8123)
    parser.add_argument("--tls", action="store_true", help="serve HTTPS with the public localhost test certificate")
    args = parser.parse_args()
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    srv.daemon_threads = True
    if args.tls:
        srv.socket = localhost_ssl_context().wrap_socket(srv.socket, server_side=True)
    print("mock %s on 127.0.0.1:%d" % ("https" if args.tls else "http", args.port), flush=True)
    srv.serve_forever()
