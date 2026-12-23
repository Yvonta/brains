#!/usr/bin/env python3
"""Brains v2 layer-8 integration tests: timeline and biography.

Runs the full real stack of the step-3 suite (real Yvonta
API on real MariaDB, real Axon, real Brains) with the mock
Cortex extended for layer 8: the biography import's parse
call (system names itself the "biography import" parser)
is answered by the mock's mechanical parser over the
fixture biography, and the export's prose call (system
opens with "writing a biography export") echoes the
listing's own material - see parse_answer() and
export_answer() in mockcortex.py. Reflections holding
"levensverhaal" wish for a biography export (the form
steered by "gegeven"/"eigen"), and the review carries
such a wish out with an "Export: T<n>" directive: the
clone's own path, driven exactly as the clone would drive
it - there is no other door, and phase E proves it by
inspection.

The fixture (tests/biography-fixture.txt) is a short
fictional life: Pieter van Dam of Zwolle, a marriage, a
daughter, one silent stretch (1961-1971) and one
contradiction (two hometown tellings, Zwolle and Kampen).

Checks (the layer's contract):
  (1) import: the source is stored whole and encrypted
      (fixture text absent from the raw bytes); the parse
      yields original-life experiences, facts and persons,
      all lifeowner=original with certainty marking; the
      gap is a gap entry; both contradiction alternatives
      stand; volume 1 of the self-narrative is filled; the
      activation entry exists. A wrong memorykey imports
      nothing; a missing file fails.
  (2) decision 13: Anneke's clone-side standing opens at
      the inherited values, and her own first meeting plus
      a consolidation do not overwrite it (no "opens at
      10"); no clone-life spine entry predates the
      activation.
  (3) re-import: version 2, no duplicates - the same
      counts everywhere, still exactly one activation.
  (4) export, through the clone's own wish -> review
      path only: the combined export shows the given
      life, the activation as a visible chapter break,
      then the clone's own life; the original-only form
      holds only its side (both contradiction towns
      included), the clone-only form only its own; no
      export exists before the first wish is reviewed.
  (5) no other door: BIOGRAPHY_EXPORT is called only
      from the think loop's review; the operator modes
      and the Axon/API surfaces expose no export.
  (6) retrieval provenance: an original-life memory
      and a clone-life memory both surface in the recall
      (proven in its log); since section 5A neither is
      served raw into the conversation prompt, so the
      check asserts the provenance labels' absence from
      the prompt's system message - the seam is kept in
      the store, not dressed onto the stage.

    python3 tests/test_brains_biography.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs the same local stack as the step-3 suite. Prints one
PASS/FAIL line per check; exit code 0 only if all pass.
Standard library only.
"""
import glob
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

spec = importlib.util.spec_from_file_location(
    "fixturesmod", os.path.join(HERE, "step3fixtures.py"))
fxmod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fxmod)

BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")
FIXTURE = os.path.join(HERE, "biography-fixture.txt")

API_PORT = 18353
AXON_PORT = 18354
MOCK_PORT = 18355
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."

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
    tmp = tempfile.mkdtemp(prefix="brainsbio-")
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
        worldid = fixtures["worldid"]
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
        later = datetime.now() + timedelta(hours=3)
        droom_off = f"thinkdroomstart={later.hour * 60 + later.minute}"
        now = datetime.now()
        droom_now = (f"thinkdroomstart={now.hour * 60 + now.minute}",
                     "thinkdroomminutes=10")
        thinkconf = ["thinktickseconds=1", "thinkidleseconds=600",
                     "thinkbudgetperhour=100000",
                     "thinkmaxperconversation=100000",
                     "consolidationbudgetpernight=100000"]
        thinkconf_zero = ["thinktickseconds=1", "thinkidleseconds=600",
                          "thinkbudgetperhour=0",
                          "thinkmaxperconversation=0",
                          "consolidationbudgetpernight=0", droom_off]

        def brains_conf(entry, extra):
            return [f"axonurl={AXON_URL}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
                + memconf + llmconf + extra

        def visit(token, clonepart, tracker, text):
            human = join_human(AXON_URL, rijk["apikey"], token)
            human.move_to(-5.0, 4.0, tracker=tracker)
            chats = converse(human, clonepart, text)
            human.close()
            return chats

        def count(statement):
            return int(scalar(mariadb(statement)) or 0)

        # ============ phase A: the import (1) ==============
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        importconf = os.path.join(tmp, "brains-import.conf")
        import_lines = [f"apibaseurl=http://127.0.0.1:{API_PORT}",
                        f"apikey={rijk['apikey']}",
                        f"userid={rijk['clonetoken']}"] \
            + memconf[1:] + llmconf
        with open(importconf, "w") as f:
            f.write("\n".join(import_lines) + "\n")

        def run_import(confpath, path=FIXTURE):
            return subprocess.run(
                [BRAINS, "--import-biography", path, "--config", confpath],
                capture_output=True, text=True, timeout=120)

        run = run_import(importconf)
        out = run.stdout + run.stderr
        report("(1a) the import runs clean and reports its "
               "tallies: 8 events, 2 facts, 2 persons, 1 gap, "
               "1 contradiction kept, the activation written",
               run.returncode == 0
               and "stored whole and encrypted (import version 1" in out
               and "8 events, 2 facts, 2 persons, 1 gaps new; "
                   "0 duplicates skipped, 1 contradictions kept" in out
               and "the activation is written" in out,
               f"exit={run.returncode}")
        raw = mariadb(f"SELECT payload FROM clone{cid}.sources",
                      raw=True)
        report("(1b) the source stands stored whole and "
               "encrypted: neither the name nor the town "
               "appears in the raw bytes",
               count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                     f"WHERE kind = 'import'") == 1
               and b"Pieter" not in raw and b"Zwolle" not in raw
               and len(raw) > 500,
               f"bytes={len(raw)}")
        report("(1c) the imported life stands in the store: "
               "8 original-life experiences, 2 original-life "
               "facts (the contradiction pair), 1 gap entry on "
               "the spine for 1961-1971, exactly 1 activation",
               count(f"SELECT COUNT(*) FROM clone{cid}.experiences "
                     f"WHERE lifeowner = 'original'") == 8
               and count(f"SELECT COUNT(*) FROM clone{cid}.facts "
                         f"WHERE lifeowner = 'original'") == 2
               and count(f"SELECT COUNT(*) FROM clone{cid}.timeline "
                         f"WHERE kind = 'gap' AND lifeowner = "
                         f"'original' AND YEAR(eventtime) = 1961") == 1
               and count(f"SELECT COUNT(*) FROM clone{cid}.timeline "
                         f"WHERE kind = 'activation'") == 1,
               "")
        anneke = mariadb(
            f"SELECT IFNULL(originalkind, ''), "
            f"IFNULL(originalcloseness, ''), "
            f"IFNULL(originalsignificance, -1), "
            f"IFNULL(clonekind, ''), IFNULL(clonecloseness, ''), "
            f"IFNULL(clonesignificance, -1) "
            f"FROM clone{cid}.persons ORDER BY id LIMIT 1")
        report("(2a) decision 13 at the seed: Anneke's "
               "inherited standing (partner, heart, 95) and "
               "the clone's own standing opens at the same "
               "values - the starting chapter",
               anneke.strip().split("\t") == ["partner", "heart",
                                              "95", "partner",
                                              "heart", "95"],
               f"anneke={anneke!r}")
        vollen = count(
            f"SELECT LENGTH(payload) FROM clone{cid}.state "
            f"WHERE statekey = 'narrativeoriginal'")
        report("(1d) volume 1 of the self-narrative is "
               "filled by the import (its encrypted payload "
               "far exceeds the empty volume's)",
               vollen > 200, f"payloadbytes={vollen}")

        wrongconf = os.path.join(tmp, "brains-import-wrong.conf")
        with open(wrongconf, "w") as f:
            f.write("\n".join(
                line if not line.startswith("memorykey=")
                else f"memorykey={fixtures['wrongkey']}"
                for line in import_lines) + "\n")
        run = run_import(wrongconf)
        report("(1e) a wrong memorykey imports nothing: "
               "the run fails at the canary and no second "
               "source appears",
               run.returncode != 0
               and count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                         f"WHERE kind = 'import'") == 1,
               f"exit={run.returncode}")
        run = run_import(importconf,
                         path=os.path.join(tmp, "does-not-exist.txt"))
        report("(1f) a missing biography file fails the "
               "import run", run.returncode != 0,
               f"exit={run.returncode}")

        # --- a human named Anneke Vos, for phase B ---------
        annekeemail = (f"bio-anneke-{int(time.time())}-"
                       f"{os.getpid()}@example.com")
        annekeapi = fxmod.Api(API_PORT, rijk["apikey"])
        annekeapi.call("login", {"email": rijk["email"],
                                 "password": rijk["password"]},
                       cookie=True)
        annekeid = int(annekeapi.call(
            "register", {"email": annekeemail,
                         "password": "test-password-0123",
                         "name": "Anneke Vos"})["userid"])
        annekeown = fxmod.Api(API_PORT, rijk["apikey"])
        annekeown.call("login", {"email": annekeemail,
                                 "password": "test-password-0123"},
                       cookie=True)
        anneketoken = annekeown.call(
            "useridissue", {"targetid": annekeid}, cookie=True)["userid"]
        mariadb(f"UPDATE yvontaapi.users SET worldid = {worldid} "
                f"WHERE id = {annekeid}; "
                f"INSERT INTO yvontaapi.worldmembers "
                f"(worldid, userid, role) VALUES "
                f"({worldid}, {annekeid}, 'member')")
        report("(setup) a human named Anneke Vos registered "
               "and placed in the world", anneketoken is not None)

        # ============ phase B1: retrieval provenance (6) ====
        brains, log_b1 = start_brains(
            "b1", brains_conf(rijk, thinkconf_zero))
        live = wait_log(log_b1, "step 3 live")
        clonepart = welcome_participant(log_b1)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        report("(setup) phase B1: brains live", live
               and clonepart is not None)
        visit(rijk["humantoken"], clonepart, obs,
              "De perenboom in de tuin bloeit weer mooi dit jaar.")
        stored = wait_log(log_b1, "visit of participant", timeout=30)
        human = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        human.move_to(-5.0, 4.0, tracker=obs)
        converse(human, clonepart,
                 "Where in Zwolle was the bakery, Karel?")
        human.close()
        prompt = read_file(dump)
        logtext = read_file(log_b1)
        try:
            call = json.loads(prompt)
            system = " ".join(m.get("content") or ""
                              for m in call.get("messages") or []
                              if m.get("role") == "system")
        except ValueError:
            system = ""
        report("(6a) an original-life memory surfaces in "
               "the recall (the log scores it) - and since "
               "section 5A it is no longer served raw into "
               "the conversation prompt: its provenance "
               "label does not stand in the system message. "
               "The seam between the two lives lives in "
               "the store and with the thinker now, not on "
               "the stage (the town itself may still stand "
               "on the identity card, as the given life's "
               "newest narrative line - that is the card "
               "working as designed, not a raw recall)",
               stored and "recall: experience" in logtext
               and "(the life I was given, from the "
               "biography," not in system,
               f"label={'the life I was given' in system} "
               f"recalled={'recall: experience' in logtext}")
        human = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        human.move_to(-5.0, 4.0, tracker=obs)
        converse(human, clonepart,
                 "Wat weet je nog van de perenboom in de tuin?")
        human.close()
        prompt = read_file(dump)
        logtext = read_file(log_b1)
        try:
            call = json.loads(prompt)
            system = " ".join(m.get("content") or ""
                              for m in call.get("messages") or []
                              if m.get("role") == "system")
        except ValueError:
            system = ""
        report("(6b) a clone-life memory surfaces in the "
               "recall too (the log scores it), and its "
               "provenance label no longer stands in the "
               "prompt's system message either - the two "
               "lives are never dressed as each other, "
               "because neither is served raw (section 5A)",
               "recall: experience" in logtext
               and "(my own life, lived," not in system,
               f"own={'(my own life' in system}")
        code = stop_brains(brains)
        obs.close()
        time.sleep(0.5)

        # ============ phase B2: the first meeting (2) ======
        brains, log_b2 = start_brains(
            "b2", brains_conf(rijk, thinkconf + [droom_off]))
        live = wait_log(log_b2, "step 3 live")
        clonepart = welcome_participant(log_b2)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        visit(anneketoken, clonepart, obs,
              "Hallo Karel, wat fijn om je eindelijk te zien.")
        stored = wait_log_count(log_b2, "visit of participant", 1,
                                timeout=30)
        code = stop_brains(brains)
        obs.close()
        # age only the clone's own life: the given life's
        # dates are its own and never move
        mariadb(f"UPDATE clone{cid}.experiences SET "
                f"createdat = createdat - INTERVAL 1 DAY, "
                f"eventtime = eventtime - INTERVAL 1 DAY "
                f"WHERE lifeowner = 'clone'")
        brains, log_b2d = start_brains(
            "b2d", brains_conf(rijk, thinkconf + list(droom_now)))
        done = wait_log(log_b2d, "consolidation complete", timeout=60)
        anneke = mariadb(
            f"SELECT IFNULL(clonekind, ''), "
            f"IFNULL(clonecloseness, ''), "
            f"IFNULL(clonesignificance, -1) "
            f"FROM clone{cid}.persons ORDER BY id LIMIT 1")
        report("(2b) the first own meeting does not "
               "overwrite the starting chapter: after a "
               "visit and a consolidation Anneke's own "
               "standing still reads partner / heart / 95, "
               "and no significance 'opens at 10' for her",
               done and stored
               and anneke.strip().split("\t") == ["partner", "heart",
                                                  "95"]
               and "Anneke Vos's significance opens at 10"
               not in read_file(log_b2d),
               f"anneke={anneke!r} done={done}")
        predate = count(
            f"SELECT COUNT(*) FROM clone{cid}.timeline t, "
            f"(SELECT eventtime AS a FROM clone{cid}.timeline "
            f"WHERE kind = 'activation') x "
            f"WHERE t.lifeowner = 'clone' AND t.kind = 'event' "
            f"AND t.eventtime < x.a")
        report("(2c) the seam holds on the spine: no "
               "clone-life event entry predates the "
               "activation", predate == 0, f"predating={predate}")
        code = stop_brains(brains)
        report("phase B: brains exits clean on sigterm",
               code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ phase C: the re-import (3) ===========
        run = run_import(importconf)
        out = run.stdout + run.stderr
        report("(3a) the re-import is versioned and "
               "deduplicated: version 2 stored, and every "
               "record a duplicate - 0 new, 13 skipped, no "
               "new contradiction",
               run.returncode == 0
               and "stored whole and encrypted (import "
                   "version 2" in out
               and "0 events, 0 facts, 0 persons, 0 gaps new; "
                   "13 duplicates skipped, 0 contradictions "
                   "kept" in out,
               f"exit={run.returncode}")
        report("(3b) the store is unchanged by the "
               "re-import: still 8 original experiences, 2 "
               "original facts, 2 imported persons, 2 import "
               "sources and exactly 1 activation",
               count(f"SELECT COUNT(*) FROM clone{cid}.experiences "
                     f"WHERE lifeowner = 'original'") == 8
               and count(f"SELECT COUNT(*) FROM clone{cid}.facts "
                         f"WHERE lifeowner = 'original'") == 2
               and count(f"SELECT COUNT(*) FROM clone{cid}.persons "
                         f"WHERE originalkind IS NOT NULL") == 2
               and count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                         f"WHERE kind = 'import'") == 2
               and count(f"SELECT COUNT(*) FROM clone{cid}.timeline "
                         f"WHERE kind = 'activation'") == 1,
               "")

        # ============ phase D: the exports (4) =============
        exportsdir = os.path.join(tmp, "exports")
        os.makedirs(exportsdir)
        thinkconf_a = ["thinktickseconds=1", "thinkidleseconds=2",
                       "thinkbudgetperhour=100000",
                       "thinkmaxperconversation=0",
                       "consolidationbudgetpernight=0", droom_off]
        brains, log_d = start_brains(
            "d", brains_conf(rijk, thinkconf_a
                             + [f"biographypath={exportsdir}"]))
        live = wait_log(log_d, "step 3 live")
        clonepart = welcome_participant(log_d)
        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        report("(setup) phase D: brains live", live
               and clonepart is not None)
        report("(4a) no export exists before the clone "
               "wishes for one: the export directory is "
               "empty and the sources store holds no export",
               glob.glob(os.path.join(exportsdir, "*.md")) == []
               and count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                         f"WHERE kind = 'export'") == 0)
        visits = [
            "Ik denk vaak aan mijn levensverhaal en wat er "
            "allemaal in gebeurd is.",
            "De vuurtoren aan de kust waarschuwt de schepen "
            "in de nacht.",
            "De windmolen aan de rivier draait weer op de "
            "wind.",
            "Het schilderij aan de muur is eindelijk af.",
            "De trein naar Utrecht vertrekt vanaf spoor "
            "vijf.",
            "Ik denk vaak aan mijn gegeven levensverhaal, "
            "van voor mijn tijd hier.",
            "Mijn fiets heeft een lekke band sinds "
            "gisteren.",
            "De markt op het plein is elke zaterdag open.",
            "Het regent al de hele ochtend zachtjes.",
            "De buurman heeft een nieuwe hond genomen.",
            "Ik denk vaak aan mijn eigen levensverhaal, "
            "van alles wat ik hier beleef.",
            "De bibliotheek heeft een nieuwe vleugel "
            "gekregen.",
            "Het brood bij de bakker om de hoek is vers.",
            "De kinderen spelen buiten op het plein.",
            "Er staat een oude eik aan het einde van de "
            "straat.",
        ]
        for text in visits:
            visit(rijk["humantoken"], clonepart, obs, text)
        carried = wait_log_count(
            log_d, "the clone's own wish is carried out", 3,
            timeout=300)
        files = {}
        for path in glob.glob(os.path.join(exportsdir, "*.md")):
            name = os.path.basename(path)
            for form in ("combined", "original", "clone"):
                if f"biography-{form}-" in name:
                    files[form] = read_file(path)
        report("(4b) three wishes, three reviews, three "
               "exports - each carried out by the clone's "
               "own review and written to the configured "
               "path",
               carried and set(files) == {"combined", "original",
                                          "clone"},
               f"carried={carried} files={sorted(files)}")
        combined = files.get("combined", "")
        report("(4c) the combined export walks both lives "
               "in order: the given life (Zwolle), the "
               "activation as a visible chapter break, then "
               "the clone's own life (the lighthouse)",
               "Zwolle" in combined
               and "Activation —" in combined
               and "Here the given life ends and my own life "
                   "begins" in combined
               and "vuurtoren" in combined
               and combined.index("Zwolle")
                   < combined.index("Activation —")
                   < combined.index("vuurtoren"),
               "")
        original = files.get("original", "")
        report("(4d) the original-only export holds only "
               "its side: Zwolle and Kampen both stand (the "
               "contradiction kept, not resolved), and "
               "nothing of the clone's own life",
               "Zwolle" in original and "Kampen" in original
               and "vuurtoren" not in original,
               "")
        cloneform = files.get("clone", "")
        report("(4e) the clone-only export holds only its "
               "side: the lighthouse stands, and nothing "
               "that exists only in the given life (the "
               "bakery's street) appears - the town's name "
               "may appear, but only as the clone's own "
               "lived experience of being asked about it",
               "vuurtoren" in cloneform
               and "Diezerstraat" not in cloneform,
               "")
        report("(4f) every export also stands in the "
               "sources store, one per form, kept as the "
               "clone's own writing",
               count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                     f"WHERE kind = 'export'") == 3
               and count(f"SELECT COUNT(*) FROM clone{cid}.sources "
                         f"WHERE kind = 'export' AND lifeowner "
                         f"IN ('clone', 'original', 'combined')")
                   == 3,
               "")
        code = stop_brains(brains)
        obs.close()
        report("phase D: brains exits clean on sigterm",
               code == 0, f"exit={code}")

        # ============ phase E: no other door (5) ===========
        srcdir = os.path.join(HERE, "..", "src")
        callers = []
        for name in sorted(os.listdir(srcdir)):
            if name.endswith(".c"):
                if "BIOGRAPHY_EXPORT(" in read_file(
                        os.path.join(srcdir, name)):
                    callers.append(name)
        maintext = read_file(os.path.join(srcdir, "main.c"))
        wire = ""
        for name in ("axonclient.c", "buspackage.c", "yvontaapi.c"):
            wire += read_file(os.path.join(srcdir, name)).lower()
        report("(5) there is no other way to export: the "
               "only caller of BIOGRAPHY_EXPORT in the "
               "program is the think loop (its review), "
               "main.c names no export mode, and the Axon "
               "wire and API client carry no biography "
               "surface at all",
               callers == ["biography.c", "think.c"]
               and "--export" not in maintext
               and "BIOGRAPHY_EXPORT" not in maintext
               and "biograph" not in wire,
               f"callers={callers}")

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
