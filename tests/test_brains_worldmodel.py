#!/usr/bin/env python3
"""Brains v2 layer-6 integration tests: the world model
(worldmodel.c - entities as property lists, the
consequence table, prediction, the map intake).

Runs the same full real stack as the step-3 suite (real
Yvonta API on real MariaDB via tests/step3fixtures.py,
real Axon, real Brains, tests/mockcortex.py as the LLM),
plus the C unit test (tests/test_worldmodel.c), which
proves the design's hot-coffee chain at engine level.

Checks (the layer's contract, design v2 sections 7 and
12 item 6):
  (1) live channels: a participant's entity rides into
      the prompt's world rendering with its live distance
      (0 m at the shared entry spawn, 27 m after walking
      away - outside hearing, inside nearby - 3 m after
      coming close), next to the room's name from the
      fetched map and the map-carried objects with their
      live consequence ("too hot to hold");
  (2) the approach appraisal: crossing into the hearing
      band after a far sighting fires the world model's
      ARRIVED appraisal exactly once ("came near" in the
      log); staying near does not refire it, and the join
      appraisal is not duplicated;
  (3) the map: Brains fetches the published geometry
      from the real API (log evidence, rooms + objects
      counted), and with the mapversions row gone the
      fetch 404s and Brains runs on without a map -
      the conversation still works;
  (4) the engine-level coffee test and the smart-object
      intake, proven by the C unit test (the design's
      section 7.4 property list in, pain + appraisal +
      the predicted consequence out; an objects array in
      the map becomes entities with consequences).

The objects array in phase 1's geometry is the Afterlife
section 3A intake shape, inserted straight into the
mapversions row by this suite (map authoring is the
API's surface, not Brains'); no live map carries objects
yet, so in production this intake is a code path waiting
for its source - the BUILDLOG says so plainly.

    python3 tests/test_brains_worldmodel.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs the same fixtures as the step-3 suite. Prints one
PASS/FAIL line per check; exit code 0 only if all pass.
Standard library only.
"""
import importlib.util
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

spec = importlib.util.spec_from_file_location(
    "llmsuite", os.path.join(HERE, "test_brains_llm.py"))
llm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(llm)
Human = llm.Human
CHAT, ENDSTREAM, WELCOME = llm.CHAT, llm.ENDSTREAM, llm.WELCOME

from fakeapi import GEOMETRY  # the step-1 fixture world

BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")

API_PORT = 18413
AXON_PORT = 18414
MOCK_PORT = 18415
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES

# The fixture geometry plus the section 3A objects array:
# the design's own mug (section 7.4) standing in the
# living room, and a bench a little further off. One
# adjustment to the fixture world: everybody spawns at
# the entry (-5, 0, 12) - the clone included - so the
# living room's box is stretched to cover the entry, and
# the clone stands in his living room from the welcome
# on. The mug stands some eleven metres from the entry,
# well inside the nearby band.
import copy
GEOMETRY_OBJECTS = copy.deepcopy(GEOMETRY)
for _room in GEOMETRY_OBJECTS["rooms"]:
    if _room["key"] == "living":
        _room["max"][2] = 14
GEOMETRY_OBJECTS["objects"] = [
    {"key": "mug", "name": "mug", "position": [-4.5, 0, 0.5],
     "room": "living",
     "properties": {"temperaturec": 85, "drinkable": 1, "fragile": 1,
                    "handletemperaturec": 40, "contents": "coffee"}},
    {"key": "bench", "name": "bench", "position": [-4.0, 0, 2.0],
     "room": "living", "properties": {"seat": 1}},
]

results = []


def report(name, ok, detail=""):
    results.append((name, ok))
    print(f"{'PASS' if ok else 'FAIL'}  {name}  {detail}", flush=True)


def read_file(path):
    try:
        with open(path, errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def wait_port(port, timeout=15):
    import socket
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def wait_log(logpath, needle, timeout=25):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if needle in read_file(logpath):
            return True
        time.sleep(0.2)
    return False


def mariadb(statement, user="root", password=None, host=None, db=None):
    argv = ["mariadb", "--batch", "--raw", "--skip-column-names"]
    if host:
        argv += ["-h", host]
    argv += ["-u", user]
    if password:
        argv += [f"-p{password}"]
    if db:
        argv += [db]
    argv += ["-e", statement]
    out = subprocess.run(argv, capture_output=True)
    if out.returncode != 0:
        raise RuntimeError(f"mariadb failed: {out.stderr.decode(errors='replace')}")
    return out.stdout.decode(errors="replace")


def system_message(dump):
    try:
        call = json.loads(read_file(dump))
    except Exception:
        return ""
    for message in call.get("messages") or []:
        if message.get("role") == "system":
            return message.get("content") or ""
    return ""


def main():
    tmp = tempfile.mkdtemp(prefix="brainsworld-")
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
        return proc, logpath

    def stop_brains(proc):
        proc.send_signal(signal.SIGTERM)
        try:
            return proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            return None

    def welcome_participant(logpath):
        m = re.search(r"welcome - participant (\d+)", read_file(logpath))
        return int(m.group(1)) if m else None

    def join_human(apikey, token):
        human = Human(AXON_URL)
        human.hello(apikey, token)
        w = human.wait_for(WELCOME, timeout=10)
        if w:
            human.participant = json.loads(w.decode())["participant"]
        return human

    def converse(human, clonepart, text, timeout=15):
        human.messages.clear()
        human.send(CHAT, text.encode())
        human.send(ENDSTREAM, b"")
        deadline = time.time() + timeout
        chats = []
        while time.time() < deadline:
            chats = human.clone_chats(clonepart)
            if len(chats) >= 3 and human.clone_endstream(clonepart):
                break
            human.poll(0.2)
        return chats

    # ============ the C unit test (the coffee test) ======
    unitbin = os.path.join(tmp, "test_worldmodel")
    build = subprocess.run(
        ["cc", "-std=c11", "-Wall", "-Wextra",
         "-I", os.path.join(HERE, "..", "src"),
         os.path.join(HERE, "test_worldmodel.c"),
         os.path.join(HERE, "..", "src", "worldmodel.c"),
         os.path.join(HERE, "..", "src", "emotion.c"),
         os.path.join(HERE, "..", "src", "body.c"),
         os.path.join(HERE, "..", "src", "log.c"),
         os.path.join(HERE, "..", "src", "commons.c"),
         os.path.join(HERE, "..", "src", "linkedlist.c"),
         "-lcjson", "-lm", "-o", unitbin],
        capture_output=True, text=True)
    if build.returncode != 0:
        report("(4) unit test compiles", False, build.stderr[-600:])
        return 1
    unit = subprocess.run([unitbin], capture_output=True, text=True)
    tail = unit.stdout.strip().splitlines()[-1] if unit.stdout.strip() else ""
    report("(4) unit test: the section 7.4 coffee chain end to end (prediction "
           "before contact, the burn's pain + appraisal, the safe handle, the "
           "cooling curve), the object intake, the approach band, the seat "
           "affordance, the rendering",
           unit.returncode == 0 and tail.endswith("0 failed"), tail)

    fixtures = None
    axonproc = None
    try:
        # --- fixtures: real API on real MariaDB --------------
        prep = subprocess.run(
            [sys.executable, os.path.join(HERE, "step3fixtures.py"),
             "prepare", tmp], capture_output=True, text=True)
        if prep.returncode != 0:
            report("setup: fixtures prepare", False, prep.stdout + prep.stderr)
            return 1
        apiconf = os.path.join(tmp, "yvontaapi.conf")
        with open(apiconf) as f:
            conftext = f.read().replace("port=0", f"port={API_PORT}")
        with open(apiconf, "w") as f:
            f.write(conftext)
        spawn([API, "--config", apiconf], os.path.join(tmp, "yvontaapi.log"))
        if not wait_port(API_PORT):
            report("setup: real api up", False,
                   read_file(os.path.join(tmp, "yvontaapi.log")))
            return 1
        fx = subprocess.run(
            [sys.executable, os.path.join(HERE, "step3fixtures.py"),
             "fixtures", tmp, str(API_PORT)], capture_output=True, text=True)
        if fx.returncode != 0:
            report("setup: fixtures built", False, fx.stdout + fx.stderr)
            return 1
        with open(os.path.join(tmp, "fixtures.json")) as f:
            fixtures = json.load(f)
        rijk = fixtures["rijk"]
        worldid = fixtures["worldid"]
        report("setup: real api + fixtures", True,
               f"clone rijk={rijk['cloneid']} world={worldid}")

        # the published geometry gains the objects array
        # (the same sha256-over-the-stored-text hash the
        # fixtures and the API use)
        geometry = json.dumps(GEOMETRY_OBJECTS, separators=(",", ":"),
                              sort_keys=True)
        geo_hash = hashlib.sha256(geometry.encode()).hexdigest()
        esc = geometry.replace("'", "''")
        mariadb(f"UPDATE mapversions SET geometry = '{esc}', "
                f"geometryhash = UNHEX('{geo_hash}') "
                f"WHERE worldid = {worldid}",
                user="yvontaapi", password="apitest-pass-0123456789",
                host="127.0.0.1", db="yvontaapi")

        # --- mock Cortex + real Axon --------------------------
        dump = os.path.join(tmp, "lastchat.json")
        embeddump = os.path.join(tmp, "lastembed.json")
        spawn([sys.executable, os.path.join(HERE, "mockcortex.py"),
               str(MOCK_PORT), dump, embeddump],
              os.path.join(tmp, "mockcortex.log"))
        if not wait_port(MOCK_PORT):
            report("setup: mock cortex up", False)
            return 1
        axonconf = os.path.join(tmp, "axon.conf")
        with open(axonconf, "w") as f:
            f.write(f"port={AXON_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")

        def start_axon():
            proc = spawn([AXON, "--config", axonconf],
                         os.path.join(tmp, "axon.log"))
            return proc if wait_port(AXON_PORT) else None

        axonproc = start_axon()
        if not axonproc:
            report("setup: axon up", False, read_file(os.path.join(tmp, "axon.log")))
            return 1

        memconf = [f"apibaseurl=http://127.0.0.1:{API_PORT}",
                   "memoryhost=127.0.0.1", "memoryport=3306",
                   f"memoryuser={fixtures['memoryuser']}",
                   f"memorypassword={fixtures['memorypass']}",
                   f"memorykey={fixtures['memorykey']}"]
        llmconf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                   "llmmodel=gemma2:2b",
                   "persona=Je bent Kloon Karel, een vriendelijke kloon.",
                   # The think loop is configured off in this
                   # suite (a budget of 0 is the design's own
                   # hard off); the think suite tests it.
                   "thinkbudgetperhour=0", "thinkmaxperconversation=0",
                   "consolidationbudgetpernight=0"]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] + extra

        mariadb(f"DROP DATABASE IF EXISTS clone{rijk['cloneid']}")

        # ============ phase 1: map with objects ==============
        brains, log1 = start_brains("een", brains_conf(rijk, memconf + llmconf))
        live = wait_log(log1, "step 3 live")
        logtext = read_file(log1)
        report("(3a) Brains fetches the published map from the real API: "
               "2 rooms and the 2 objects land in the model",
               live and f"worldmodel: map loaded for world {worldid}: "
               "2 room(s), 2 object(s)" in logtext,
               "" if live else logtext[-800:])
        clonepart = welcome_participant(log1)

        obs = join_human(rijk["apikey"], rijk["beptoken"])
        henk = join_human(rijk["apikey"], rijk["humantoken"])

        chats = converse(henk, clonepart, "Hallo Karel, wat staat er om je heen?")
        system = system_message(dump)
        report("(1a) the prompt's world rendering: the room by name, Henk at "
               "the shared spawn (0 m), the mug too hot to hold, the bench a seat",
               chats == SENTENCES
               and "I am in the Living room." in system
               and "Henk Human (a person, 0 m away" in system
               and "mug (85 C, too hot to hold)" in system
               and "bench (a seat)" in system,
               system.replace("\n", " | ")[:400])

        # Henk walks away from the entry, out past the
        # hearing band but still inside the nearby band
        # (27 m from the clone at the entry); Bep (still at
        # the entry, next to the clone) asks, so Henk's far
        # distance renders.
        moved = henk.move_to(-5.0, -15.0, tracker=obs)
        chats = converse(obs, clonepart, "Waar is Henk heen, Karel?")
        system = system_message(dump)
        report("(1b) after Henk walks off, the rendering carries his new "
               "distance (27 m)",
               moved and chats == SENTENCES
               and "Henk Human (a person, 27 m away" in system,
               system.replace("\n", " | ")[:400])
        logtext = read_file(log1)
        report("(2a) no approach appraisal yet: leaving the band is not "
               "an approach, and the join was appraised once at the join",
               "came near" not in logtext, "")

        # Henk comes back to 3 m from the clone: the
        # approach fires once, at the crossing.
        moved = henk.move_to(-5.0, 9.0, tracker=obs)
        near = wait_log(log1, "came near", timeout=15)
        logtext = read_file(log1)
        report("(2b) crossing into the hearing band after the far sighting "
               "fires the approach appraisal exactly once",
               moved and near and logtext.count("came near") == 1,
               f"count={logtext.count('came near')}")
        chats = converse(henk, clonepart, "Ik ben er weer, Karel.")
        system = system_message(dump)
        logtext = read_file(log1)
        report("(1c)+(2c) the rendering now shows 3 m, and staying near does "
               "not fire the approach again",
               chats == SENTENCES
               and "Henk Human (a person, 3 m away" in system
               and logtext.count("came near") == 1,
               system.replace("\n", " | ")[:400])
        code = stop_brains(brains)
        report("phase 1: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk.close()
        obs.close()

        # ============ phase 2: no map at all =================
        axonproc.terminate()
        axonproc.wait(timeout=8)
        procs.remove(axonproc)
        mariadb(f"DELETE FROM mapversions WHERE worldid = {worldid}",
                user="yvontaapi", password="apitest-pass-0123456789",
                host="127.0.0.1", db="yvontaapi")
        axonproc = start_axon()
        if not axonproc:
            report("setup: axon up without a map", False,
                   read_file(os.path.join(tmp, "axon.log")))
            return 1
        brains, log2 = start_brains("twee", brains_conf(rijk, memconf + llmconf))
        live = wait_log(log2, "step 3 live")
        logtext = read_file(log2)
        report("(3b) with no published map the fetch degrades gracefully: "
               "Brains logs it and runs on without one",
               live and "brain: no world map (no published map for this "
               "world); the world model runs without one" in logtext,
               "" if live else logtext[-800:])
        clonepart = welcome_participant(log2)
        obs = join_human(rijk["apikey"], rijk["beptoken"])
        henk = join_human(rijk["apikey"], rijk["humantoken"])
        chats = converse(henk, clonepart, "Hallo Karel, werkt het nog?")
        system = system_message(dump)
        report("(3c) without a map the conversation still works and the "
               "rendering falls back to what the wire itself says",
               chats == SENTENCES and "I am outdoors." in system
               and "Living room" not in system and "mug" not in system,
               system.replace("\n", " | ")[:400])
        code = stop_brains(brains)
        report("phase 2: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk.close()
        obs.close()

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
        if fixtures:
            try:
                mariadb(f"DROP DATABASE IF EXISTS clone{fixtures['rijk']['cloneid']}")
            except Exception:
                pass

    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
