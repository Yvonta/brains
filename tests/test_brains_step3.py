#!/usr/bin/env python3
"""Brains step-3 integration tests: clone data, the
encrypted local memory, and metering.

Unlike the step-1/2 suites, this one runs the FULL real
stack: the real Yvonta API binary on a real MariaDB 10.11
(tests/step3fixtures.py builds the fixtures through the
API's own bootstrap and calls), the real Axon binary, the
real Brains binary, and tests/mockcortex.py as the LLM
(with API-Key enforcement and Ollama token counts on the
final stream object). Database assertions go through the
mariadb client binary.

Checks (the step's contract):
  (1) a conversation writes history rows whose payload is
      ciphertext (the spoken text is NOT in the raw bytes)
      and a persons row;
  (2) after a restart the history is loaded (log line) and
      the mock Cortex receives a prompt containing the
      earlier turn's text;
  (3) a delivered reply produces exactly one API
      usagereports row (stage=llm, units = prompt+eval
      counts), one creditledger debit, and the outbox
      drains;
  (4) Brains killed after enqueue but before the API ack,
      then restarted, sends the same requestid once - one
      report row, one ledger row, no double debit;
  (5) a failed LLM call (wrong Cortex key) produces no
      report at all;
  (6) a wrong memorykey fails the canary: clear fatal log,
      no replies, Brains stays up retrying;
  (7) a zero balance: hello/join works, one graceful line,
      then quiet - and nothing is metered.

    python3 tests/test_brains_step3.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs: MariaDB running locally with root socket access
(the fixtures prepare step), the built Yvonta API at
~/workspace/yvonta-api/build/yvontaapi.
Prints one PASS/FAIL line per check; exit code 0 only if
all pass. Standard library only.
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
FRAME = llm.FRAME
CHAT, ENDSTREAM, WELCOME = llm.CHAT, llm.ENDSTREAM, llm.WELCOME

BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")

API_PORT = 18093
AXON_PORT = 18094
MOCK_PORT = 18095
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY
WRONG_KEY = llm.WRONG_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES
UNITS = 18  # the mock's prompt_eval_count 11 + eval_count 7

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


def mariadb(statement, user="root", password=None, host=None, raw=False, db=None):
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
    return out.stdout if raw else out.stdout.decode(errors="replace")


def api_sql(statement):
    return mariadb(statement, user="yvontaapi",
                   password="apitest-pass-0123456789", host="127.0.0.1",
                   db="yvontaapi")


def scalar(text):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    return lines[0].strip() if lines else ""


def main():
    tmp = tempfile.mkdtemp(prefix="brainsstep3-")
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
        apiproc = spawn([API, "--config", apiconf],
                        os.path.join(tmp, "yvontaapi.log"))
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
        rijk, arm = fixtures["rijk"], fixtures["arm"]
        worldid = fixtures["worldid"]
        report("setup: real api + fixtures (two maintainers, world, map)",
               True, f"world={worldid} clone rijk={rijk['cloneid']} arm={arm['cloneid']}")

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
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] + memconf + extra

        # the observer (rijk's Bep) steers the walking humans
        obs = join_human(rijk["apikey"], rijk["beptoken"])
        henk = join_human(rijk["apikey"], rijk["humantoken"])

        # ============ phase 1: conversation, memory, metering
        mariadb(f"DROP DATABASE IF EXISTS clone{rijk['cloneid']}")
        brains, log1 = start_brains("een", brains_conf(rijk, llmconf))
        live = wait_log(log1, "step 3 live")
        logtext = read_file(log1)
        report("(setup) step-3 startup lines: clone record, balance, memory, canary, history",
               live
               and f"clone record fetched: id {rijk['cloneid']}" in logtext
               and "api balance 1000 credits" in logtext
               and f"memory: connected (database clone{rijk['cloneid']}" in logtext
               and ("canary ok" in logtext or "canary written" in logtext)
               and "history loaded: 0 turn(s)" in logtext,
               "" if live else logtext[-800:])
        clonepart = welcome_participant(log1)
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        report("(setup) human walks up to the clone (real api resolve + map)",
               arrived and clonepart is not None)

        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, vertel eens iets.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clonepart)
            if len(chats) >= 3 and henk.clone_endstream(clonepart):
                break
            henk.poll(0.2)
        report("(setup) the LLM answer arrives as in step 2", chats == SENTENCES,
               f"chats={chats}")

        logtext = read_file(log1)
        m = re.search(r"metered reply to participant \d+: 18 llm units \(requestid (\S+),",
                      logtext)
        requestid1 = m.group(1) if m else None
        report("(3a) per-reply metering line: 18 units, requestid logged",
               requestid1 is not None,
               requestid1 or logtext[-500:])

        # the outbox drains: exactly one report + one debit
        drained = False
        deadline = time.time() + 20
        while time.time() < deadline:
            n = scalar(api_sql(
                f"SELECT COUNT(*) FROM usagereports WHERE requestid = '{requestid1}'"))
            if n == "1":
                drained = True
                break
            time.sleep(0.5)
        units = scalar(api_sql(
            f"SELECT units FROM usagereports WHERE requestid = '{requestid1}'")) \
            if drained else ""
        stage = scalar(api_sql(
            f"SELECT stage FROM usagereports WHERE requestid = '{requestid1}'")) \
            if drained else ""
        ledger = scalar(api_sql(
            f"SELECT COUNT(*) FROM creditledger WHERE requestid = '{requestid1}'"))
        balance = scalar(api_sql(
            f"SELECT balancecredits FROM users WHERE id = {rijk['maintainerid']}"))
        outbox = scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.outbox"))
        report("(3) one usagereports row (stage=llm, units=18), one ledger debit, "
               "balance 1000 -> 999, outbox drained",
               drained and units == "18" and stage == "llm" and ledger == "1"
               and balance == "999" and outbox == "0",
               f"units={units} stage={stage} ledger={ledger} balance={balance} outbox={outbox}")

        hist = mariadb(f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.history")
        persons = mariadb(f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.persons")
        payload = mariadb(f"SELECT payload FROM clone{rijk['cloneid']}.history "
                          f"ORDER BY id LIMIT 1", raw=True)
        report("(1) history rows written, payload is ciphertext, persons row exists",
               scalar(hist) == "2" and scalar(persons) == "1"
               and b"vertel eens iets" not in payload
               and b"mock geeft antwoord" not in payload
               and len(payload) > 60,
               f"history={scalar(hist)} persons={scalar(persons)} payloadbytes={len(payload)}")
        code = stop_brains(brains)
        report("phase 1: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase 2: restart recall ----------------
        brains, log2 = start_brains("twee", brains_conf(rijk, llmconf))
        live = wait_log(log2, "step 3 live")
        logtext = read_file(log2)
        clonepart = welcome_participant(log2)
        m = re.search(r"history loaded: (\d+) turn\(s\)", logtext)
        report("(2a) after restart the history is loaded from memory",
               live and m is not None and m.group(1) == "2",
               m.group(0) if m else logtext[-500:])
        henk.messages.clear()
        henk.send(CHAT, "Weet je nog wat ik je vroeg?".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clonepart)
            if len(chats) >= 3 and henk.clone_endstream(clonepart):
                break
            henk.poll(0.2)
        prompt = read_file(dump)
        report("(2) the prompt for the new turn contains the earlier turn's text",
               chats == SENTENCES and "vertel eens iets" in prompt,
               f"chats={chats} prompt-has-earlier={'vertel eens iets' in prompt}")
        code = stop_brains(brains)
        report("phase 2: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase 3: outbox crash / no double debit
        brains, log3 = start_brains("drie", brains_conf(rijk, llmconf))
        live = wait_log(log3, "step 3 live")
        clonepart = welcome_participant(log3)
        apiproc.send_signal(signal.SIGSTOP)   # the API stops answering
        henk.messages.clear()
        henk.send(CHAT, "Nog een vraag voor je.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clonepart)
            if len(chats) >= 3 and henk.clone_endstream(clonepart):
                break
            henk.poll(0.2)
        logtext = read_file(log3)
        m = re.search(r"metered reply to participant \d+: 18 llm units \(requestid (\S+),",
                      logtext)
        requestid3 = m.group(1) if m else None
        pending = scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.outbox "
            f"WHERE requestid = '{requestid3}'")) if requestid3 else "?"
        report("(4a) reply delivered with the api down; report persisted in the outbox",
               chats == SENTENCES and requestid3 is not None and pending == "1",
               f"chats={chats} requestid={requestid3} pending={pending}")
        brains.kill()   # crash: no ack was possible, no clean shutdown
        brains.wait(timeout=5)
        apiproc.kill()
        apiproc.wait(timeout=5)
        procs.remove(apiproc)
        apiproc = spawn([API, "--config", apiconf],
                        os.path.join(tmp, "yvontaapi2.log"))
        up = wait_port(API_PORT)
        brains, log3b = start_brains("drieb", brains_conf(rijk, llmconf))
        live = live and up and wait_log(log3b, "step 3 live")
        drained = False
        deadline = time.time() + 25
        while time.time() < deadline:
            n = scalar(api_sql(
                f"SELECT COUNT(*) FROM usagereports WHERE requestid = '{requestid3}'"))
            if n == "1":
                drained = True
                break
            time.sleep(0.5)
        ledger = scalar(api_sql(
            f"SELECT COUNT(*) FROM creditledger WHERE requestid = '{requestid3}'"))
        outbox = scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.outbox "
            f"WHERE requestid = '{requestid3}'"))
        report("(4) after the crash the same requestid is sent once: one report, "
               "one ledger row, outbox empty for it",
               drained and ledger == "1" and outbox == "0",
               f"drained={drained} ledger={ledger} outbox={outbox}")
        code = stop_brains(brains)
        report("phase 3: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase 4: failed LLM -> no report -------
        before = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE cloneid = {rijk['cloneid']}"))
        brains, log4 = start_brains(
            "vier", brains_conf(rijk, [f"cortexbaseurl={MOCK_URL}",
                                       f"cortexapikey={WRONG_KEY}",
                                       "llmmodel=gemma2:2b"]))
        wait_log(log4, "step 3 live")
        clonepart = welcome_participant(log4)
        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, hoor je me?".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clonepart)
            if chats and henk.clone_endstream(clonepart):
                break
            henk.poll(0.2)
        time.sleep(2)
        after = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE cloneid = {rijk['cloneid']}"))
        outbox = scalar(mariadb(f"SELECT COUNT(*) FROM clone{rijk['cloneid']}.outbox"))
        report("(5) a failed LLM call (wrong cortex key) -> fallback spoken, no report",
               chats == [FALLBACK] and after == before and outbox == "0",
               f"chats={chats} reports {before}->{after} outbox={outbox}")
        code = stop_brains(brains)
        report("phase 4: brains exits clean on sigterm", code == 0, f"exit={code}")

        # ============ phase 5: wrong memorykey ---------------
        wrongconf = brains_conf(rijk, llmconf)
        wrongconf = [f"memorykey={fixtures['wrongkey']}" if ln.startswith("memorykey=")
                     else ln for ln in wrongconf]
        brains, log5 = start_brains("vijf", wrongconf)
        failed = wait_log(log5, "CANARY CHECK FAILED", timeout=20)
        clonepart = welcome_participant(log5)
        henk.messages.clear()
        henk.send(CHAT, "Hallo Karel, ben je daar?".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 6
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(clonepart)
            if chats:
                break
            henk.poll(0.2)
        alive = brains.poll() is None
        report("(6) wrong memorykey: canary failure logged, no reply, brains stays up",
               failed and chats == [] and alive,
               f"canaryfail={failed} chats={chats} alive={alive}")
        code = stop_brains(brains)
        report("phase 5: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk.close()

        # ============ phase 6: zero balance ------------------
        mariadb(f"DROP DATABASE IF EXISTS clone{arm['cloneid']}")
        brains, log6 = start_brains("zes", brains_conf(arm, llmconf))
        live = wait_log(log6, "step 3 live")
        logtext = read_file(log6)
        m = re.search(r"welcome - participant (\d+)", logtext)
        clonepart6 = int(m.group(1)) if m else None
        henk6 = join_human(arm["apikey"], arm["humantoken"])
        arrived = henk6.move_to(-5.0, 4.0, tracker=obs) if clonepart6 else False
        henk6.messages.clear()
        henk6.send(CHAT, "Hallo Karel, hoe gaat het?".encode())
        henk6.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk6.clone_chats(clonepart6)
            if chats and henk6.clone_endstream(clonepart6):
                break
            henk6.poll(0.2)
        first = list(chats)
        henk6.messages.clear()
        henk6.send(CHAT, "Ben je er nog?".encode())
        henk6.send(ENDSTREAM, b"")
        deadline = time.time() + 6
        while time.time() < deadline:
            chats = henk6.clone_chats(clonepart6)
            if chats:
                break
            henk6.poll(0.2)
        logtext = read_file(log6)
        reports6 = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE cloneid = {arm['cloneid']}"))
        report("(7) zero balance: join works, one graceful line, then quiet, no metering",
               live and arrived and first == [GRACE] and chats == []
               and "graceful line delivered" in logtext and reports6 == "0",
               f"first={first} second={chats} reports={reports6}")
        code = stop_brains(brains)
        report("phase 6: brains exits clean on sigterm", code == 0, f"exit={code}")
        henk6.close()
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
            for tag in ("rijk", "arm"):
                try:
                    mariadb(f"DROP DATABASE IF EXISTS "
                            f"clone{fixtures[tag]['cloneid']}")
                except Exception:
                    pass

    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
