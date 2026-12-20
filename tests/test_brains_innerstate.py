#!/usr/bin/env python3
"""Brains v2 layer-2 integration tests: inner state
(emotion + body).

Runs the same full real stack as the step-3 suite (real
Yvonta API on real MariaDB via tests/step3fixtures.py,
real Axon, real Brains, tests/mockcortex.py as the LLM),
plus the C unit test for the two new modules
(tests/test_innerstate.c), which ticks the dynamics
through hours in microseconds at the design's rates.

Checks (the layer's contract, design v2 sections 3, 6/7.3
and 12 item 2):
  (1) the prompt Cortex receives carries the emotion and
      body invars lines, and the emotion line moves after
      the events that should move it (an arrival raises
      interest/curiosity, being spoken to raises
      attentiveness, a shouting-shaped text appraises as
      conflict/frustration and tenses the body);
  (2) decay at the design's rates - proven exactly by the
      C unit test (nuances halve in minutes, mood settles
      and halves in hours, the body drains at day scale);
  (3) the inner state persists in the encrypted state
      table: rows emotionstate/mood/bodystate exist, and
      after a restart the loaded summary matches what the
      shutdown saved;
  (4) with no memorykey the state lives in RAM only and
      the invars lines still ride into the prompt.

    python3 tests/test_brains_innerstate.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs the same fixtures as the step-3 suite (MariaDB with
root socket access, the built Yvonta API). Prints one
PASS/FAIL line per check; exit code 0 only if all pass.
Standard library only.
"""
import importlib.util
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

BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")

API_PORT = 18193
AXON_PORT = 18194
MOCK_PORT = 18195
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES
SHOUT = "WAAROM ANTWOORD JE NIET GEWOON NORMAAL TEGEN MIJ"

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


def scalar(text):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[0].strip() if lines else ""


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
    tmp = tempfile.mkdtemp(prefix="brainsinner-")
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

    # ============ the C unit test (decay proof) ==========
    unitbin = os.path.join(tmp, "test_innerstate")
    build = subprocess.run(
        ["cc", "-std=c11", "-Wall", "-Wextra",
         "-I", os.path.join(HERE, "..", "src"),
         os.path.join(HERE, "test_innerstate.c"),
         os.path.join(HERE, "..", "src", "emotion.c"),
         os.path.join(HERE, "..", "src", "body.c"),
         os.path.join(HERE, "..", "src", "log.c"),
         os.path.join(HERE, "..", "src", "commons.c"),
         os.path.join(HERE, "..", "src", "linkedlist.c"),
         "-lcjson", "-lm", "-o", unitbin],
        capture_output=True, text=True)
    if build.returncode != 0:
        report("(2) unit test compiles", False, build.stderr[-600:])
        return 1
    unit = subprocess.run([unitbin], capture_output=True, text=True)
    tail = unit.stdout.strip().splitlines()[-1] if unit.stdout.strip() else ""
    report("(2) unit test: taxonomy, appraisal, saturation, decay + mood at the "
           "design's rates, blends, body dynamics, serialise roundtrip",
           unit.returncode == 0 and tail.endswith("passed"), tail)

    fixtures = None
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
        report("setup: real api + fixtures", True,
               f"clone rijk={rijk['cloneid']}")

        # --- mock Cortex + real Axon --------------------------
        dump = os.path.join(tmp, "lastchat.json")
        spawn([sys.executable, os.path.join(HERE, "mockcortex.py"),
               str(MOCK_PORT), dump], os.path.join(tmp, "mockcortex.log"))
        if not wait_port(MOCK_PORT):
            report("setup: mock cortex up", False)
            return 1
        axonconf = os.path.join(tmp, "axon.conf")
        with open(axonconf, "w") as f:
            f.write(f"port={AXON_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
        spawn([AXON, "--config", axonconf], os.path.join(tmp, "axon.log"))
        if not wait_port(AXON_PORT):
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
                   # V2 layer 4's think loop is configured off in
                   # this suite - a budget of 0 is the design's own
                   # hard off - so its calls never disturb this
                   # layer's exact counts. The think suite tests
                   # the loop with real budgets.
                   "thinkbudgetperhour=0", "thinkmaxperconversation=0",
                   "consolidationbudgetpernight=0"]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] + extra

        obs = join_human(rijk["apikey"], rijk["beptoken"])

        # ============ phase 1: fresh state, conversation ====
        mariadb(f"DROP DATABASE IF EXISTS clone{rijk['cloneid']}")
        brains, log1 = start_brains("een", brains_conf(rijk, memconf + llmconf))
        live = wait_log(log1, "step 3 live")
        logtext = read_file(log1)
        report("(setup) inner state starts at baseline on a fresh memory",
               live and "inner state on (emotion and body at baseline" in logtext
               and "inner state: fresh baselines (nothing stored yet)" in logtext,
               "" if live else logtext[-800:])
        clonepart = welcome_participant(log1)

        henk = join_human(rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        if not arrived:
            report("(setup) human walks up to the clone", False, "")
            return 1
        chats = converse(henk, clonepart, "Hallo Karel, vertel eens iets.")
        system = system_message(dump)
        emotion_lines = [ln for ln in system.splitlines()
                         if ln.startswith("Right now I feel")]
        body_lines = [ln for ln in system.splitlines()
                      if (ln.startswith("I am ") or ln.startswith("I feel "))
                      # The conversation block and V2 layer 6's
                      # world rendering also open with "I am"
                      # ("I am in a real conversation ...",
                      # "I am in the ...", "I am outdoors.");
                      # they are frame and situation, not the
                      # body line this check counts.
                      and not ln.startswith("I am in a real conversation")
                      and not ln.startswith("I am in the ")
                      and not ln.startswith("I am indoors")
                      and not ln.startswith("I am outdoors")]
        report("(1a) the prompt carries the emotion invars line, moved by the "
               "arrival + address (curiosity or attentiveness named)",
               chats == SENTENCES and len(emotion_lines) == 1
               and ("curiosity" in emotion_lines[0]
                    or "attentiveness" in emotion_lines[0]),
               emotion_lines[0] if emotion_lines else f"system={system!r}")
        report("(1b) the prompt carries the body invars line",
               len(body_lines) == 1
               and any(word in body_lines[0] for word in
                       ("rested", "tired", "exhausted", "sleepy", "tense",
                        "pain", "company", "alone")),
               body_lines[0] if body_lines else system[:200])
        report("(1e) the frame is first person and carries the "
               "conversation block verbatim: a real conversation, "
               "not a narration, with the length rule",
               chats == SENTENCES
               and "My name is Kloon Karel." in system
               and "I am in a real conversation with Henk Human." in system
               and "I speak as myself, the way people talk together. "
                   "I do not describe my surroundings or my feelings "
                   "like a story; I am in this conversation, not "
                   "narrating it." in system
               and "When the question is small, my answer is small "
                   "and to the point, without filler. When a matter "
                   "deserves more room, I take it, in my own way."
                   in system,
               system[:240])
        logtext = read_file(log1)
        report("(1c) the appraisals are logged with their causes",
               "emotion: appraised curiosity" in logtext
               and "emotion: appraised attentiveness" in logtext,
               "")

        # the state lands in the encrypted state table
        rows = "0"
        deadline = time.time() + 15
        while time.time() < deadline:
            rows = scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.state "
                "WHERE statekey IN ('emotionstate','mood','bodystate')"))
            if rows == "3":
                break
            time.sleep(0.5)
        payload = mariadb(
            f"SELECT payload FROM clone{rijk['cloneid']}.state "
            "WHERE statekey = 'emotionstate'", db=None) \
            if rows == "3" else ""
        report("(3a) the three inner-state rows are in the state table, encrypted",
               rows == "3" and "curiosity" not in payload,
               f"rows={rows}")

        # a shouting-shaped text appraises as conflict
        chats = converse(henk, clonepart, SHOUT)
        logtext = read_file(log1)
        report("(1d) a shouting-shaped text appraises frustration and tenses the body",
               chats == SENTENCES and "emotion: appraised frustration" in logtext
               and "body: tension +6" in logtext, "")

        code = stop_brains(brains)
        logtext = read_file(log1)
        m = re.search(r"inner state saved: strongest (\S+) (\d+)", logtext)
        saved = (m.group(1), int(m.group(2))) if m else None
        report("(3b) shutdown saves the inner state, with a summary line",
               code == 0 and saved is not None, str(saved))

        # ============ phase 2: restart loads the state =======
        brains, log2 = start_brains("twee", brains_conf(rijk, memconf + llmconf))
        live = wait_log(log2, "step 3 live")
        logtext = read_file(log2)
        m = re.search(r"inner state loaded from memory: strongest (\S+) (\d+)",
                      logtext)
        loaded = (m.group(1), int(m.group(2))) if m else None
        report("(3) after a restart the loaded state matches what was saved",
               live and saved is not None and loaded is not None
               and loaded[0] == saved[0] and abs(loaded[1] - saved[1]) <= 2,
               f"saved={saved} loaded={loaded}")
        code = stop_brains(brains)
        report("phase 2: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk.close()

        # ============ phase 3: memory off, RAM state =========
        brains, log3 = start_brains("drie", brains_conf(rijk, llmconf))
        wait_log(log3, "welcome - participant", timeout=20)
        clonepart = welcome_participant(log3)
        henk = join_human(rijk["apikey"], rijk["humantoken"])
        henk.move_to(-5.0, 4.0, tracker=obs)
        chats = converse(henk, clonepart, "Hallo Karel, daar ben ik weer.")
        system = system_message(dump)
        report("(4) with no memorykey the invars lines still ride into the prompt "
               "(RAM-only inner state)",
               chats == SENTENCES and "Right now I feel" in system
               and "I am rested" in system,
               system[:240])
        code = stop_brains(brains)
        report("phase 3: brains exits clean on sigterm", code == 0, f"exit={code}")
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
