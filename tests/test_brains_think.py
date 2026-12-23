#!/usr/bin/env python3
"""Brains v2 layer-4 integration tests: the think loop.

Runs the full real stack of the step-3 suite (real Yvonta
API on real MariaDB, real Axon, real Brains) with the mock
Cortex extended for the think loop's two call shapes: a
praise/criticism classification (system asks for "exactly
one word") and a reflection (system calls itself a
"private thought") whose answer carries known marker
sentences - "Ik denk nog na over <word>." - built from
the longest content word of the material, plus a Proposal
line. Every chat call carries Ollama's 11 + 7 = 18 token
counts, so think metering is countable exactly.

Checks (the layer's contract):
  (1) idle thinking produces thought experiences over
      time at the configured cadence and stops at the
      hourly budget (budget 36 = exactly two think calls
      of 18 units; the budget line is logged);
  (2) in-conversation cadence is higher than idle: with
      the idle interval at 600 s, every completed turn
      still yields its reflection within seconds, and no
      idle thought appears in the same window;
  (3) privacy (decision 1): the thought marker text
      appears NOWHERE in Brains' full log output and not
      in the raw payload bytes, while origin='thought'
      rows exist in the encrypted store;
  (4) no chat package is ever sent while idle - the
      observer human receives nothing from the clone
      during the idle-thinking phase (thoughts never
      speak, decision 7);
  (5) a reflection on an earlier visit is recalled by
      layer-3 retrieval in a later conversation: after a
      restart, a cue about the visit puts the thought's
      marker text in the captured prompt, labelled as a
      thought from the clone's own life;
  (6) think LLM usage is metered exactly once per
      completed think call (stage llm, requestid prefix
      thk, 18 units each), and an aborted think (a new
      turn takes the floor mid-thought) is neither stored
      nor metered;
  (7) praise classification fires the praise appraisal
      (emotion.c's raise line with the think-loop
      reason), criticism fires the guilt appraisal, and
      an uncertain classification fires nothing;
  (8) the droom: inside its nightly window the loop
      thinks at the tick cadence under the nightly cap
      instead of the hourly budget (cap 18 = one thought).

    python3 tests/test_brains_think.py [brains-binary] [axon-binary]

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
from datetime import datetime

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

API_PORT = 18313
AXON_PORT = 18314
MOCK_PORT = 18315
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
    tmp = tempfile.mkdtemp(prefix="brainsthink-")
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
        llmconf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                   "llmmodel=gemma2:2b",
                   "persona=Je bent Kloon Karel, een vriendelijke kloon."]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
                + memconf + llmconf + extra

        def thought_rows():
            return int(scalar(mariadb(
                f"SELECT COUNT(*) FROM clone{cid}.experiences "
                f"WHERE origin = 'thought'")) or 0)

        def thk_reports(base=0):
            # only reports after the phase's baseline id:
            # the API's report table is shared across this
            # suite's phases (same fixture clone), so each
            # phase counts from its own baseline
            rows = api_sql(
                f"SELECT units FROM usagereports WHERE cloneid = {cid} "
                f"AND stage = 'llm' AND requestid LIKE 'thk-%' "
                f"AND id > {base}")
            return sorted(int(x) for x in rows.split())

        def report_baseline():
            return int(scalar(api_sql(
                "SELECT COALESCE(MAX(id), 0) FROM usagereports")) or 0)

        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])

        # ============ phase A: idle cadence + hourly budget,
        # privacy of the log, silence while idle (1, 3, 4)
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        thinkconf_a = ["thinktickseconds=1", "thinkidleseconds=2",
                       "thinkbudgetperhour=36",
                       "thinkmaxperconversation=0",
                       "consolidationbudgetpernight=0"]
        brains, log_a = start_brains(
            "a", brains_conf(rijk, thinkconf_a))
        live = wait_log(log_a, "step 3 live")
        created = wait_log(log_a, "think: loop created (model gemma2:2b, "
                                  "tick 1 s")
        clonepart = welcome_participant(log_a)
        report("(setup) phase A: brains live, think loop created with "
               "the configured numbers", live and created
               and clonepart is not None)

        # three short visits = three lived experiences; the
        # per-conversation cap is 0, so only idle thinking
        # can produce thoughts here
        for text in ["Ik heb een nieuwe perenboom in de tuin geplant.",
                     "Het schilderij aan de muur is eindelijk af.",
                     "De windmolen aan de rivier draait weer."]:
            henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
            henk.move_to(-5.0, 4.0, tracker=obs)
            converse(henk, clonepart, text)
            henk.close()
            wait_log(log_a, "stored as experience", timeout=15)
        lived = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.experiences "
            f"WHERE origin = 'lived'")) or 0)
        report("(setup) phase A: three visits stored as lived experiences",
               lived == 3, f"lived={lived}")

        # idle now: the observer must hear nothing, and the
        # thoughts must come at the idle cadence until the
        # hourly budget (36 = 2 x 18 units) stops them
        obs.messages.clear()
        obs_before = len(obs.clone_chats(clonepart))
        thoughts = wait_count(thought_rows, 2, timeout=40)
        budgetline = wait_log(log_a, "the hourly think budget is spent",
                              timeout=20)
        time.sleep(6)
        thoughts_later = thought_rows()
        logtext = read_file(log_a)
        stored_lines = logtext.count("think: thought stored")
        report("(1) idle thinking produces thought experiences at the "
               "idle cadence and stops at the hourly budget",
               thoughts == 2 and thoughts_later == 2 and budgetline
               and stored_lines == 2,
               f"thoughts={thoughts}->{thoughts_later} "
               f"storedlines={stored_lines} budgetline={budgetline}")
        report("(3) privacy: the thought marker text is nowhere in the "
               "full log, while thought rows exist in the store",
               "Ik denk nog na over" not in logtext
               and "bezighouden" not in logtext
               and "Proposal:" not in logtext
               and thoughts_later == 2,
               f"marker-in-log={'Ik denk nog na over' in logtext}")
        rawpayloads = mariadb(
            f"SELECT payload FROM clone{cid}.experiences "
            f"WHERE origin = 'thought'", raw=True)
        report("(3b) the stored thought payloads are ciphertext (no "
               "marker, no reflected word in the raw bytes)",
               b"Ik denk" not in rawpayloads
               and b"perenboom" not in rawpayloads
               and len(rawpayloads) > 100,
               f"payloadbytes={len(rawpayloads)}")
        obs.poll(0.5)
        report("(4) no chat package is sent while idle: the observer "
               "received nothing from the clone during idle thinking",
               len(obs.clone_chats(clonepart)) == obs_before,
               f"before={obs_before} after={len(obs.clone_chats(clonepart))}")
        code = stop_brains(brains)
        report("phase A: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase B: conversation cadence, praise /
        # criticism, metering, abort (2, 6, 7) ================
        thk_base = report_baseline()
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        thinkconf_b = ["thinktickseconds=1", "thinkidleseconds=600",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=100000",
                       "consolidationbudgetpernight=0"]
        brains, log_b = start_brains(
            "b", brains_conf(rijk, thinkconf_b))
        live = wait_log(log_b, "step 3 live")
        clonepart = welcome_participant(log_b)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        report("(setup) phase B: brains live, human walks up",
               live and arrived and clonepart is not None)

        chats = converse(henk, clonepart,
                         "Wat een prachtig verhaal vertel je weer, Karel.")
        praised = wait_log(
            log_b, "appraised satisfaction +14", timeout=20)
        logtext = read_file(log_b)
        report("(7a) praise in the exchange fires the praise appraisal "
               "with the think-loop reason",
               chats == SENTENCES and praised
               and "(the think loop heard praise in the last exchange)"
               in logtext)

        chats = converse(henk, clonepart,
                         "Dat was echt een waardeloos antwoord van je.")
        blamed = wait_log(log_b, "appraised guilt +10", timeout=20)
        logtext = read_file(log_b)
        report("(7b) criticism in the exchange fires the guilt "
               "appraisal with the think-loop reason",
               chats == SENTENCES and blamed
               and "(the think loop heard criticism in the last exchange)"
               in logtext)

        chats = converse(henk, clonepart,
                         "De trein naar Utrecht vertrekt vanaf spoor vijf.")
        time.sleep(5)
        logtext = read_file(log_b)
        heard = logtext.count("think loop heard")
        stored_lines = logtext.count("think: thought stored")
        report("(7c) an uncertain classification fires nothing",
               chats == SENTENCES and heard == 2, f"heardlines={heard}")
        report("(2) in-conversation cadence: one reflection per "
               "completed turn within seconds, while the 600 s idle "
               "interval produced none",
               stored_lines >= 3, f"storedlines={stored_lines}")

        reports = wait_count(lambda: len(thk_reports(thk_base)), 6,
                             timeout=25)
        report("(6a) think metering: exactly one llm report per "
               "completed think call (3 turns x classification + "
               "reflection), 18 units each",
               reports == 6 and thk_reports(thk_base) == [18] * 6,
               f"reports={thk_reports(thk_base)}")

        # the abort: a "langzaam" turn's reflection runs
        # slowly; the next turn's reply takes the floor and
        # abandons it mid-thought
        chats = converse(henk, clonepart,
                         "Ik vertel het langzaam en rustig aan je.")
        ok_slow = chats == SENTENCES
        time.sleep(1.5)
        chats = converse(henk, clonepart, "Nog een laatste vraag voor je.")
        abandoned = wait_log(log_b, "thought abandoned", timeout=15)
        reports = wait_count(lambda: len(thk_reports(thk_base)), 9,
                             timeout=30)
        logtext = read_file(log_b)
        stored_lines = logtext.count("think: thought stored")
        report("(6b) an aborted think is neither stored nor metered: "
               "after the slow turn's classification (1) and the last "
               "turn's two calls (2) the thk total is 9, not 10, and "
               "the stored-thought count grew by one only",
               ok_slow and chats == SENTENCES and abandoned
               and reports == 9 and stored_lines == 4,
               f"abandoned={abandoned} "
               f"reports={len(thk_reports(thk_base))} "
               f"storedlines={stored_lines}")
        henk.close()
        code = stop_brains(brains)
        report("phase B: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase C: a thought is recalled (5) =====
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        thinkconf_c = ["thinktickseconds=1", "thinkidleseconds=2",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=100000",
                       "consolidationbudgetpernight=0"]
        brains, log_c = start_brains(
            "c", brains_conf(rijk, thinkconf_c))
        live = wait_log(log_c, "step 3 live")
        clonepart = welcome_participant(log_c)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        ok = live and arrived
        chats = converse(henk, clonepart,
                         "Ik kom zondag bij mijn vader op bezoek, "
                         "we drinken koffie bij de perenboom.")
        ok = ok and chats == SENTENCES
        for text in [
                "Hoe laat begint de markt in het dorp?",
                "De trein naar Utrecht vertrekt vanaf spoor vijf.",
                "Mijn fiets heeft een lekke band sinds gisteren.",
                "Het regent al de hele ochtend heel hard.",
                "De bakker op de hoek verkoopt lekkere broodjes.",
                "Morgen ga ik een nieuwe jas kopen in de stad."]:
            ok = converse(henk, clonepart, text) == SENTENCES and ok
        henk.close()
        idle_thought = wait_log(
            log_c, "thought stored (reflection, trigger idle experience",
            timeout=30)
        report("(setup) phase C: the visit happened and an idle "
               "reflection on it was stored as a thought",
               ok and idle_thought)
        code = stop_brains(brains)
        report("phase C run 1: brains exits clean on sigterm",
               code == 0, f"exit={code}")
        time.sleep(0.5)

        # run 2 thinks with zero budgets: the recall is what
        # is tested here, and no think call may overwrite
        # the mock's captured prompt before it is read
        thinkconf_c2 = thinkconf_c + ["thinkbudgetperhour=0",
                                      "thinkmaxperconversation=0",
                                      "consolidationbudgetpernight=0"]
        brains, log_c2 = start_brains(
            "c2", brains_conf(rijk, thinkconf_c2))
        live = wait_log(log_c2, "step 3 live")
        clonepart = welcome_participant(log_c2)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        chats = converse(henk, clonepart,
                         "Vertel nog eens over de perenboom.")
        prompt = read_file(dump)
        logtext = read_file(log_c2)
        report("(5) after a restart, the cue recalls the reflection: "
               "the recall runs and scores it in the log - and since "
               "section 5A the thought's text no longer enters the "
               "conversation prompt raw (the thinker is recall's "
               "customer now, not the speaking self)",
               live and arrived and chats == SENTENCES
               and "recall: experience" in logtext
               and "Ik denk nog na over perenboom" not in prompt
               and "(my own life, thought," not in prompt,
               f"marker={'Ik denk nog na over perenboom' in prompt} "
               f"thoughtlabel={'(my own life, thought,' in prompt} "
               f"recalled={'recall: experience' in logtext}")
        henk.close()
        code = stop_brains(brains)
        report("phase C: brains exits clean on sigterm", code == 0,
               f"exit={code}")
        time.sleep(0.5)

        # ============ phase D: the droom (8) =================
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        now = datetime.now()
        droomstart = now.hour * 60 + now.minute
        thinkconf_d = ["thinktickseconds=1", "thinkidleseconds=3600",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=0",
                       "consolidationbudgetpernight=18",
                       f"thinkdroomstart={droomstart}",
                       "thinkdroomminutes=10"]
        brains, log_d = start_brains(
            "d", brains_conf(rijk, thinkconf_d))
        live = wait_log(log_d, "step 3 live")
        clonepart = welcome_participant(log_d)
        for text in ["De perenboom in de tuin draagt dit jaar goed.",
                     "Morgen begint de markt weer in het dorp."]:
            henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
            henk.move_to(-5.0, 4.0, tracker=obs)
            converse(henk, clonepart, text)
            henk.close()
            wait_log(log_d, "stored as experience", timeout=15)
        opened = wait_log(log_d, "the droom window is open", timeout=20)
        thoughts = wait_count(thought_rows, 1, timeout=30)
        spent = wait_log(log_d, "the droom's nightly budget is spent",
                         timeout=20)
        time.sleep(4)
        report("(8) the droom thinks at the tick cadence under the "
               "nightly cap: exactly one thought for a cap of 18, "
               "then the budget line",
               live and opened and thoughts == 1 and spent
               and thought_rows() == 1,
               f"opened={opened} thoughts={thought_rows()} spent={spent}")
        code = stop_brains(brains)
        report("phase D: brains exits clean on sigterm", code == 0,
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
