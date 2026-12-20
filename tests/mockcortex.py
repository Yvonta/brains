#!/usr/bin/env python3
"""Mock Cortex for Brains step-2 tests.

Implements the two Cortex surfaces the tests exercise:

  POST /api/chat                  (Brains' LLM route)
      Ollama chat with NDJSON streaming, API-Key enforced
      (401 on a wrong or missing key). The answer is fixed
      and tokenised awkwardly on purpose (tokens split
      mid-word), so the suite proves Brains' sentence
      splitter, not the mock's politeness:
        normal: "De mock geeft antwoord." / "Dit is de
                tweede zin!" / "En dit is zin drie?"
        slow (the last user text contains "traag"): a first
                sentence, a 6-second pause, a second
                sentence - the barge-in window.
      The final (done) object carries Ollama's token counts
      (prompt_eval_count 11, eval_count 7), as the real
      Ollama does - step 3's metering units come from
      exactly those fields. When a dump path is given as
      argv[2], the last chat request body is written there
      as JSON, so a suite can assert what the prompt held.
  POST /api/v1/tts/stream         (Axon's speech route)
      Returns 8 seconds of 16 kHz s16le silence, so Axon
      has a TTS utterance "playing" while the clone is
      still generating - what makes Axon send its barge-in
      signal when the human starts speaking.
  POST /v1/audio/transcriptions   (Axon's STT fallback)
      An empty transcript: the barge-in test's human "speech"
      is raw PCM noise and must not become a new turn.

Everything else (including Axon's WebSocket STT upgrade
attempt) gets a 404/501, which Axon answers with its
per-segment POST fallback - the same shape Dirk's real
setup showed before streaming worked there.

    python3 tests/mockcortex.py [port]     (default 18092)

Standard library only.
"""
import json
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

APIKEY = "mockcortex-testkey-0123456789"
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18092
DUMP = sys.argv[2] if len(sys.argv) > 2 else None
PROMPT_TOKENS = 11
EVAL_TOKENS = 7

NORMAL_TOKENS = ["De mock geeft ant", "woord. Dit is de tweed",
                 "e zin! En dit", " is zin drie?"]
SLOW_FIRST = ["Eerste ", "trage ", "zin."]
# Real token streams carry the separating space in the next
# token (" Tweede"); without it the two sentences would be
# one unbreakable string for any sentence splitter.
SLOW_SECOND = [" Tweede ", "trage ", "zin."]
SLOW_PAUSE = 6.0


def ndjson(obj):
    return (json.dumps(obj) + "\n").encode()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *args):
        pass

    def _send(self, code, body, contenttype="application/json"):
        self.send_response(code)
        self.send_header("Content-Type", contenttype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""

        if self.path == "/api/chat":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            try:
                call = json.loads(body.decode())
            except Exception:
                return self._send(400, json.dumps({"error": "bad json"}).encode())
            if DUMP:
                try:
                    with open(DUMP, "w") as f:
                        json.dump(call, f)
                except OSError:
                    pass
            lastuser = ""
            for message in call.get("messages") or []:
                if message.get("role") == "user":
                    lastuser = message.get("content") or ""
            slow = "traag" in lastuser.lower()
            model = call.get("model") or ""

            self.send_response(200)
            self.send_header("Content-Type", "application/x-ndjson")
            self.end_headers()

            def emit(text, done=False):
                obj = {
                    "model": model,
                    "message": {"role": "assistant", "content": text},
                    "done": done,
                }
                if done:
                    # Ollama's final object carries the token
                    # counts the metering of step 3 reports.
                    obj["prompt_eval_count"] = PROMPT_TOKENS
                    obj["eval_count"] = EVAL_TOKENS
                self.wfile.write(ndjson(obj))
                self.wfile.flush()

            try:
                if slow:
                    for token in SLOW_FIRST:
                        emit(token)
                        time.sleep(0.05)
                    time.sleep(SLOW_PAUSE)
                    for token in SLOW_SECOND:
                        emit(token)
                        time.sleep(0.05)
                else:
                    for token in NORMAL_TOKENS:
                        emit(token)
                        time.sleep(0.05)
                emit("", done=True)
            except (BrokenPipeError, ConnectionResetError):
                pass  # the client aborted (barge-in) - that is the point
            return

        if self.path == "/api/v1/tts/stream":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            pcm = bytes(16000 * 2 * 8)  # 8 s of silence, s16le 16 kHz
            return self._send(200, pcm, "application/octet-stream")

        if self.path == "/v1/audio/transcriptions":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            return self._send(200, json.dumps({"text": ""}).encode())

        return self._send(404, json.dumps({"error": "not found"}).encode())

    def do_GET(self):
        return self._send(404, json.dumps({"error": "not found"}).encode())


if __name__ == "__main__":
    print(f"mockcortex on {PORT}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
