#!/usr/bin/env python3
"""Brains v1 step-5 integration tests: resident life.

The full real stack (real Yvonta API on real MariaDB, real
Axon, real Brains, the mock Cortex) with a RESIDENT clone
(step5fixtures: clonecreate resident=1) in a world whose
clone spawn stands in the kitchen - his rest place - with
the living room through an open door to the west.

One compressed day, timed by the config knobs alone (the
clock is never touched): the suite computes a sleep
window from the local time at start (the night opens 13
minutes in, the wind-down 2 minutes before it, the night
lasts 7 minutes, the droom opens a minute into the
night), a 45-second doze, and a drive wish level a lone
social drive can cross in minutes.

Phases and checks:
  (0) the schedule unit test (tests/test_schedule.c);
      the resident flag is recognised, the day plan is
      written at the connect, and the morning drift - a
      proposal the decide step allows at the social
      level - walks him from his kitchen rest place to
      the living room, where a joining human's own
      position tracking finds him;
  (1) the day: ordinary conversation in the living room
      (the captured prompt renders it), three visits
      become experiences, a wish from a turn reflection
      becomes a goal at the review, the day plan is
      recomposed naming the goal, the plan stands
      ENCRYPTED in the state store, and the next idle
      reflection follows the plan (its material is the
      wensboom visit, not the older zeilen one);
  (2) dozing: alone and quiet he dozes where he sits; a
      human joining wakes him; with the human silent in
      the kitchen he dozes again, lets an unaddressed
      text go, and wakes to his name spoken, answering
      it;
  (3) the night: the wind-down drops his autonomy and
      walks him home, the sleep tier falls with the
      body numbers logged; a fellow clone's arrival does
      not wake him and her text is not taken up (no
      reply, no LLM spend); the droom opens inside the
      sleep and the consolidation settles the day's
      (backdated) experiences there;
  (4) a restart inside the night resumes the sleep tier
      from the store and does NOT re-run the completed
      consolidation; a human visitor's arrival then
      wakes him and he answers her;
  (5) the morning: the window's end wakes him with
      energy restored and sleepneed fallen against the
      sleep-entry numbers, the mood reset riding the
      wake line, a fresh day plan, and the drift again.
      The whole day doubles as the soak: the usage
      reports and the clone's own tables stay bounded,
      and both processes exit clean on SIGTERM.

    python3 tests/test_brains_resident.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Prints one PASS/FAIL line per check; exit code 0 only if
all pass. Standard library only. Runtime is the length
of the compressed day: about twenty minutes.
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

API_PORT = 18113
AXON_PORT = 18114
MOCK_PORT = 18115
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


def wait_log_count(logpath, needle, want, timeout=60):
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


def api_sql(statement):
    return mariadb(statement, user="yvontaapi",
                   password="apitest-pass-0123456789", host="127.0.0.1",
                   db="yvontaapi")


def scalar(text):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[0].strip() if lines else ""


def main():
    tmp = tempfile.mkdtemp(prefix="brainsresident-")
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

    fixtures = None
    try:
        # ============ (0) the schedule unit test ============
        unitbin = os.path.join(tmp, "test_schedule")
        build = subprocess.run(
            ["cc", "-std=c11", "-Wall", "-Wextra",
             "-I", os.path.join(HERE, "..", "src"),
             os.path.join(HERE, "test_schedule.c"),
             os.path.join(HERE, "..", "src", "schedule.c"),
             os.path.join(HERE, "..", "src", "log.c"),
             os.path.join(HERE, "..", "src", "commons.c"),
             os.path.join(HERE, "..", "src", "linkedlist.c"),
             "-lcjson", "-lm", "-o", unitbin],
            capture_output=True, text=True)
        if build.returncode != 0:
            report("(0) schedule unit test compiles", False,
                   build.stderr[-600:])
            return 1
        unit = subprocess.run([unitbin], capture_output=True, text=True)
        tail = unit.stdout.strip().splitlines()[-1] \
            if unit.stdout.strip() else ""
        report("(0) schedule unit test: windows, drives, the walk, "
               "the roundtrip",
               unit.returncode == 0 and "0 failed" in tail, tail)

        # --- fixtures: real API on real MariaDB --------------
        prep = subprocess.run(
            [sys.executable, os.path.join(HERE, "step5fixtures.py"),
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
            [sys.executable, os.path.join(HERE, "step5fixtures.py"),
             "fixtures", tmp, str(API_PORT)], capture_output=True,
            text=True)
        if fx.returncode != 0:
            report("setup: fixtures built", False, fx.stdout + fx.stderr)
            return 1
        with open(os.path.join(tmp, "fixtures.json")) as f:
            fixtures = json.load(f)
        karel = fixtures["karel"]
        cid = karel["cloneid"]
        apikey = fixtures["apikey"]
        report("setup: real api + resident fixtures", True,
               f"clone={cid}")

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

        # --- the compressed day's knobs -----------------------
        # The night opens 13 minutes from now, the
        # wind-down 2 minutes before it, the night lasts
        # 7 minutes, the droom opens a minute into it.
        night = datetime.now() + timedelta(minutes=13)
        sleepstart = night.hour * 60 + night.minute
        droomstart = (sleepstart + 1) % 1440
        memconf = [f"apibaseurl=http://127.0.0.1:{API_PORT}",
                   "memoryhost=127.0.0.1", "memoryport=3306",
                   f"memoryuser={fixtures['memoryuser']}",
                   f"memorypassword={fixtures['memorypass']}",
                   f"memorykey={fixtures['memorykey']}"]
        llmconf = [f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                   "llmmodel=gemma2:2b",
                   "persona=Je bent Kloon Karel, een vriendelijke kloon."]
        residentconf = [
            "thinktickseconds=1", "thinkidleseconds=15",
            "thinkbudgetperhour=100000",
            "thinkmaxperconversation=4000",
            "consolidationbudgetpernight=100000",
            f"thinkdroomstart={droomstart}", "thinkdroomminutes=3",
            "cloneautonomy=social",
            f"sleepstart={sleepstart}", "sleepminutes=7",
            "winddownminutes=2", "dozeafterseconds=45",
            "drivewishlevel=40",
        ]
        conf = [f"axonurl={AXON_URL}", f"apikey={apikey}",
                f"userid={karel['clonetoken']}", f"replytext={CANNED}",
                f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
            + memconf + llmconf + residentconf

        def usage_reports():
            return int(scalar(api_sql(
                f"SELECT COUNT(*) FROM usagereports "
                f"WHERE cloneid = {cid}")) or 0)

        # ============ phase 0: connect, plan, drift ==========
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        brains, log_r1 = start_brains("r1", conf)
        live = wait_log(log_r1, "step 3 live", timeout=40)
        clonepart = welcome_participant(log_r1)
        resident = wait_log(log_r1, "this clone is resident", timeout=10)
        plan = wait_log(log_r1, "day plan written (the memory connect",
                        timeout=10)
        report("(0a) a resident clone's day rhythm runs: the flag is "
               "read from his record and the day plan is written at "
               "the connect",
               live and resident and plan and clonepart is not None,
               f"live={live} resident={resident} plan={plan}")
        drift = wait_log(log_r1,
                         "the morning drift takes him to Living room",
                         timeout=20)
        arrived = wait_log(log_r1, "arrived (walk drift)", timeout=30)
        report("(0b) the morning drift: a proposal the decide step "
               "allowed at the social level walks him from his "
               "kitchen rest place to the living room",
               drift and arrived, f"drift={drift} arrived={arrived}")

        # ============ phase 1: the day ========================
        # Bep's thee visit is stored FIRST: tonight's
        # consolidation settles the ended day oldest-first,
        # and this visit is the one whose text teaches the
        # mock consolidator a preference (see phase 3).
        bep = join_human(apikey, fixtures["bep"]["humantoken"])
        chats = converse(bep, clonepart,
                         "Ik drink graag thee in de ochtend aan het "
                         "strand.")
        bep.close()
        report("(1a) the first visit (thee) answers and is lived",
               chats == SENTENCES, f"chats={len(chats)}")
        time.sleep(1)

        obs = join_human(apikey, fixtures["bep"]["humantoken"])
        henk = join_human(apikey, fixtures["henk"]["humantoken"])
        seen = None
        deadline = time.time() + 15
        while time.time() < deadline:
            obs.poll(0.2)
            pos = obs.positions.get(clonepart)
            if pos and abs(pos[0] - -5.0) < 1.5 and abs(pos[2]) < 1.5:
                seen = pos
                break
        report("(1b) a joining human's own tracking finds the clone "
               "standing in the living room - the walk was real on "
               "the wire, not only in his estimate",
               seen is not None, f"seen={seen}")
        # Karel by name: the observer Bep is still his
        # conversation partner from her visit (the floor
        # tracks partners by person), so an unaddressed
        # text from Henk would be listened to, not
        # answered - step 4's addressing, working as
        # designed in a group. The prompt is sampled
        # DURING the converse: the mock's dump holds only
        # the last chat call, and the think loop's own
        # calls overwrite it the moment the reply lands -
        # a single read afterwards races them (the ASan
        # build lost that race once; the render itself is
        # not in doubt, phases (0b)/(1b) stand on it).
        henk.messages.clear()
        henk.send(CHAT, "Karel, hoe gaat het vandaag?".encode())
        henk.send(ENDSTREAM, b"")
        roomline = False
        chats = []
        deadline = time.time() + 15
        while time.time() < deadline:
            if "I am in the Living room" in read_file(dump):
                roomline = True
            chats = henk.clone_chats(clonepart)
            if len(chats) >= 3 and henk.clone_endstream(clonepart):
                break
            henk.poll(0.1)
        if "I am in the Living room" in read_file(dump):
            roomline = True
        report("(1c) ordinary conversation in the living room, and "
               "the captured prompt renders where he stands",
               chats == SENTENCES and roomline,
               f"chats={len(chats)} roomline={roomline}")
        henk.close()
        obs.close()
        time.sleep(1)

        bep = join_human(apikey, fixtures["bep"]["humantoken"])
        chats = converse(bep, clonepart,
                         "Wij gaan morgen zeilen op het meer.")
        bep.close()
        report("(1d) the second visit (zeilen) answers and is lived",
               chats == SENTENCES, f"chats={len(chats)}")
        time.sleep(1)
        henk = join_human(apikey, fixtures["henk"]["humantoken"])
        # Paced turns, the wensboom turn LAST: each turn's
        # think job (classify + reflect, about half a
        # second on the worker's one-second tick) must
        # complete before the next turn lands - a pending
        # turn job is a single slot, and rapid turns
        # overwrite it. The wensboom turn's own reflection
        # is the wish (the mock's wensboom answer), and
        # with no turn after it, nothing can take its
        # place before the conversation-end review reads
        # the chain.
        for text in ["De windmolen aan de rivier draait weer.",
                     "Het schilderij aan de muur is eindelijk af.",
                     "De trein naar Utrecht vertrekt vanaf spoor "
                     "vijf.",
                     "Mijn fiets heeft een lekke band sinds "
                     "gisteren.",
                     "De wensboom in de tuin staat prachtig te "
                     "bloeien."]:
            chats = converse(henk, clonepart, text)
            time.sleep(2.5)
        henk.close()
        goal = wait_log(log_r1, "created from thought", timeout=90)
        goals = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.goals")) or 0)
        report("(2a) the wensboom wish becomes a goal at the review, "
               "as in layer 5 - resident life changes none of that",
               goal and goals == 1, f"goal={goal} goals={goals}")
        replanned = wait_log(log_r1,
                             "day plan written (the standing goal "
                             "changed", timeout=40)
        dayplanrows = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.state "
            f"WHERE statekey = 'dayplan'")) or 0)
        rawplan = mariadb(
            f"SELECT payload FROM clone{cid}.state "
            f"WHERE statekey = 'dayplan'", raw=True)
        report("(2b) the day plan is recomposed naming the standing "
               "goal, and stands encrypted in the state store",
               replanned and dayplanrows == 1
               and b"wensboom" not in rawplan and len(rawplan) > 100,
               f"replanned={replanned} rows={dayplanrows} "
               f"payloadbytes={len(rawplan)}")

        # The plan-biased idle reflection: the first think
        # call carrying the NEW plan (the one naming the
        # goal) must reflect the wensboom visit (the
        # plan's own material), not the older zeilen one -
        # a zeilen material first means the bias did not
        # steer. The watch starts at the replan: the dump
        # standing then is the baseline, and only calls
        # landing after it count.
        biased = False
        wrongfirst = False
        deadline = time.time() + 120
        seendumpl = read_file(dump) if replanned else None
        while replanned and time.time() < deadline:
            current = read_file(dump)
            if current != seendumpl and "Your day plan:" in current:
                seendumpl = current
                if "drive stands at" in current:
                    continue  # a drive wish thought, not a reflection
                if "wensboom" in current and "zeilen" not in current:
                    biased = True
                    break
                if "zeilen" in current:
                    wrongfirst = True
                    break
            time.sleep(0.3)
        report("(2c) the idle think candidates follow the day plan: "
               "the wensboom visit is reflected before the older "
               "zeilen one, with the plan standing in the thought's "
               "own prompt",
               biased and not wrongfirst,
               f"biased={biased} wrongfirst={wrongfirst}")

        # Backdate the lived experiences so tonight's
        # consolidation has an ended day to settle (the
        # layer-7 rule: a day settles the night after it
        # ends; the suite's day is compressed into one
        # calendar day, so the filing date is moved, not
        # the clock).
        mariadb(f"UPDATE clone{cid}.experiences "
                f"SET createdat = DATE_SUB(NOW(), INTERVAL 1 DAY) "
                f"WHERE origin = 'lived'")

        # ============ phase 2: dozing ==========================
        dozed = wait_log(log_r1, "resident tier awake -> dozing",
                         timeout=90)
        report("(3a) alone and quiet, he dozes where he sits",
               dozed, "")
        henk = join_human(apikey, fixtures["henk"]["humantoken"])
        woke = wait_log(log_r1,
                        "resident tier dozing -> awake "
                        "(a visitor entered the world)", timeout=20)
        report("(3b) a human entering the world wakes him from "
               "the doze", woke, "")
        dozed2 = wait_log_count(log_r1, "-> dozing", 2, timeout=120)
        report("(3c) with the human silent in the kitchen he dozes "
               "again - presence that is not with him does not "
               "hold him awake", dozed2, "")
        henk.messages.clear()
        henk.send(CHAT, "Het is hier stil vandaag.".encode())
        henk.send(ENDSTREAM, b"")
        dropped = wait_log(log_r1,
                           "not taken up (the clone is dozing)",
                           timeout=15)
        time.sleep(3)
        quiet = henk.clone_chats(clonepart) == []
        report("(3d) an unaddressed text in the doze is let go: "
               "no answer, only the one log line",
               dropped and quiet, f"dropped={dropped} quiet={quiet}")
        chats = converse(henk, clonepart, "Karel, ben je daar?")
        named = "wakes from dozing" in read_file(log_r1)
        report("(3e) his name spoken by a human wakes him, and "
               "the text is answered as any other",
               named and chats == SENTENCES,
               f"named={named} chats={len(chats)}")
        henk.close()
        time.sleep(1)

        # The drive wish may already have fired; alone
        # time is what feeds it, so give it its chance
        # before the evening.
        wish = wait_log(log_r1, "trigger drive wish (social)",
                        timeout=240)
        crossed = "the social drive crossed its level" \
            in read_file(log_r1)
        report("(4) the social drive, built over the day's alone "
               "stretches, crosses its level and becomes a wish "
               "candidate the think loop takes up",
               wish and crossed, f"wish={wish} crossed={crossed}")

        # ============ phase 3: the night =======================
        winddown = wait_log(log_r1, "-> winding down", timeout=600)
        report("(5a) the wind-down opens on the config's clock",
               winddown, "")
        walked = wait_log(log_r1, "arrived (walk home)", timeout=60)
        report("(5b) the wind-down walks him home to his rest "
               "place in the kitchen", walked, "")
        asleep = wait_log(log_r1,
                          "resident tier winding down -> sleeping",
                          timeout=180)
        m = re.search(r"he sleeps - energy ([\d.]+), sleepneed "
                      r"([\d.]+)", read_file(log_r1))
        report("(5c) the night opens, the world empty, at his rest "
               "place: he sleeps, with the body numbers logged",
               asleep and m is not None,
               f"asleep={asleep} numbers={m.groups() if m else None}")
        reports_before = usage_reports()
        sjaan = join_human(apikey, fixtures["sjaan"]["clonetoken"])
        time.sleep(3)
        sjaan.messages.clear()
        sjaan.send(CHAT, "Karel, de rozen bloeien mooi.".encode())
        sjaan.send(ENDSTREAM, b"")
        nottaken = wait_log(log_r1,
                            "not taken up (the clone is sleeping)",
                            timeout=15)
        time.sleep(4)
        noanswer = sjaan.clone_chats(clonepart) == []
        reports_after = usage_reports()
        lognow = read_file(log_r1)
        woke_any = lognow.rfind("he wakes") > \
            lognow.rfind("-> sleeping")
        report("(5d) in deep sleep a fellow clone's arrival does "
               "not wake him and her text is not taken up: no "
               "answer, no wake, no LLM spend",
               nottaken and noanswer and not woke_any
               and reports_after == reports_before,
               f"nottaken={nottaken} noanswer={noanswer} "
               f"woke={woke_any} reports={reports_before}->"
               f"{reports_after}")
        sjaan.close()
        settled = wait_log(log_r1, "consolidation replayed",
                           timeout=240)
        facts = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.facts")) or 0)
        logtext = read_file(log_r1)
        report("(5e) the droom opens inside the sleep and the "
               "consolidation settles the ended day there (a fact "
               "lands in the store)",
               settled and facts >= 1
               and logtext.find("consolidation replayed")
               > logtext.find("-> sleeping"),
               f"settled={settled} facts={facts}")

        # ============ phase 4: restart in the night ============
        code = stop_brains(brains)
        report("(6a) brains stops clean inside the night",
               code == 0, f"exit={code}")
        time.sleep(1)
        brains, log_r2 = start_brains("r2", conf)
        live2 = wait_log(log_r2, "step 3 live", timeout=40)
        clonepart2 = welcome_participant(log_r2) or clonepart
        resumed = wait_log(log_r2,
                           "the day resumes in tier sleeping",
                           timeout=20)
        resumeline = wait_log(log_r2,
                              "resumes sleeping at his rest place",
                              timeout=20)
        report("(6b) the restart recovers the resident state: "
               "the new process resumes the sleep tier from the "
               "store, not a blank morning",
               live2 and resumed and resumeline,
               f"live={live2} resumed={resumed} line={resumeline}")
        time.sleep(20)
        # The layer-7 build's own rule, stated exactly: the
        # pending flag is per-process, so a restarted
        # process whose droom is still open looks at the
        # night again - but the persisted cursor is what
        # disposes, and it must settle nothing twice: no
        # replayed experience, no stored fact, no spend.
        facts2 = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.facts")) or 0)
        r2log = read_file(log_r2)
        report("(6c) the completed consolidation is not done "
               "twice: the restarted process, its droom still "
               "open, replays nothing and stores nothing - "
               "the persisted cursor disposes",
               not re.search(r"consolidation replayed [1-9]", r2log)
               and "consolidation stored" not in r2log
               and facts2 == facts,
               f"facts {facts} -> {facts2}")
        bep = join_human(apikey, fixtures["bep"]["humantoken"])
        woke2 = wait_log(log_r2,
                         "he wakes (a visitor entered the world)",
                         timeout=20)
        chats = converse(bep, clonepart2, "Karel, ben je wakker?")
        report("(6d) a human visitor entering the world wakes "
               "him from deep sleep, and he answers her",
               woke2 and chats == SENTENCES,
               f"woke={woke2} chats={len(chats)}")
        bep.close()
        asleep2 = wait_log(log_r2,
                           "resident tier winding down -> sleeping",
                           timeout=120)
        m2 = None
        for match in re.finditer(
                r"he sleeps - energy ([\d.]+), sleepneed ([\d.]+)",
                read_file(log_r2)):
            m2 = match
        report("(6e) the visitor gone and the night still open, "
               "he goes back to sleep",
               asleep2 and m2 is not None, f"asleep2={asleep2}")

        # ============ phase 5: the morning =====================
        woke3 = wait_log(log_r2,
                         "he wakes (the sleep window ended)",
                         timeout=600)
        m3 = None
        for match in re.finditer(
                r"he wakes \(the sleep window ended\) after [\d.]+ "
                r"s in the tier - energy ([\d.]+), sleepneed "
                r"([\d.]+)", read_file(log_r2)):
            m3 = match
        restored = False
        if m2 and m3:
            restored = float(m3.group(1)) > float(m2.group(1)) + 0.25 \
                and float(m3.group(2)) < float(m2.group(2)) - 0.25
        morningline = read_file(log_r2)
        report("(7a) the morning: energy restored and sleepneed "
               "fallen against the sleep-entry numbers, the mood "
               "reset riding the wake (consolidation step 6)",
               woke3 and restored
               and "mood reset toward baseline" in morningline,
               f"entry={m2.groups() if m2 else None} "
               f"wake={m3.groups() if m3 else None}")
        # R2 already holds one "(the wake" plan and one
        # drift - the visitor wake of phase 4; the
        # morning's are the second of each.
        replanned2 = wait_log_count(log_r2, "day plan written "
                                    "(the wake", 2, timeout=30)
        drift2 = wait_log_count(log_r2,
                                "the morning drift takes him to "
                                "Living room", 2, timeout=30)
        report("(7b) a fresh day plan is written at the wake and "
               "the drift proposes the living room again",
               replanned2 and drift2,
               f"plan={replanned2} drift={drift2}")
        total_reports = usage_reports()
        experiences = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.experiences")) or 0)
        history = int(scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{cid}.history")) or 0)
        report("(7c) the soak: one compressed day of thinking, "
               "dreaming and living stays bounded - the usage "
               "reports and the clone's own tables hold the day's "
               "records, not a runaway",
               0 < total_reports <= 250 and experiences <= 80
               and history <= 300,
               f"reports={total_reports} experiences={experiences} "
               f"history={history}")
        code = stop_brains(brains)
        report("(7d) brains exits clean on sigterm at the day's "
               "end", code == 0, f"exit={code}")

    finally:
        for proc in procs:
            try:
                proc.send_signal(signal.SIGTERM)
            except (ProcessLookupError, OSError):
                pass
        for proc in procs:
            try:
                proc.wait(timeout=5)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass
        if fixtures:
            cid = fixtures["karel"]["cloneid"]
            try:
                mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
            except Exception:
                pass

    failed = [name for name, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} checks passed"
          + (f"; FAILED: {failed}" if failed else ""), flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
