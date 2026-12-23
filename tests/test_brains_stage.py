#!/usr/bin/env python3
"""Brains stage tests (design v2 section 5A).

Section 5A made the conversation prompt a small room -
the stage - after Bram's and Gandhi's fragment loops of
2026-12-22: replies collapsed into repeated fragments
("Five. Three.", "...Dust.") on every model Dirk tried,
because the prompt served the clone his whole loaded
history and his raw recalled utterances back to him.
This suite proves the two halves of the fix on the
conversation path:

  (1) the history cap: with stagemaxturns=2 a clone with
      a longer session history prompts with only the
      last two turns - a poisoned early turn's words
      are nowhere in the captured request, while the
      newest turn is;
  (2) the speech gate's repeat check: the mock answers
      a second, different question with the exact short
      reply it gave before; the gate holds it, logs the
      hold, and regenerates once with the repeated text
      named as forbidden in the request - the listener
      hears the corrected answer, never the repeat;
  (3) a persistent repeat (the mock repeats even under
      the ban) ends in the fallback sentence: the
      repeated text is never sent, and the history the
      next prompt carries holds the fallback, not the
      repeat;
  (4) a normal turn after all that still works, and its
      prompt tells the whole story of the gate in its
      assistant history: moon once, sun once, fallback
      once;
  (5) the card's anchor facts (the cardfacts key, added
      the same day after the live A/B on Dirk's real
      Cortex showed a card with facts ends the model's
      confabulation): unset, no facts line stands in the
      system content at all; set, the facts stand
      directly under the persona under Brains' own
      heading "What I know about myself: "; a value that
      already opens with that heading is served with
      the heading once, not twice; and a value near the
      config's own length cap is served whole and the
      clone still answers - nothing breaks.

Raw recall's absence from the prompt is proven where
recall actually runs - the retrieval suite, whose
prompt assertions turned to section 5A with this step.
Same harness shape as tests/test_brains_narration.py
(the real Axon binary, the real Brains binary,
tests/fakeapi.py, tests/mockcortex.py with its
"herhaal" shapes). The real Cortex/Ollama is not on
this machine; this suite says so rather than
pretending.

    python3 tests/test_brains_stage.py [brains-binary] [axon-binary]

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

API_PORT = 18290
AXON_PORT = 18289
MOCK_PORT = 18292
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = "mockcortex-testkey-0123456789"

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
MAAN = "De maan schijnt over de velden."
ZON = "De zon komt op achter de heuvels."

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
    tmp = tempfile.mkdtemp(prefix="brainsstagetest-")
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

    def start_brains(tag, extraconf):
        conf = os.path.join(tmp, f"brains-{tag}.conf")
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
            ] + extraconf) + "\n")
        logpath = os.path.join(tmp, f"brains-{tag}.log")
        proc = spawn([BRAINS, "--config", conf], logpath)
        return proc, logpath, wait_clone(logpath)

    def stop_brains(proc):
        proc.send_signal(signal.SIGTERM)
        try:
            return proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            return None

    def join_human(token):
        human = Human(AXON_URL)
        human.hello(apikey, token)
        w = human.wait_for(WELCOME, timeout=10)
        if w:
            human.participant = json.loads(w.decode())["participant"]
        return human

    def walk_up(human):
        obs = Human(AXON_URL)
        obs.hello(apikey, bep_token)
        ow = obs.wait_for(WELCOME, timeout=10)
        if ow:
            obs.participant = json.loads(ow.decode())["participant"]
        arrived = human.move_to(-5.0, 4.0, tracker=obs)
        obs.close()
        return arrived

    def last_request(marker, timeout=10):
        """The mock's dumped last chat request whose last
        user message holds the marker word."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                request = json.loads(read_file(dump))
            except ValueError:
                request = {}
            users = [m.get("content") or "" for m in request.get("messages") or []
                     if m.get("role") == "user"]
            if users and marker in users[-1]:
                return request
            time.sleep(0.2)
        return {}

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

        # ============ run 1: the history cap (1) ==============
        brains, logpath, clonepart = start_brains("cap", ["stagemaxturns=2"])
        henk = join_human(henk_token)
        arrived = walk_up(henk)
        report("setup run 1: brains joins axon, human walks up",
               clonepart is not None and arrived)

        converse(henk, clonepart, "Vertel over het alfawoord, Karel.")
        converse(henk, clonepart, "Vertel over het betawoord, Karel.")
        converse(henk, clonepart, "Vertel over het gammawoord, Karel.")
        converse(henk, clonepart, "Vertel over het deltawoord, Karel.")
        request = last_request("deltawoord")
        whole = json.dumps(request)
        history = [m.get("content") or "" for m in request.get("messages") or []
                   if m.get("role") in ("user", "assistant")][:-1]
        report("(1) stagemaxturns=2: the prompt's history holds only "
               "the last two turns - the newest question is there, "
               "the poisoned early words are nowhere in the request",
               any("gammawoord" in h for h in history)
               and "alfawoord" not in whole and "betawoord" not in whole,
               f"history={history}")
        henk.close()
        code = stop_brains(brains)
        report("run 1: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ run 2: the repeat gate (2)(3)(4) ========
        brains, logpath, clonepart = start_brains("gate", [])
        henk = join_human(henk_token)
        arrived = walk_up(henk)
        report("setup run 2: brains joins axon, human walks up",
               clonepart is not None and arrived)

        # a first short answer: fresh, spoken as it comes
        chats = converse(henk, clonepart, "Vertel eens iets over herhaal een.")
        report("(2a) the first short answer is spoken whole",
               chats == [MAAN], f"chats={chats}")

        # a different question, the same short answer from
        # the model: held, regenerated under a ban, and the
        # listener hears only the corrected answer
        chats = converse(henk, clonepart, "En wat zeg je op herhaal twee?")
        logtext = read_file(logpath)
        report("(2b) the repeated answer is held and regenerated: "
               "the listener hears the corrected answer, never "
               "the repeat, and the hold is logged",
               chats == [ZON] and "reply held: repeat of earlier reply" in logtext
               and "regenerating once" in logtext,
               f"chats={chats}")
        request = last_request("herhaal twee")
        system = " ".join(m.get("content") or "" for m in request.get("messages") or []
                          if m.get("role") == "system")
        report("(2c) the regeneration request names the repeated "
               "text as forbidden",
               "You already said:" in system and MAAN in system,
               system[-260:])
        report("(5a) with cardfacts unset, no facts line stands "
               "in the system content - the prompt is exactly "
               "the section 5A shape",
               "What I know about myself" not in system)

        # a third question whose answer repeats the second
        # reply - and repeats again under the ban: the
        # fallback sentence closes the turn, the repeat is
        # never spoken
        chats = converse(henk, clonepart, "En herhaalblijf drie dan?")
        logtext = read_file(logpath)
        report("(3) a persistent repeat ends in the fallback "
               "sentence; the repeated text is never sent",
               chats == [FALLBACK]
               and "the regeneration repeated it too" in logtext,
               f"chats={chats}")

        # a normal turn: its prompt history proves what the
        # history kept of the gate's turns - moon once, sun
        # once, fallback once, the repeat nowhere as a reply
        chats = converse(henk, clonepart, "Hallo Karel, vertel eens iets.")
        request = last_request("Hallo Karel")
        assistants = [m.get("content") or "" for m in request.get("messages") or []
                      if m.get("role") == "assistant"]
        report("(4) a normal turn still works, and its history "
               "holds each delivered reply exactly once - the "
               "held repeat was never stored as a reply",
               chats and assistants.count(MAAN) == 1
               and assistants.count(ZON) == 1
               and assistants.count(FALLBACK) == 1,
               f"assistants={assistants}")
        henk.close()
        code = stop_brains(brains)
        report("run 2: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ run 3: the card facts (5b) ==============
        FACTS = ("Cole Air began in 1984 when my flight was cancelled "
                 "at an airport; I hired a small plane myself, wrote "
                 "the destination and a price on a blackboard, and "
                 "sold the empty seats.")
        brains, logpath, clonepart = start_brains("facts", [f"cardfacts={FACTS}"])
        henk = join_human(henk_token)
        arrived = walk_up(henk)
        report("setup run 3: brains joins axon, human walks up",
               clonepart is not None and arrived)

        chats = converse(henk, clonepart, "Vertel eens over het ankerschip, Karel.")
        request = last_request("ankerschip")
        system3 = "\n".join(m.get("content") or "" for m in request.get("messages") or []
                            if m.get("role") == "system")
        report("(5b) cardfacts stands directly under the persona, "
               "under Brains' own heading, exactly once - and the "
               "clone answers as usual",
               bool(chats)
               and "I am Kloon Karel, a friendly clone.\n"
                   "What I know about myself: " + FACTS in system3
               and system3.count("What I know about myself:") == 1,
               system3[:240])
        henk.close()
        code = stop_brains(brains)
        report("run 3: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ run 4: pre-headed, near-cap facts (5c) ==
        LONGFACTS = "What I know about myself: " + \
            "The lighthouse stands at the end of the pier. " * 21
        brains, logpath, clonepart = start_brains("factslong",
                                                  [f"cardfacts={LONGFACTS}"])
        henk = join_human(henk_token)
        arrived = walk_up(henk)
        report("setup run 4: brains joins axon, human walks up",
               clonepart is not None and arrived)

        chats = converse(henk, clonepart, "Vertel eens over het vuurtorenlicht, Karel.")
        request = last_request("vuurtorenlicht")
        system4 = "\n".join(m.get("content") or "" for m in request.get("messages") or []
                            if m.get("role") == "system")
        report("(5c) a value that already opens with the heading "
               "keeps it once, not twice; a near-cap value is "
               "served whole and the clone still answers",
               bool(chats)
               and system4.count("What I know about myself:") == 1
               and "The lighthouse stands at the end of the pier." in system4
               and system4.count("lighthouse stands") == 21,
               f"prefixcount={system4.count('What I know about myself:')}")
        henk.close()
        code = stop_brains(brains)
        report("run 4: brains exits clean on sigterm", code == 0, f"exit={code}")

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
