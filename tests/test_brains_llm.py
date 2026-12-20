#!/usr/bin/env python3
"""Brains step-2 integration tests: the LLM pipeline.

Same harness shape as tests/test_brains.py (the real Axon
binary, the real Brains binary, tests/fakeapi.py standing in
for the Yvonta API), plus tests/mockcortex.py: an Ollama
/api/chat double with API-Key enforcement for Brains, which
also serves Axon's speech endpoints (TTS + STT fallback) so
the barge-in phase can run against a speech-enabled Axon.
The real Cortex/Ollama is not on this machine; this suite
says so rather than pretending (see BUILDLOG.md).

    python3 tests/test_brains_llm.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Prints one PASS/FAIL line per check; exit code 0 only if
all pass. Standard library only.
"""
import json
import math
import os
import re
import signal
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from wsclient import WSClient

HERE = os.path.dirname(os.path.abspath(__file__))
BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))

API_PORT = 18090
AXON_A_PORT = 18089          # text-only Axon
AXON_B_PORT = 18091          # speech-enabled Axon (mock Cortex)
MOCK_PORT = 18092
AXON_A_URL = f"ws://127.0.0.1:{AXON_A_PORT}"
AXON_B_URL = f"ws://127.0.0.1:{AXON_B_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = "mockcortex-testkey-0123456789"
WRONG_KEY = "wrong-testkey-0123456789abcdef"

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
SENTENCES = ["De mock geeft antwoord.", "Dit is de tweede zin!",
             "En dit is zin drie?"]
SLOW_FIRST = "Eerste trage zin."
SLOW_SECOND = "Tweede trage zin."

FRAME = struct.Struct("<IHHII")
HELLO, BYE, CHAT, PCM, ENDSTREAM, MOVEMENT = 5, 6, 1, 2, 3, 4
WELCOME, ERROR, PRESENCE, SPEAKING = 7, 8, 9, 10

results = []


def report(name, ok, detail=""):
    results.append((name, ok))
    print(f"{'PASS' if ok else 'FAIL'}  {name}  {detail}", flush=True)


def make_frame(type_, payload=b"", serial=1):
    return FRAME.pack(0xDEADBEEF, 1, type_, serial, len(payload)) + payload + bytes(4096 - len(payload))


def hello_payload(apikey, userid):
    return apikey.encode().ljust(128, b"\0") + userid.encode().ljust(128, b"\0")


def move_payload(inputx, inputz, heading, state=0):
    return struct.pack("<fffBxxx", inputx, inputz, heading, state)


class Human:
    """A fake human Aura on one Axon: hello, typed chat,
    PCM, movement intent. A reader thread drains the socket
    continuously (see test_brains.py for why)."""

    def __init__(self, url):
        self.ws = WSClient(url).connect()
        self.messages = []       # (type, payload)
        self.positions = {}      # participant -> (x, y, z, heading)
        self.serial = 0
        self.participant = None
        self.alive = True
        import threading
        self.thread = threading.Thread(target=self._reader, daemon=True)
        self.thread.start()

    def _reader(self):
        while self.alive:
            try:
                raw = self.ws.poll()
            except (ConnectionError, OSError):
                return
            if raw is None or len(raw) < 16:
                continue
            _fixed, _ver, typ, _serial, plen = FRAME.unpack(raw[:16])
            payload = raw[16:16 + plen]
            self.messages.append((typ, payload))
            if typ == MOVEMENT:
                self._track(payload)

    def send(self, type_, payload=b""):
        self.serial += 1
        self.ws.send(make_frame(type_, payload, serial=self.serial))

    def hello(self, apikey, userid):
        self.send(HELLO, hello_payload(apikey, userid))

    def poll(self, timeout=0.3):
        time.sleep(min(timeout, 0.05))

    def _track(self, payload):
        if len(payload) < 4:
            return
        (count,) = struct.unpack_from("<I", payload, 0)
        off = 4
        for _ in range(count):
            if off + 32 > len(payload):
                break
            part, x, y, z, heading, _s, _a, _st, _r, _res = struct.unpack_from("<IffffffBBH", payload, off)
            self.positions[part] = (x, y, z, heading)
            off += 32

    def wait_for(self, type_, timeout=10, pred=None):
        deadline = time.time() + timeout
        seen = 0
        while time.time() < deadline:
            while seen < len(self.messages):
                typ, payload = self.messages[seen]
                seen += 1
                if typ == type_ and (pred is None or pred(payload)):
                    return payload
            self.poll(0.2)
        return None

    def move_to(self, tx, tz, timeout=25, tracker=None):
        tracker = tracker or self
        deadline = time.time() + timeout
        while time.time() < deadline:
            self.poll(0.05)
            tracker.poll(0.05)
            own = tracker.positions.get(self.participant)
            if own:
                dx, dz = tx - own[0], tz - own[2]
                if math.hypot(dx, dz) < 1.2:
                    self.send(MOVEMENT, move_payload(0, 0, own[3], 0))
                    return True
                heading = math.atan2(dx, -dz)
                self.send(MOVEMENT, move_payload(0, 1, heading, 2))
        return False

    def clone_chats(self, clone_participant):
        """The clone's chat texts so far, in arrival order."""
        out = []
        for typ, payload in self.messages:
            if typ == CHAT and len(payload) > 8:
                part, _seq = struct.unpack_from("<II", payload, 0)
                if part == clone_participant:
                    out.append(payload[8:].decode(errors="replace"))
        return out

    def clone_endstream(self, clone_participant):
        for typ, payload in self.messages:
            if typ == ENDSTREAM and len(payload) == 8:
                if struct.unpack_from("<I", payload, 0)[0] == clone_participant:
                    return True
        return False

    def close(self):
        self.alive = False
        self.ws.close()


def wait_port(port, timeout=10):
    import socket
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def read_file(path):
    try:
        with open(path, errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def wait_clone(logpath, timeout=10):
    deadline = time.time() + timeout
    while time.time() < deadline:
        m = re.search(r"welcome - participant (\d+)", read_file(logpath))
        if m:
            return int(m.group(1))
        time.sleep(0.1)
    return None


def main():
    tmp = tempfile.mkdtemp(prefix="brainsllmtest-")
    procs = []

    def spawn(argv, logpath, cwd=None):
        lf = open(logpath, "w")
        proc = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                                cwd=cwd or tmp)
        procs.append(proc)
        return proc

    def start_brains(name, conf_lines):
        conf = os.path.join(tmp, f"brains-{name}.conf")
        with open(conf, "w") as f:
            f.write("\n".join(conf_lines) + "\n")
        logpath = os.path.join(tmp, f"brains-{name}.log")
        proc = spawn([BRAINS, "--config", conf], logpath)
        participant = wait_clone(logpath)
        return proc, participant, logpath

    def stop_brains(proc):
        proc.send_signal(signal.SIGTERM)
        try:
            return proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            return None

    try:
        # --- fake API + mock Cortex ----------------------------
        spawn([sys.executable, os.path.join(HERE, "fakeapi.py"), str(API_PORT)],
              os.path.join(tmp, "fakeapi.log"))
        if not wait_port(API_PORT):
            report("setup: fake api up", False)
            return 1
        fixtures = json.loads(read_file("/tmp/apitest/fixtures.json"))
        apikey = fixtures["apikey"]
        henk_token = fixtures["human_userid_token"]
        bep_token = fixtures["bep_userid_token"]
        karel_token = fixtures["clone_userid_token"]

        spawn([sys.executable, os.path.join(HERE, "mockcortex.py"), str(MOCK_PORT)],
              os.path.join(tmp, "mockcortex.log"))
        if not wait_port(MOCK_PORT):
            report("setup: mock cortex up", False)
            return 1

        # --- Axon A: text-only ---------------------------------
        axonaconf = os.path.join(tmp, "axon-a.conf")
        with open(axonaconf, "w") as f:
            f.write(f"port={AXON_A_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
        spawn([AXON, "--config", axonaconf], os.path.join(tmp, "axon-a.log"))
        if not wait_port(AXON_A_PORT):
            report("setup: axon A up", False, read_file(os.path.join(tmp, "axon-a.log")))
            return 1

        # --- Axon B: speech via the mock Cortex -----------------
        axonbconf = os.path.join(tmp, "axon-b.conf")
        with open(axonbconf, "w") as f:
            f.write(f"port={AXON_B_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
            f.write(f"cortexbaseurl={MOCK_URL}\n")
            f.write(f"cortexapikey={MOCK_KEY}\n")
        spawn([AXON, "--config", axonbconf], os.path.join(tmp, "axon-b.log"))
        if not wait_port(AXON_B_PORT):
            report("setup: axon B up", False, read_file(os.path.join(tmp, "axon-b.log")))
            return 1

        base_conf = [f"apikey={apikey}", f"userid={karel_token}",
                     f"replytext={CANNED}", f"fallbacktext={FALLBACK}"]
        llm_conf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                    "llmmodel=gemma2:2b",
                    "persona=Je bent Kloon Karel, een vriendelijke kloon."]

        # ============ phase A: the LLM answers (checks 1, 2, 6)
        brains, clone_a, log_a = start_brains(
            "a", [f"axonurl={AXON_A_URL}"] + base_conf + llm_conf)
        henk = Human(AXON_A_URL)
        henk.hello(apikey, henk_token)
        w = henk.wait_for(WELCOME, timeout=10)
        if w:
            henk.participant = json.loads(w.decode())["participant"]
        obs = Human(AXON_A_URL)
        obs.hello(apikey, bep_token)
        ow = obs.wait_for(WELCOME, timeout=10)
        if ow:
            obs.participant = json.loads(ow.decode())["participant"]
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        obs.close()
        report("setup: brains with cortex joins axon A, human walks up",
               clone_a is not None and arrived)

        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, vertel eens iets.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clone_a)
            if len(chats) >= 3 and henk.clone_endstream(clone_a):
                break
            henk.poll(0.2)
        report("(1) final text -> generated (mock) text, not the canned reply",
               len(chats) >= 1 and chats[0] != CANNED and CANNED not in chats,
               f"chats={chats}")
        report("(2) multi-sentence answer arrives as separate packages in order, then endstream",
               chats == SENTENCES and henk.clone_endstream(clone_a),
               f"chats={chats}")
        logtext = read_file(log_a)
        m = re.search(r"first sentence after \d+ ms, total \d+ ms", logtext)
        report("(6) latency log line: first-sentence and total milliseconds",
               m is not None, m.group(0) if m else logtext.strip().splitlines()[-1] if logtext else "")
        code = stop_brains(brains)
        report("phase A: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase B: wrong key -> fallback (check 4)
        brains, clone_b, log_b = start_brains(
            "b", [f"axonurl={AXON_A_URL}"] + base_conf
            + [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={WRONG_KEY}",
               "llmmodel=gemma2:2b"])
        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, hoor je me?".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clone_b)
            if chats and henk.clone_endstream(clone_b):
                break
            henk.poll(0.2)
        alive = brains.poll() is None
        report("(4) wrong cortexapikey -> fallback text once + endstream, no crash",
               chats == [FALLBACK] and henk.clone_endstream(clone_b) and alive,
               f"chats={chats} alive={alive}")
        code = stop_brains(brains)
        report("phase B: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase C: no cortex -> canned (check 5)
        brains, clone_c, log_c = start_brains(
            "c", [f"axonurl={AXON_A_URL}"] + base_conf)
        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, ben je daar?".encode())
        henk.send(ENDSTREAM, b"")
        reply = henk.wait_for(CHAT, timeout=10,
                              pred=lambda p: len(p) > 8 and p[8:] == CANNED.encode())
        report("(5) cortexbaseurl empty -> step-1 canned behaviour unchanged",
               reply is not None and henk.clone_endstream(clone_c))
        code = stop_brains(brains)
        report("phase C: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk.close()

        # ============ phase D: barge-in aborts (check 3)
        brains, clone_d, log_d = start_brains(
            "d", [f"axonurl={AXON_B_URL}"] + base_conf + llm_conf)
        henk2 = Human(AXON_B_URL)
        henk2.hello(apikey, henk_token)
        w = henk2.wait_for(WELCOME, timeout=10)
        if w:
            henk2.participant = json.loads(w.decode())["participant"]
        obs2 = Human(AXON_B_URL)
        obs2.hello(apikey, bep_token)
        ow = obs2.wait_for(WELCOME, timeout=10)
        if ow:
            obs2.participant = json.loads(ow.decode())["participant"]
        arrived = henk2.move_to(-5.0, 4.0, tracker=obs2)
        obs2.close()
        report("setup: brains joins speech axon B, human walks up",
               clone_d is not None and arrived)

        henk2.messages.clear()
        henk2.send(CHAT, "Vertel het traag.".encode())
        henk2.send(ENDSTREAM, b"")
        first = henk2.wait_for(CHAT, timeout=20,
                               pred=lambda p: len(p) > 8 and p[8:] == SLOW_FIRST.encode())
        report("phase D: slow generation starts (first sentence heard)",
               first is not None, f"chats={henk2.clone_chats(clone_d)}")
        if first is not None:
            # the human barges in: PCM while the clone's TTS
            # is playing makes Axon send its interruption
            # signal (an endstream with no speaker header)
            henk2.send(PCM, bytes(640))
            henk2.send(ENDSTREAM, b"")
            deadline = time.time() + 9
            while time.time() < deadline:
                henk2.poll(0.2)
            chats = henk2.clone_chats(clone_d)
            logtext = read_file(log_d)
            report("(3) barge-in during generation -> no further sentences, abort logged",
                   SLOW_SECOND not in chats and "aborted" in logtext,
                   f"chats={chats}")
        code = stop_brains(brains)
        report("phase D: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk2.close()

    finally:
        for p in procs:
            try:
                p.terminate()
            except Exception:
                pass
        for p in procs:
            try:
                p.wait(timeout=5)
            except Exception:
                try:
                    p.kill()
                except Exception:
                    pass

    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
