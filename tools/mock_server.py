#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Локальный OpenAI-совместимый мок (без зависимостей).
   python mock_server.py [port]

   Для сквозного теста: /v1/models (GET), /v1/chat/completions (POST stream:false и
   stream:true SSE). Принимает любой "Bearer"-ключ или без него.
"""
import json
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 8123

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
            self.end_headers()
            pieces = [("PING_OK ", 0), ("streamed ", 1), ("you said [" + user + "]", 2)]
            for txt, idx in pieces:
                payload = {"id": "chatcmpl-local", "object": "chat.completion.chunk", "model": model,
                           "choices": [{"index": 0, "delta": {"role": "assistant", "content": txt}, "finish_reason": None}]}
                self.wfile.write(sse_chunk(payload))
                self.wfile.flush()
                time.sleep(0.05)
            self.wfile.write(sse_chunk({"choices": [{"index": 0, "delta": {}, "finish_reason": "stop"}]}))
            self.wfile.flush()
        else:
            self._send(404, b'{"error":{"message":"not found"}}')

if __name__ == "__main__":
    srv = ThreadingHTTPServer(("127.0.0.1", PORT), Handler)
    print("mock on %d" % PORT)
    srv.serve_forever()
