#!/usr/bin/env python3
"""Brains v2 layer-5 integration tests: goals and the review step.

Runs the full real stack of the step-3 suite (real Yvonta
API on real MariaDB, real Axon, real Brains) with the mock
Cortex extended for layer 5: two reflections come back as
wishes (material holding "wensboom", or "henk" together
with "langskomt", ends in a "Proposal: Goal: ..." line),
and the review call (system names itself the "review
step") is answered by the mock's mechanical reviewer -
see review_answer() in mockcortex.py. Every chat call
carries Ollama's 11 + 7 = 18 token counts, so review
metering is countable exactly.

Checks (the layer's contract):
  (1) a returning wish becomes a goal with a why: after
      five idle thoughts the review promotes the wensboom
      wish; the goals row exists, its raw payload holds
      neither the goal text nor the wish text (ciphertext),
      the review's own material (captured from the mock's
      dump) renders the goal WITH its why, and after a
      restart the goal slot line stands in a later
      conversation's captured prompt;
  (2) the review re-scores by the design's formula
      (priority = importance x urgency x opportunity):
      the wensboom goal is created at 70 x 0.6 x 1.0 =
      42.0, an importance verdict of 90 moves it to 54.0,
      and a goal about Henk is created at 70 x 0.6 x 0.4 =
      16.8 while Henk is absent and re-scored to 42.0 by
      a review that runs while Henk is present;
  (3) three blocked reviews on one goal produce exactly
      one frustration (experience + the frustration
      appraisal line), and a fourth blocked review starts
      a new episode without a second frustration;
  (4) a visitor directly ordering a goal in conversation
      creates NO goal - the conversation-end review runs
      and the goals table stays empty;
  (5) goals and their statuses survive a restart: an
      active goal reloads as active with its slot, a done
      goal reloads as done (not deleted, no slot);
  (6) review work is metered once per review call (stage
      llm, requestid prefix thk, 18 units), and with all
      think budgets at 0 there is no review, no wish and
      no goal at all;
  (7) the review's insight verdict stores an insight
      experience and fires the joy + interest appraisal
      (delight and curiosity raise lines).

    python3 tests/test_brains_goals.py [brains-binary] [axon-binary]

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

API_PORT = 18323
AXON_PORT = 18324
MOCK_PORT = 18325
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


def wait_log(logpath, needle, timeout=30):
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


def wait_count(fn, want, timeout=30):
    deadline = time.time() + timeout
    value = fn()
    while time.time() < deadline:
        if value == want:
            return value
        time.sleep(0.5)
        value = fn()
    return value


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


def api_sql(statement):
    return mariadb(statement, user="yvontaapi",
                   password="apitest-pass-0123456789", host="127.0.0.1",
                   db="yvontaapi")


def scalar(text):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[0].strip() if lines else ""


def main():
    tmp = tempfile.mkdtemp(prefix="brainsgoals-")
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
        # The droom window must never be "now" in these
        # phases: inside it, idle thinking draws on the
        # nightly pool instead of the hourly one (and the
        # nightly cap here is 0). The default window is
        # 03:00 - a suite that happens to run then would
        # see no idle thoughts at all - so every phase
        # parks the window three hours in the future.
        later = datetime.now() + timedelta(hours=3)
        droom_off = f"thinkdroomstart={later.hour * 60 + later.minute}"
        llmconf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                   "llmmodel=gemma2:2b",
                   "persona=Je bent Kloon Karel, een vriendelijke kloon."]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
                + memconf + llmconf + extra

        def goal_rows():
            return int(scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{cid}.goals")) or 0)

        def kind_rows(kind):
            return int(scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{cid}.experiences "
                f"WHERE kind = '{kind}'")) or 0)

        def thought_rows():
            return int(scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{cid}.experiences "
                f"WHERE origin = 'thought'")) or 0)

        def thk_reports(base=0):
            rows = api_sql(
                f"SELECT units FROM usagereports WHERE cloneid = {cid} "
                f"AND stage = 'llm' AND requestid LIKE 'thk-%' "
                f"AND id > {base}")
            return sorted(int(x) for x in rows.split())

        def report_baseline():
            return int(scalar(api_sql(
                "SELECT COALESCE(MAX(id), 0) FROM usagereports")) or 0)

        def visit(token, clonepart, tracker, text):
            """One short visit: join (the tracker stands by
            for the walk), one turn, leave."""
            human = join_human(AXON_URL, rijk["apikey"], token)
            human.move_to(-5.0, 4.0, tracker=tracker)
            chats = converse(human, clonepart, text)
            human.close()
            return chats

        # ============ phase A: a wish becomes a goal (1, 2, 6)
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        thk_base = report_baseline()
        thinkconf_a = ["thinktickseconds=1", "thinkidleseconds=2",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=0",
                       "consolidationbudgetpernight=0", droom_off]
        brains, log_a = start_brains("a", brains_conf(rijk, thinkconf_a))
        live = wait_log(log_a, "step 3 live")
        clonepart = welcome_participant(log_a)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        report("(setup) phase A: brains live", live and clonepart is not None)

        # five short visits = five lived experiences; only
        # idle thinking runs here (per-conversation cap 0),
        # so the fifth idle thought triggers the review
        for text in ["De wensboom in de tuin staat prachtig te bloeien.",
                     "De windmolen aan de rivier draait weer.",
                     "Het schilderij aan de muur is eindelijk af.",
                     "De trein naar Utrecht vertrekt vanaf spoor vijf.",
                     "Mijn fiets heeft een lekke band sinds gisteren."]:
            visit(rijk["humantoken"], clonepart, obs, text)
        wish = wait_log(log_a, "thought stored (wish, trigger idle",
                        timeout=40)
        reviewed = wait_log(
            log_a, "review complete (5 thought(s) read, 1 directive(s) "
                   "applied, 1 goal(s) re-scored, 18 llm units)",
            timeout=40)
        logtext = read_file(log_a)
        report("(1a) a returning wish becomes a goal through the "
               "review: the creation line names the source thought, "
               "importance 70, horizon soon, priority 42.0 "
               "(70 x 0.6 x 1.0)",
               wish and reviewed
               and "created from thought" in logtext
               and "importance 70, horizon soon, priority 42.0" in logtext
               and goal_rows() == 1,
               f"wish={wish} reviewed={reviewed} goals={goal_rows()}")
        rawpayloads = mariadb(f"SELECT payload FROM clone{cid}.goals",
                              raw=True)
        report("(1b) the goal is stored encrypted: the raw payload "
               "holds neither the goal text nor the wish text",
               b"wensboom" not in rawpayloads
               and b"verzorg" not in rawpayloads
               and len(rawpayloads) > 100,
               f"payloadbytes={len(rawpayloads)}")
        reports = wait_count(lambda: len(thk_reports(thk_base)), 6,
                             timeout=25)
        report("(6a) the phase's think work is metered once per "
               "call: five reflections and one review, 18 units "
               "each, stage llm via the thk prefix",
               reports == 6 and thk_reports(thk_base) == [18] * 6,
               f"reports={thk_reports(thk_base)}")
        code = stop_brains(brains)
        report("phase A: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase A2: restart - the goal slot (1, 5)
        thinkconf_zero = ["thinktickseconds=1", "thinkidleseconds=2",
                          "thinkbudgetperhour=0",
                          "thinkmaxperconversation=0",
                          "consolidationbudgetpernight=0", droom_off]
        thk_base = report_baseline()
        brains, log_a2 = start_brains("a2",
                                      brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_a2, "step 3 live")
        clonepart = welcome_participant(log_a2)
        loaded = wait_log(log_a2, "goals: 1 goal(s) loaded, 1 active",
                          timeout=20)
        chats = visit(rijk["humantoken"], clonepart, obs,
                      "Vertel nog eens over de wensboom.")
        prompt = read_file(dump)
        report("(1d)+(5a) after a restart the goal survives active "
               "and its slot line stands in the conversation's "
               "prompt, quietly steering it",
               live and loaded and chats == SENTENCES
               and "What I want most right now: Blijf de wensboom "
                   "goed verzorgen." in prompt,
               f"loaded={loaded} "
               f"slot={'What I want most right now' in prompt}")
        report("(6b) with zero think budgets the restart produced "
               "no think metering at all",
               thk_reports(thk_base) == [],
               f"reports={thk_reports(thk_base)}")
        code = stop_brains(brains)
        report("phase A2: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase A2b: the why, in a later review (1)
        # One visit with the conversation pool on and the
        # idle interval long: the conversation-end review
        # is the phase's last chat call (nothing follows
        # it), so the mock's dump holds it - and its
        # material renders the active goal WITH its why.
        thinkconf_a2b = ["thinktickseconds=1", "thinkidleseconds=600",
                         "thinkbudgetperhour=100000",
                         "thinkmaxperconversation=100000",
                         "consolidationbudgetpernight=0", droom_off]
        brains, log_a2b = start_brains("a2b",
                                       brains_conf(rijk, thinkconf_a2b))
        live = wait_log(log_a2b, "step 3 live")
        clonepart = welcome_participant(log_a2b)
        visit(rijk["humantoken"], clonepart, obs,
              "De windmolen aan de rivier draait weer.")
        reviewed = wait_log(log_a2b, "0 directive(s) applied",
                            timeout=40)
        prompt = read_file(dump)
        report("(1c) the goal carries its why: a later review's "
               "material renders the goal text with the source "
               "wish as its reason",
               live and reviewed
               and "Blijf de wensboom goed verzorgen. (why: Ik wil de "
                   "wensboom in de tuin goed blijven verzorgen.)"
                   in prompt,
               f"reviewed={reviewed}")
        code = stop_brains(brains)
        report("phase A2b: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase A3: the importance verdict (2)
        # (The done verdict is proven in phase B instead:
        # an idle reflection's material is the whole visit
        # text, the clone's own replies included, and their
        # longest word would drown the short "gelukt" cue -
        # a turn reflection's material is the turn alone.)
        brains, log_a3 = start_brains("a3", brains_conf(rijk, thinkconf_a))
        live = wait_log(log_a3, "step 3 live")
        clonepart = welcome_participant(log_a3)
        for text in ["Dit wordt steeds belangrijker voor mij, Karel.",
                     "De bakker op de hoek verkoopt lekkere broodjes.",
                     "Morgen ga ik een nieuwe jas kopen in de stad.",
                     "Het regent al de hele ochtend heel hard.",
                     "De trein naar Utrecht vertrekt vanaf spoor vijf."]:
            visit(rijk["humantoken"], clonepart, obs, text)
        reviewed = wait_log(
            log_a3, "priority 42.0 -> 54.0 (importance 90, urgency 0.6, "
                    "opportunity 1.0)", timeout=90)
        logtext = read_file(log_a3)
        report("(2a) the review re-scores by the formula: the "
               "importance verdict (90) moves the priority "
               "42.0 -> 54.0 (90 x 0.6 x 1.0)",
               reviewed
               and "goal 1 importance 70 -> 90 (the review's "
                   "adjustment)" in logtext
               and goal_rows() == 1,
               f"reviewed={reviewed} goals={goal_rows()}")
        code = stop_brains(brains)
        report("phase A3: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        obs.close()
        time.sleep(0.5)

        # ============ phase B: opportunity, blocks, insight
        # (2, 3, 7). No permanent observer here: presence at
        # review time must be exact, so the tracker joins
        # only for a visitor's walk and leaves before the
        # conversation does.
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        thinkconf_b = ["thinktickseconds=1", "thinkidleseconds=600",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=100000",
                       "consolidationbudgetpernight=0", droom_off]
        brains, log_b = start_brains("b", brains_conf(rijk, thinkconf_b))
        live = wait_log(log_b, "step 3 live")
        clonepart = welcome_participant(log_b)
        report("(setup) phase B: brains live", live
               and clonepart is not None)

        def guided_visit(token, obstoken, text, stay=None):
            """A visit with a temporary tracker: the tracker
            joins, the visitor walks up, the tracker leaves,
            the visitor converses and leaves (or stays, when
            stay is given)."""
            tracker = join_human(AXON_URL, rijk["apikey"], obstoken)
            human = join_human(AXON_URL, rijk["apikey"], token)
            human.move_to(-5.0, 4.0, tracker=tracker)
            tracker.close()
            chats = converse(human, clonepart, text)
            if stay is None:
                human.close()
                return chats
            return human

        # B1: Bep wishes for Henk's return; the review at
        # her conversation's end creates the goal while
        # Henk is nowhere present: 70 x 0.6 x 0.4 = 16.8
        guided_visit(rijk["beptoken"], rijk["humantoken"],
                     "Ik hoop dat Henk snel weer langskomt bij de "
                     "perenboom.")
        created = wait_log(log_b, "created from thought", timeout=40)
        logtext = read_file(log_b)
        report("(2c) a goal about an absent person is created at "
               "the absent opportunity: importance 70, horizon "
               "soon, priority 16.8 (70 x 0.6 x 0.4)",
               created and "importance 70, horizon soon, priority 16.8"
               in logtext and goal_rows() == 1,
               f"created={created} goals={goal_rows()}")

        # B2: Henk comes and stays; Bep's next conversation
        # ends in a review that runs while Henk is present:
        # the same goal re-scores to 70 x 0.6 x 1.0 = 42.0
        tracker = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        henk.move_to(-5.0, 4.0, tracker=tracker)
        tracker.close()
        converse(henk, clonepart,
                 "De windmolen aan de rivier draait weer.")
        converse(henk, clonepart,
                 "Het schilderij aan de muur is eindelijk af.")
        guided_visit(rijk["beptoken"], rijk["humantoken"],
                     "De trein naar Utrecht vertrekt vanaf spoor vijf.")
        rescored = wait_log(log_b, "priority 16.8 -> 42.0", timeout=40)
        logtext = read_file(log_b)
        report("(2d) a review that runs while the goal's person "
               "is present re-scores it to 42.0 (opportunity "
               "0.4 -> 1.0), the formula's other input moving "
               "exactly as prescribed",
               rescored and "priority 16.8 -> 42.0 (importance 70, "
               "urgency 0.6, opportunity 1.0)" in logtext)
        henk.close()

        # B3: three blocked reviews = one frustration; the
        # fourth block opens a new episode, no second one
        for roundno, needle, want in [
                (1, "blocked (count 1 of 3", 1),
                (2, "blocked (count 2 of 3", 1),
                (3, "blocked for the third time", 1),
                (4, "blocked (count 1 of 3", 2)]:
            guided_visit(rijk["humantoken"], rijk["beptoken"],
                         "De blokkade blijft.")
            ok = wait_log_count(log_b, needle, want, timeout=40)
            if not ok:
                break
        time.sleep(2)
        logtext = read_file(log_b)
        report("(3) three blocked reviews produce exactly one "
               "frustration - the experience and the frustration "
               "appraisal with the review's reason - and the "
               "fourth block starts a new episode without a "
               "second frustration",
               kind_rows("frustration") == 1
               and logtext.count("appraised frustration +14") == 1
               and "(the review found a goal blocked for the "
                   "third time)" in logtext
               and logtext.count("blocked (count 1 of 3") == 2,
               f"frustrations={kind_rows('frustration')} "
               f"appraisals={logtext.count('appraised frustration +14')}")

        # B4: a thought about a connection becomes an
        # insight at the review, with its appraisal pair
        guided_visit(rijk["beptoken"], rijk["humantoken"],
                     "Ik zie een verband tussen de tuin en het weer.")
        insight = wait_log(log_b, "review stored an insight",
                           timeout=40)
        praised = wait_log(log_b, "appraised delight +10", timeout=20)
        # curiosity is raised by the same event but its
        # printed delta saturates against the day's earlier
        # arrivals (section 3.4), so the check counts the
        # reason: it must stand on exactly two raise lines,
        # delight's and curiosity's
        curious = wait_log_count(
            log_b, "(the review step found a new connection in "
                   "his thoughts)", 2, timeout=20)
        report("(7) the review's insight verdict stores an "
               "insight experience and fires the insight "
               "appraisal: delight and curiosity raised with "
               "the review's reason",
               insight and praised and curious
               and kind_rows("insight") == 1,
               f"insights={kind_rows('insight')} curious={curious}")

        # B5: the done verdict - a turn reflection's
        # material is the turn alone, so the short success
        # cue survives as its salient word (see phase A3's
        # note); the review at the conversation's end
        # completes the goal, with its appraisal
        guided_visit(rijk["humantoken"], rijk["beptoken"],
                     "Het is gelukt.")
        done = wait_log(log_b, "goal 1 is now done", timeout=40)
        satisfied = wait_log(log_b, "appraised satisfaction +14",
                             timeout=20)
        logtext = read_file(log_b)
        report("(2b)+(5b) the review completes the goal: the "
               "done line and the satisfaction appraisal with "
               "the review's reason fire, and the goal row is "
               "still there (done is a state, not a deletion)",
               done and satisfied
               and "(a goal of his was achieved)" in logtext
               and goal_rows() == 1,
               f"done={done} goals={goal_rows()}")
        code = stop_brains(brains)
        report("phase B: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # B6: the done status survives a restart - still
        # stored, no longer active, no slot in the prompt
        brains, log_b6 = start_brains("b6",
                                      brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_b6, "step 3 live")
        clonepart = welcome_participant(log_b6)
        loaded = wait_log(log_b6, "goals: 1 goal(s) loaded, 0 active",
                          timeout=20)
        guided_visit(rijk["humantoken"], rijk["beptoken"],
                     "Vertel nog eens over de wensboom.")
        prompt = read_file(dump)
        report("(5c) after a restart the done goal reloads as "
               "done: still stored, no longer active, no slot "
               "in the prompt",
               live and loaded
               and "What I want most right now" not in prompt
               and goal_rows() == 1,
               f"loaded={loaded} goals={goal_rows()}")
        code = stop_brains(brains)
        report("phase B6: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase C: no goal by order; zero budgets
        # (4, 6)
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        brains, log_c = start_brains("c", brains_conf(rijk, thinkconf_b))
        live = wait_log(log_c, "step 3 live")
        clonepart = welcome_participant(log_c)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        chats = visit(rijk["humantoken"], clonepart, obs,
                      "Jouw doel is om elke dag te zingen, Karel.")
        reviewed = wait_log(log_c, "review complete", timeout=40)
        time.sleep(3)
        logtext = read_file(log_c)
        report("(4) a visitor directly ordering a goal creates "
               "NO goal: the conversation-end review ran, the "
               "clone's own wish/review path never fired, and "
               "the goals table is empty",
               live and chats == SENTENCES and reviewed
               and goal_rows() == 0
               and "created from thought" not in logtext,
               f"goals={goal_rows()} reviewed={reviewed}")
        code = stop_brains(brains)
        report("phase C1: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        thk_base = report_baseline()
        thoughts_before = thought_rows()
        brains, log_c2 = start_brains("c2",
                                      brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_c2, "step 3 live")
        clonepart = welcome_participant(log_c2)
        for text in ["De wensboom in de tuin staat prachtig te bloeien.",
                     "De windmolen aan de rivier draait weer.",
                     "Het schilderij aan de muur is eindelijk af."]:
            visit(rijk["humantoken"], clonepart, obs, text)
        time.sleep(8)
        logtext = read_file(log_c2)
        report("(6c) with all think budgets at 0 there is no "
               "thinking at all: no new thoughts (the count is "
               "phase C1's, unchanged), no review, no goals, "
               "no think metering - the wish text was spoken "
               "and nothing came of it",
               live and thought_rows() == thoughts_before
               and goal_rows() == 0
               and "thought stored" not in logtext
               and "review complete" not in logtext
               and thk_reports(thk_base) == [],
               f"thoughts={thought_rows()} (before={thoughts_before}) "
               f"goals={goal_rows()} reports={thk_reports(thk_base)}")
        code = stop_brains(brains)
        report("phase C2: brains exits clean on sigterm", code == 0,
               f"exit={code}")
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

    failed = [name for name, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} checks passed")
    if failed:
        print("FAILED:", *failed, sep="\n  ")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
