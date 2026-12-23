#!/usr/bin/env python3
"""Brains v2 layer-7 integration tests: consolidation and self.

Runs the full real stack of the step-3 suite (real Yvonta
API on real MariaDB, real Axon, real Brains) with the mock
Cortex extended for layer 7: the consolidation call (system
names itself the "nightly consolidation") is answered by
the mock's mechanical consolidator - see
consolidation_answer() in mockcortex.py - and the review
answers trait verdicts for thoughts holding "geduldig".
Days are scripted the way the earlier layers scripted
them: the droom window is opened by config, and a day is
ended by aging the stored experiences in MariaDB, so the
nightly consolidation settles them (it settles ended days
only - what was lived today waits for tomorrow night).

Checks (the layer's contract):
  (1) the social circle (design 4.8): two warm visits by
      Henk open his significance at 10 at the first
      consolidation and leave him at metonce; a third warm
      visit promotes him metonce -> acquaintance exactly
      when the repeated-warm-episodes rule is met, with
      significance moving by its own step (10 -> 20) and
      the log's change line naming the causing experience;
  (2) drift: promoted further to friend (significance 30),
      Henk unseen for 75+ days steps back one tier and
      loses 5 significance in one consolidation;
  (3) the trait rule (design 8): a review's trait proposal
      does NOT move the trait on one day ("evidence on 1
      of 3 separate days"), nor on two days (the negative),
      and moves it by one small step (50 -> 55) when the
      evidence spans three separate days; the moved trait
      then stands in a captured prompt;
  (4) consolidation distils a fact repeated across
      experiences into a facts record (encrypted: the raw
      payload holds no plaintext; the log names the kind,
      the source count and the certainty), and re-ranks
      importance with the night's distance: cited
      experiences 50 -> 60, an uncited one 50 -> 45;
  (5) after a droom the self-narrative's second volume has
      a new entry, and a later conversation's captured
      prompt carries the self block: the self fact, the
      preference and the living volume's line;
  (6) the inherited (original*) circle fields are never
      written by any of this: they stay NULL for a clone
      without a biography, in both databases used here.

    python3 tests/test_brains_self.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs the same local stack as the step-3 suite. Prints one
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
from datetime import datetime, timedelta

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

API_PORT = 18333
AXON_PORT = 18334
MOCK_PORT = 18335
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES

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


def wait_log(logpath, needle, timeout=40):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if needle in read_file(logpath):
            return True
        time.sleep(0.2)
    return False


def wait_log_count(logpath, needle, want, timeout=40):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if read_file(logpath).count(needle) >= want:
            return True
        time.sleep(0.2)
    return False


def mariadb(statement, user="root", password=None, host=None, raw=False,
            db=None):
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
        raise RuntimeError(
            f"mariadb failed: {out.stderr.decode(errors='replace')}")
    return out.stdout if raw else out.stdout.decode(errors="replace")


def scalar(text):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[0].strip() if lines else ""


def main():
    tmp = tempfile.mkdtemp(prefix="brainsself-")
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

    def join_human(url, apikey, token):
        human = Human(url)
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

    fixtures = None
    try:
        # --- fixtures: real API on real MariaDB --------------
        prep = subprocess.run(
            [sys.executable, os.path.join(HERE, "step3fixtures.py"),
             "prepare", tmp], capture_output=True, text=True)
        if prep.returncode != 0:
            report("setup: fixtures prepare", False,
                   prep.stdout + prep.stderr)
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
        cid = rijk["cloneid"]
        report("setup: real api + fixtures", True, f"clone rijk={cid}")

        # --- mock Cortex and one Axon (text mode) ------------
        dump = os.path.join(tmp, "lastchat.json")
        embeddump = os.path.join(tmp, "embeds.jsonl")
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
        spawn([AXON, "--config", axonconf], os.path.join(tmp, "axon.log"))
        if not wait_port(AXON_PORT):
            report("setup: axon up", False,
                   read_file(os.path.join(tmp, "axon.log")))
            return 1

        memconf = [f"apibaseurl=http://127.0.0.1:{API_PORT}",
                   "memoryhost=127.0.0.1", "memoryport=3306",
                   f"memoryuser={fixtures['memoryuser']}",
                   f"memorypassword={fixtures['memorypass']}",
                   f"memorykey={fixtures['memorykey']}"]
        later = datetime.now() + timedelta(hours=3)
        droom_off = f"thinkdroomstart={later.hour * 60 + later.minute}"
        now = datetime.now()
        droom_now = (f"thinkdroomstart={now.hour * 60 + now.minute}",
                     "thinkdroomminutes=10")
        llmconf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                   "llmmodel=gemma2:2b",
                   "persona=Je bent Kloon Karel, een vriendelijke kloon."]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
                + memconf + llmconf + extra

        # Visits/droom runs: no idle thinking, conversation
        # thinking on, a generous nightly pool.
        thinkconf = ["thinktickseconds=1", "thinkidleseconds=600",
                     "thinkbudgetperhour=100000",
                     "thinkmaxperconversation=100000",
                     "consolidationbudgetpernight=100000"]
        thinkconf_zero = ["thinktickseconds=1", "thinkidleseconds=600",
                          "thinkbudgetperhour=0",
                          "thinkmaxperconversation=0",
                          "consolidationbudgetpernight=0", droom_off,
                          # section 5A: the prompt-capture runs
                          # below prove the self block's full
                          # rendering, so the stage's line cap
                          # is opened for them; the cap itself
                          # is proven in the stage suite.
                          "stagemaxlines=12"]

        def circle():
            """The persons' clone-side labels, by row. A
            person row is created when someone first
            converses (the silent observer never gets
            one), so in these phases row 1 is Henk, the
            only speaker."""
            rows = mariadb(
                f"SELECT IFNULL(clonekind, ''), "
                f"IFNULL(clonecloseness, ''), "
                f"IFNULL(clonesignificance, -1) "
                f"FROM clone{cid}.persons ORDER BY id")
            lines = [ln.split("\t") for ln in rows.splitlines()
                     if ln.strip()]
            return lines

        def henk_circle():
            rows = circle()
            return rows[0] if rows else []

        def inherited_rows():
            return int(scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{cid}.persons "
                f"WHERE originalkind IS NOT NULL "
                f"OR originalcloseness IS NOT NULL "
                f"OR originalsignificance IS NOT NULL")) or 0)

        def visit_ids(logpath):
            return [int(m.group(1)) for m in re.finditer(
                r"visit of participant \d+ stored as experience (\d+)",
                read_file(logpath))]

        def visit_valences(logpath):
            return [int(m.group(1)) for m in re.finditer(
                r"stored as experience \d+ \(emotion [^,]*, valence "
                r"(-?\d+)\)", read_file(logpath))]

        def age_experiences(days, where="1=1"):
            mariadb(
                f"UPDATE clone{cid}.experiences SET "
                f"createdat = createdat - INTERVAL {days} DAY, "
                f"eventtime = eventtime - INTERVAL {days} DAY "
                f"WHERE {where}")

        def visit(token, clonepart, tracker, text):
            human = join_human(AXON_URL, rijk["apikey"], token)
            human.move_to(-5.0, 4.0, tracker=tracker)
            chats = converse(human, clonepart, text)
            human.close()
            return chats

        def warm_visit(token, clonepart, tracker, logpath, seen):
            """A praise visit that stays until the praise
            has landed in the inner state: the think worker
            classifies the exchange, the main thread drains
            the appraisal once a second, and only then does
            the stored visit's feeling snapshot carry the
            warmth. Leaving earlier stores the visit with
            the day's earlier weather instead (the first
            run of this suite measured exactly that: a
            first visit stored at valence -9, its praise
            still in flight)."""
            human = join_human(AXON_URL, rijk["apikey"], token)
            human.move_to(-5.0, 4.0, tracker=tracker)
            converse(human, clonepart, praise)
            wait_log_count(logpath, "classified as praise",
                           seen + 1, timeout=25)
            time.sleep(3)
            human.close()

        def droom_run(name):
            """Start Brains with the droom open now and wait
            for the night's consolidation to complete."""
            brains, logpath = start_brains(
                name, brains_conf(rijk, thinkconf + list(droom_now)))
            live = wait_log(logpath, "step 3 live")
            done = wait_log(logpath, "consolidation complete",
                            timeout=60)
            return brains, logpath, live and done

        praise = "Wat prachtig dat je er bent, Karel."

        # ============ phase 1: the circle opens, then a
        # promotion exactly at the rule (1) ================
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        brains, log_1 = start_brains(
            "p1", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_1, "step 3 live")
        clonepart = welcome_participant(log_1)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        report("(setup) phase 1: brains live", live
               and clonepart is not None)
        warm_visit(rijk["humantoken"], clonepart, obs, log_1, 0)
        warm_visit(rijk["humantoken"], clonepart, obs, log_1, 1)
        deadline = time.time() + 20
        while time.time() < deadline and len(visit_ids(log_1)) < 2:
            time.sleep(0.2)
        valences = visit_valences(log_1)
        report("(1a) warm visits: a praise visit is stored with "
               "a positive feeling snapshot (valence > 0) - the "
               "warmth the circle's rule weighs",
               len(valences) >= 2 and all(v > 0 for v in valences[:2]),
               f"valences={valences}")
        code = stop_brains(brains)
        age_experiences(1)
        brains, log_1b, ok = droom_run("p1b")
        first = henk_circle()
        report("(1b) the first consolidation opens Henk's "
               "significance at 10 and leaves him at metonce: "
               "two warm episodes are not yet the rule's three",
               ok and len(first) >= 3 and first[1] == "metonce"
               and first[2] == "10"
               and "significance opens at 10" in read_file(log_1b),
               f"circle={first}")
        code = stop_brains(brains)
        # the third warm visit, on a fresh day
        brains, log_1c = start_brains(
            "p1c", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_1c, "step 3 live")
        clonepart = welcome_participant(log_1c)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        warm_visit(rijk["humantoken"], clonepart, obs, log_1c, 0)
        deadline = time.time() + 20
        while time.time() < deadline and len(visit_ids(log_1c)) < 1:
            time.sleep(0.2)
        third = visit_ids(log_1c)
        code = stop_brains(brains)
        obs.close()
        age_experiences(1)
        brains, log_1d, ok = droom_run("p1d")
        promoted = henk_circle()
        logtext = read_file(log_1d)
        report("(1c) the third warm episode promotes exactly at "
               "the rule: metonce -> acquaintance, significance "
               "10 -> 20 by its own step, the change line naming "
               "the causing experience",
               ok and len(promoted) >= 3
               and promoted[1] == "acquaintance"
               and promoted[2] == "20"
               and third
               and f"Henk Human metonce -> acquaintance (repeated warm "
                   f"episodes, experience {third[0]})" in logtext,
               f"circle={promoted} third={third}")
        code = stop_brains(brains)
        report("phase 1: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase 2: one more promotion, then
        # drift (2) ========================================
        brains, log_2 = start_brains(
            "p2", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_2, "step 3 live")
        clonepart = welcome_participant(log_2)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        for seen in range(3):
            warm_visit(rijk["humantoken"], clonepart, obs, log_2,
                       seen)
        deadline = time.time() + 30
        while time.time() < deadline and len(visit_ids(log_2)) < 3:
            time.sleep(0.2)
        code = stop_brains(brains)
        obs.close()
        age_experiences(1)
        brains, log_2b, ok = droom_run("p2b")
        friend = henk_circle()
        report("(2a) three more warm episodes promote again: "
               "acquaintance -> friend, significance 20 -> 30",
               ok and len(friend) >= 3 and friend[1] == "friend"
               and friend[2] == "30"
               and "Henk Human acquaintance -> friend" in read_file(log_2b),
               f"circle={friend}")
        code = stop_brains(brains)
        # 75 days of absence for every lived experience
        age_experiences(75, where="origin = 'lived'")
        brains, log_2c, ok = droom_run("p2c")
        drifted = henk_circle()
        logtext = read_file(log_2c)
        report("(2b) drift: after 75+ days unseen the tier "
               "steps down once (friend -> acquaintance) and "
               "significance drifts 30 -> 25, both logged as "
               "drift with the absence counted",
               ok and len(drifted) >= 3
               and drifted[1] == "acquaintance"
               and drifted[2] == "25"
               and "Henk Human friend -> acquaintance (drift" in logtext
               and "significance 30 -> 25 (drift" in logtext,
               f"circle={drifted}")
        code = stop_brains(brains)
        report("(6a) the inherited fields stayed empty through "
               "the circle's whole life so far (no biography, "
               "no import - nothing may write them)",
               inherited_rows() == 0,
               f"inherited={inherited_rows()}")
        time.sleep(0.5)

        # ============ phase 3: the trait rule (3) ==========
        geduldig = "Je was geduldig vandaag, Karel."
        brains, log_3 = start_brains(
            "p3", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_3, "step 3 live")
        clonepart = welcome_participant(log_3)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs, geduldig)
        proposed1 = wait_log(
            log_3, "trait patient proposed up: evidence on 1 of 3 "
                   "separate days", timeout=60)
        stored1 = wait_log(
            log_3, "the trait proposal for patient is stored as "
                   "thought", timeout=20)
        logtext = read_file(log_3)
        report("(3a) one day of evidence does not move a trait: "
               "the review proposes, the rule holds it at 1 of 3 "
               "days and stores the proposal as a thought",
               proposed1 and stored1
               and "trait patient 50 ->" not in logtext,
               f"proposed={proposed1} stored={stored1}")
        code = stop_brains(brains)
        maxthought = int(scalar(mariadb(
            f"SELECT COALESCE(MAX(id), 0) FROM clone{cid}.experiences "
            f"WHERE origin = 'thought'")) or 0)
        age_experiences(2, where=f"origin = 'thought' AND id <= "
                                 f"{maxthought}")
        brains, log_3b = start_brains(
            "p3b", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_3b, "step 3 live")
        clonepart = welcome_participant(log_3b)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs, geduldig)
        proposed2 = wait_log(
            log_3b, "trait patient proposed up: evidence on 2 of 3 "
                    "separate days", timeout=60)
        logtext = read_file(log_3b)
        report("(3b) two days are not enough (the negative): "
               "the evidence stands at 2 of 3 days and the trait "
               "still has not moved",
               proposed2 and "trait patient 50 ->" not in logtext,
               f"proposed={proposed2}")
        code = stop_brains(brains)
        maxthought2 = int(scalar(mariadb(
            f"SELECT COALESCE(MAX(id), 0) FROM clone{cid}.experiences "
            f"WHERE origin = 'thought'")) or 0)
        age_experiences(1, where=f"origin = 'thought' AND id > "
                                 f"{maxthought} AND id <= {maxthought2}")
        brains, log_3c = start_brains(
            "p3c", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_3c, "step 3 live")
        clonepart = welcome_participant(log_3c)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs, geduldig)
        moved = wait_log(log_3c, "self: trait patient 50 -> 55",
                         timeout=60)
        report("(3c) three separate days move the trait by one "
               "small step: patient 50 -> 55, the old value kept "
               "in the trait's history (the log names the move "
               "and its evidence)",
               moved
               and "evidence from" in read_file(log_3c)
               and "separate days; the old value is kept"
               in read_file(log_3c),
               f"moved={moved}")
        code = stop_brains(brains)
        obs.close()
        # the moved trait in a captured prompt (zero think
        # budgets: the reply call is the dump's last writer)
        brains, log_3d = start_brains(
            "p3d", brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_3d, "step 3 live")
        clonepart = welcome_participant(log_3d)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs,
              "Vertel nog eens hoe je je voelt.")
        prompt = read_file(dump)
        report("(3d) after a restart the moved trait stands in "
               "the prompt's self block: 'My character: "
               "patient (55).'",
               live and "My character: patient (55)." in prompt,
               f"found={'patient (55)' in prompt}")
        code = stop_brains(brains)
        obs.close()
        time.sleep(0.5)

        # ============ phase 4: facts and re-ranking (4) ====
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        brains, log_4 = start_brains(
            "p4", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_4, "step 3 live")
        clonepart = welcome_participant(log_4)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        report("(setup) phase 4: brains live", live
               and clonepart is not None)
        visit(rijk["humantoken"], clonepart, obs,
              "De perenboom in je tuin draagt dit jaar goed.")
        visit(rijk["humantoken"], clonepart, obs,
              "De perenboom bloeit weer prachtig dit voorjaar.")
        visit(rijk["humantoken"], clonepart, obs,
              "De trein naar Utrecht vertrekt vanaf spoor vijf.")
        deadline = time.time() + 30
        while time.time() < deadline and len(visit_ids(log_4)) < 3:
            time.sleep(0.2)
        ids = visit_ids(log_4)
        before = mariadb(
            f"SELECT id, importance FROM clone{cid}.experiences "
            f"WHERE origin = 'lived' ORDER BY id")
        code = stop_brains(brains)
        obs.close()
        age_experiences(1)
        brains, log_4b, ok = droom_run("p4b")
        logtext = read_file(log_4b)
        factcount = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.facts")) or 0)
        rawpayloads = mariadb(f"SELECT payload FROM clone{cid}.facts",
                              raw=True)
        after = {}
        for ln in mariadb(
                f"SELECT id, importance FROM clone{cid}.experiences "
                f"WHERE origin = 'lived' ORDER BY id").splitlines():
            parts = ln.split("\t")
            if len(parts) == 2:
                after[int(parts[0])] = int(parts[1])
        report("(4a) consolidation distils the repeated fact "
               "into a facts record: stored encrypted (no "
               "plaintext in the raw payload), the log naming "
               "kind, self, source count and certainty",
               ok and factcount >= 1
               and b"perenboom" not in rawpayloads
               and "consolidation stored fact" in logtext
               and "(kind fact, self 0, 2 source(s), certainty "
                   "inferred)" in logtext,
               f"facts={factcount} payloadbytes={len(rawpayloads)}")
        report("(4b) importance is re-ranked with the night's "
               "distance: the fact's two sources 50 -> 60, the "
               "uncited visit 50 -> 45",
               len(ids) >= 3
               and after.get(ids[0]) == 60
               and after.get(ids[1]) == 60
               and after.get(ids[2]) == 45,
               f"ids={ids} after={after} before={before!r}")
        code = stop_brains(brains)
        time.sleep(0.5)

        # ============ phase 5: the narrative and the self
        # in the prompt (5, 6) ==============================
        brains, log_5 = start_brains(
            "p5", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_5, "step 3 live")
        clonepart = welcome_participant(log_5)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs,
              "Ik woon hier vlakbij de zandverstuiving en drink "
              "graag thee.")
        deadline = time.time() + 20
        while time.time() < deadline and len(visit_ids(log_5)) < 1:
            time.sleep(0.2)
        code = stop_brains(brains)
        obs.close()
        age_experiences(1)
        brains, log_5b, ok = droom_run("p5b")
        logtext = read_file(log_5b)
        report("(5a) the droom's consolidation gives the day "
               "its line in the second volume and distils the "
               "self fact and the preference",
               ok and "the life I am living gained its entry"
               in logtext
               and "(kind fact, self 1, 1 source(s), certainty "
                   "inferred)" in logtext
               and "(kind preference, self 1, 1 source(s), "
                   "certainty inferred)" in logtext,
               f"ok={ok}")
        code = stop_brains(brains)
        brains, log_5c = start_brains(
            "p5c", brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_5c, "step 3 live")
        clonepart = welcome_participant(log_5c)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(rijk["humantoken"], clonepart, obs,
              "Hoe was je nacht, Karel?")
        prompt = read_file(dump)
        report("(5b) the self stands in the captured prompt: "
               "the identity fact under 'About myself:', the "
               "preference under 'Things I like:', and the "
               "living volume's newest line, the two lives "
               "kept apart",
               live
               and "About myself:" in prompt
               and "Karel woont in het dorp aan de rivier"
               in prompt
               and "Things I like:" in prompt
               and "Ik drink graag thee in de ochtend" in prompt
               and "The life I am living:" in prompt
               and "zandverstuiving" in prompt,
               f"selffact={'Karel woont' in prompt} "
               f"pref={'thee in de ochtend' in prompt} "
               f"narrative={'zandverstuiving' in prompt}")
        code = stop_brains(brains)
        obs.close()
        report("(6b) the inherited fields are still empty in "
               "the second database too - consolidation, the "
               "circle and the self never wrote them",
               inherited_rows() == 0,
               f"inherited={inherited_rows()}")
        report("phase 5: brains exits clean on sigterm", code == 0,
               f"exit={code}")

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

    failed = [name for name, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} checks passed")
    if failed:
        print("FAILED:", *failed, sep="\n  ")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
