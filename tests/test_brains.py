#!/usr/bin/env python3
"""Brains step-1 integration tests.

Spawns the real Axon binary and the real Brains binary.
Axon's userresolve is served by tests/fakeapi.py, a stand-in
with the same resolve/geometry shapes as the real Yvonta API
(the full stack needs MariaDB; this suite says so rather
than pretending). Axon runs text-only (no Cortex configured):
typed chat in, clone text out - exactly the step-1 path.

    python3 tests/test_brains.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Prints one PASS/FAIL line per test; exit code 0 only if all
pass. Standard library only (tests/wsclient.py is the
WebSocket client).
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

API_PORT = 18080
AXON_PORT = 18079
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."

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
    """A fake human Aura: hello, typed chat, movement intent.

    A reader thread drains the socket continuously (the
    pattern Axon's own suite uses): Axon sends nearby updates
    at 10 Hz while anything moves, and a client that polls
    lazily lets its receive buffer - and then Axon's
    per-session send ring, which drops under backpressure -
    eat the one update that mattered."""

    def __init__(self):
        self.ws = WSClient(AXON_URL).connect()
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
                return  # server closed, or our own close() did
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

    def of_type(self, type_):
        return [p for t, p in self.messages if t == type_]

    def move_to(self, tx, tz, timeout=25, tracker=None):
        # Axon's nearby updates exclude the receiver himself,
        # so a client never sees his own position: movement is
        # steered from a second client's view (the tracker),
        # the same pattern Axon's own suite uses.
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


def main():
    tmp = tempfile.mkdtemp(prefix="brainstest-")
    apilog = os.path.join(tmp, "fakeapi.log")
    axonlog = os.path.join(tmp, "axon.log")
    brainslog = os.path.join(tmp, "brains.log")
    badlog = os.path.join(tmp, "brains-bad.log")

    procs = []
    try:
        # --- fake API (userresolve for Axon) -------------------
        with open(apilog, "w") as lf:
            procs.append(subprocess.Popen(
                [sys.executable, os.path.join(HERE, "fakeapi.py"), str(API_PORT)],
                stdout=lf, stderr=subprocess.STDOUT))
        if not wait_port(API_PORT):
            report("setup: fake api up", False, read_file(apilog))
            return 1
        fixtures = json.loads(read_file("/tmp/apitest/fixtures.json"))
        apikey = fixtures["apikey"]
        henk_token = fixtures["human_userid_token"]
        karel_token = fixtures["clone_userid_token"]

        # --- real Axon, text-only ------------------------------
        axonconf = os.path.join(tmp, "axon.conf")
        with open(axonconf, "w") as f:
            f.write(f"port={AXON_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
        with open(axonlog, "w") as lf:
            procs.append(subprocess.Popen(
                [AXON, "--config", axonconf],
                stdout=lf, stderr=subprocess.STDOUT, cwd=tmp))
        if not wait_port(AXON_PORT):
            report("setup: axon up", False, read_file(axonlog))
            return 1

        # --- real Brains (the clone) ---------------------------
        brainsconf = os.path.join(tmp, "brains.conf")
        with open(brainsconf, "w") as f:
            f.write(f"axonurl={AXON_URL}\n")
            f.write(f"apikey={apikey}\n")
            f.write(f"userid={karel_token}\n")
            f.write(f"replytext={CANNED}\n")
        brains_out = open(brainslog, "w")
        brains = subprocess.Popen([BRAINS, "--config", brainsconf],
                                  stdout=brains_out, stderr=subprocess.STDOUT, cwd=tmp)
        procs.append(brains)

        # (a) the clone joins Axon: welcome on the Brains side
        clone_participant = None
        deadline = time.time() + 10
        while time.time() < deadline:
            m = re.search(r"welcome - participant (\d+)", read_file(brainslog))
            if m:
                clone_participant = int(m.group(1))
                break
            if brains.poll() is not None:
                break
            time.sleep(0.1)
        report("(a) brains joins axon (hello accepted, welcome received)",
               clone_participant is not None,
               read_file(brainslog).strip().splitlines()[-1] if read_file(brainslog) else "")

        # --- fake human joins ----------------------------------
        henk = Human()
        henk.hello(apikey, henk_token)
        w = henk.wait_for(WELCOME, timeout=10)
        if w:
            henk.participant = json.loads(w.decode())["participant"]
        report("(a) human joins and sees the clone nearby",
               w is not None and clone_participant is not None
               and henk.wait_for(MOVEMENT, timeout=10,
                                 pred=lambda p: clone_participant in henk.positions) is not None)

        # an observer human, to steer henk by (nearby updates
        # exclude the receiver himself - see move_to)
        obs = Human()
        obs.hello(apikey, fixtures["bep_userid_token"])
        ow = obs.wait_for(WELCOME, timeout=10)
        if ow:
            obs.participant = json.loads(ow.decode())["participant"]

        # walk up to the clone (same room, hearing range)
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        report("(b) human walks up to the clone", arrived,
               f"henk={obs.positions.get(henk.participant)}")
        obs.close()  # steering done; henk's own view suffices now

        # (c) typed chat + endstream -> canned reply + endstream
        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, kun je me horen?".encode())
        henk.send(ENDSTREAM, b"")
        reply = henk.wait_for(CHAT, timeout=10,
                              pred=lambda p: len(p) > 8 and p[8:] == CANNED.encode())
        header_ok = False
        if reply:
            part, _seq = struct.unpack_from("<II", reply, 0)
            header_ok = part == clone_participant
        end = henk.wait_for(ENDSTREAM, timeout=5,
                            pred=lambda p: len(p) == 8
                            and struct.unpack_from("<I", p, 0)[0] == clone_participant)
        report("(c) final text -> canned reply + endstream from the clone",
               reply is not None and header_ok and end is not None)

        # (d) the reply came with movement intent: the clone
        # turned to face the human (heading ~ pi from (-5,0,0)
        # toward (-5,0,4))
        facing = None
        deadline = time.time() + 5
        while time.time() < deadline:
            henk.poll(0.2)
            state = henk.positions.get(clone_participant)
            if state:
                facing = state[3]
                if abs((facing - math.pi + math.pi) % (2 * math.pi) - math.pi) < 0.35:
                    break
        report("(d) clone turned to face the speaker (movement intent)",
               facing is not None
               and abs((facing - math.pi + math.pi) % (2 * math.pi) - math.pi) < 0.35,
               f"heading={facing}")

        # (e) a second turn, typed chat WITHOUT endstream:
        # the settle path must answer it too
        henk.messages.clear()
        henk.send(CHAT, "Nog een vraag zonder endstream.".encode())
        reply2 = henk.wait_for(CHAT, timeout=10,
                               pred=lambda p: len(p) > 8 and p[8:] == CANNED.encode())
        report("(e) typed chat without endstream is answered too (settle)",
               reply2 is not None)

        # (f) clean shutdown: SIGTERM -> bye -> presence left,
        # exit code 0
        brains.send_signal(signal.SIGTERM)
        left = henk.wait_for(PRESENCE, timeout=5,
                             pred=lambda p: (lambda j: j.get("participant") == clone_participant
                                             and j.get("joined") is False)(json.loads(p.decode())))
        try:
            exitcode = brains.wait(timeout=5)
        except subprocess.TimeoutExpired:
            exitcode = None
        log = read_file(brainslog)
        report("(f) sigterm -> bye sent, clone leaves, exit 0",
               left is not None and exitcode == 0 and "bye sent" in log,
               f"exit={exitcode}")
        henk.close()

        # (g) refused hello: a wrong userid token must end the
        # process (error logged, nonzero exit, no retry loop)
        badconf = os.path.join(tmp, "brains-bad.conf")
        with open(badconf, "w") as f:
            f.write(f"axonurl={AXON_URL}\n")
            f.write(f"apikey={apikey}\n")
            f.write("userid=verkeerde-token-0123456789\n")
            f.write(f"replytext={CANNED}\n")
        with open(badlog, "w") as lf:
            bad = subprocess.Popen([BRAINS, "--config", badconf],
                                   stdout=lf, stderr=subprocess.STDOUT, cwd=tmp)
        try:
            badexit = bad.wait(timeout=10)
        except subprocess.TimeoutExpired:
            badexit = None
            bad.kill()
        badlogtext = read_file(badlog)
        report("(g) refused hello -> error logged, process exits nonzero",
               badexit not in (0, None) and "axon error" in badlogtext,
               f"exit={badexit}")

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
