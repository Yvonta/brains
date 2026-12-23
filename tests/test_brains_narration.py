#!/usr/bin/env python3
"""Brains narration-guard integration tests.

The first-person conversation block asks the clone not to
narrate, but a small model still answers in stage
directions - Gandhi's spoken reply to a visitor was once
literally "(I sit up straight, my eyes locking onto
Marlon Dimaunahan's, and I speak in a normal,
conversational tone)". The reply guard in brain.c is the
hard backstop on the conversation path: a sentence that
is only a stage direction (wrapped in brackets or
asterisks, or a leading bracket/asterisk segment) never
reaches Axon, the session history or the memory, while
brackets inside a spoken sentence are the clone's own
words and stay.

Same harness shape as tests/test_brains_llm.py (the real
Axon binary, the real Brains binary, tests/fakeapi.py,
tests/mockcortex.py), with the mock's "toneel..." shapes
as the model's answers. The mock also dumps the last chat
request, so the suite can assert what the history that
goes back into the prompt holds - and what it must not
hold. The real Cortex/Ollama is not on this machine;
this suite says so rather than pretending.

    python3 tests/test_brains_narration.py [brains-binary] [axon-binary]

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

API_PORT = 18190
AXON_PORT = 18189
MOCK_PORT = 18192
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = "mockcortex-testkey-0123456789"

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
KEPT = "Truth is what I live by."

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
    """A fake human Aura on the Axon: hello, typed chat,
    movement intent. A reader thread drains the socket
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
    tmp = tempfile.mkdtemp(prefix="brainsnarrationtest-")
    procs = []

    def spawn(argv, logpath, cwd=None):
        lf = open(logpath, "w")
        proc = subprocess.Popen(argv, stdout=lf, stderr=subprocess.STDOUT,
                                cwd=cwd or tmp)
        procs.append(proc)
        return proc

    def converse(human, clonepart, text, timeout=15):
        human.messages.clear()
        human.send(CHAT, text.encode())
        human.send(ENDSTREAM, b"")
        deadline = time.time() + timeout
        while time.time() < deadline:
            chats = human.clone_chats(clonepart)
            if chats and human.clone_endstream(clonepart):
                return chats
            human.poll(0.2)
        return human.clone_chats(clonepart)

    try:
        # --- fake API + mock Cortex (with request dump) --------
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

        dump = os.path.join(tmp, "chatdump.json")
        spawn([sys.executable, os.path.join(HERE, "mockcortex.py"),
               str(MOCK_PORT), dump],
              os.path.join(tmp, "mockcortex.log"))
        if not wait_port(MOCK_PORT):
            report("setup: mock cortex up", False)
            return 1

        # --- Axon: text-only -----------------------------------
        axonconf = os.path.join(tmp, "axon.conf")
        with open(axonconf, "w") as f:
            f.write(f"port={AXON_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
        spawn([AXON, "--config", axonconf], os.path.join(tmp, "axon.log"))
        if not wait_port(AXON_PORT):
            report("setup: axon up", False, read_file(os.path.join(tmp, "axon.log")))
            return 1

        conf = os.path.join(tmp, "brains.conf")
        with open(conf, "w") as f:
            f.write("\n".join([
                f"axonurl={AXON_URL}",
                f"apikey={apikey}",
                f"userid={karel_token}",
                f"replytext={CANNED}",
                f"fallbacktext={FALLBACK}",
                f"cortexbaseurl={MOCK_URL}",
                f"cortexapikey={MOCK_KEY}",
                "llmmodel=gemma2:2b",
                "persona=I am Kloon Karel, a friendly clone.",
            ]) + "\n")
        logpath = os.path.join(tmp, "brains.log")
        brains = spawn([BRAINS, "--config", conf], logpath)
        clonepart = wait_clone(logpath)

        henk = Human(AXON_URL)
        henk.hello(apikey, henk_token)
        w = henk.wait_for(WELCOME, timeout=10)
        if w:
            henk.participant = json.loads(w.decode())["participant"]
        obs = Human(AXON_URL)
        obs.hello(apikey, bep_token)
        ow = obs.wait_for(WELCOME, timeout=10)
        if ow:
            obs.participant = json.loads(ow.decode())["participant"]
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        obs.close()
        report("setup: brains joins axon, human walks up",
               clonepart is not None and arrived)

        # (1) the whole reply is one bracketed stage
        # direction: nothing of it is spoken, the fallback
        # sentence is, and the drop is logged as such.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelalles, Karel.")
        report("(1) all-stage reply -> fallback sentence only, "
               "the narration itself never reaches the listener",
               chats == [FALLBACK], f"chats={chats}")
        logtext = read_file(logpath)
        report("(1b) the all-stage drop is logged with its reason",
               "reply dropped: only stage directions" in logtext)

        # (2) a leading bracket segment in the same sentence
        # as spoken text: the segment goes, the words stay.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelbegin, Karel.")
        report("(2) leading bracket segment dropped, spoken text kept",
               chats == [KEPT], f"chats={chats}")

        # (3) a stage sentence of its own, then spoken text.
        # The stage sentence is dropped by the guard as
        # before - but the spoken sentence is word for word
        # the reply of turn (2), and since section 5A the
        # speech gate holds a verbatim fragment repeat,
        # regenerates it once (the mock repeats it), and
        # closes the turn with the fallback sentence. The
        # narration itself still never reaches the listener.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelleiding, Karel.")
        logtext = read_file(logpath)
        report("(3) full bracketed sentence dropped; its spoken "
               "text, a verbatim repeat of the last reply, is "
               "held by the section 5A gate and the fallback "
               "sentence is heard instead",
               chats == [FALLBACK]
               and "reply held: repeat of earlier reply" in logtext,
               f"chats={chats}")

        # (4) a leading asterisk segment, same rule.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelster, Karel.")
        report("(4) leading asterisk segment dropped, spoken text kept",
               chats == ["Good to see you."], f"chats={chats}")

        # (5) a stage sentence between two spoken sentences:
        # the spoken ones arrive, in order, and the drop is
        # counted in the log.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelmidden, Karel.")
        report("(5) stage sentence in the middle dropped, "
               "spoken sentences kept in order",
               chats == ["Truth is my god.", "Truth is my guide."],
               f"chats={chats}")
        logtext = read_file(logpath)
        report("(5b) the partial drop is logged with its count",
               "dropped 1 stage-direction sentence(s)" in logtext)

        # (6) brackets inside a spoken sentence are the
        # clone's own words: the sentence arrives whole.
        chats = converse(henk, clonepart,
                         "Antwoord eens in toneelhaakjes, Karel.")
        report("(6) brackets inside a spoken sentence kept whole",
               chats == ["Truth (satyagraha) is what I live by."],
               f"chats={chats}")

        # (7) one normal turn: its request proves the
        # strengthened conversation block is what gets
        # built, and that the history the prompt carries
        # holds the spoken replies - never a dropped stage
        # direction.
        time.sleep(1.0)
        chats = converse(henk, clonepart, "Hallo Karel, vertel eens iets.")
        request = {}
        deadline = time.time() + 10
        while time.time() < deadline:
            try:
                request = json.loads(read_file(dump))
            except ValueError:
                request = {}
            system = " ".join(m.get("content") or ""
                              for m in request.get("messages") or []
                              if m.get("role") == "system")
            if "real conversation" in system:
                break
            time.sleep(0.2)
        messages = request.get("messages") or []
        system = " ".join(m.get("content") or "" for m in messages
                          if m.get("role") == "system")
        history = " ".join(m.get("content") or "" for m in messages
                           if m.get("role") == "assistant")
        whole = json.dumps(request)
        report("(7a) the conversation block carries the stage-"
               "direction ban, in the first person",
               "I never write stage directions." in system
               and "Nothing I send stands between brackets or "
                   "asterisks describing what I do; every word "
                   "I send is a word I speak aloud." in system,
               system[:240])
        report("(7b) the history holds the recent spoken replies "
               "(the stage window of section 5A) and no dropped "
               "stage direction anywhere in the request",
               "Truth is my god." in history and FALLBACK in history
               and "up straight" not in whole
               and "window" not in whole and "Smiling warmly" not in whole,
               f"history={history!r}")
        henk.close()

        brains.send_signal(signal.SIGTERM)
        try:
            code = brains.wait(timeout=8)
        except subprocess.TimeoutExpired:
            brains.kill()
            code = None
        report("brains exits clean on sigterm", code == 0, f"exit={code}")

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
