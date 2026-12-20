#!/usr/bin/env python3
"""Brains step-4 integration tests: arbitration and
autonomy - floor control, group conversation, the decide
gate, clone-to-clone chatter, promise goals, and the
recording indicator's wire truth.

The full real stack, like step 3: the real Yvonta API on
a real MariaDB (tests/step4fixtures.py: one rich
maintainer, TWO clones - Kloon Karel and Kloon Sjaan -
two humans, and a map whose default spawn stands inside
the living room), the real Axon, TWO real Brains
processes, and tests/mockcortex.py scripting the replies
(the promise sentence, the chatter sentences that address
the other clone by name, the slow in-flight reply).

Checks (the step's contract):
  (0) the C unit test of the floor module passes
      (tests/test_floor.c: addressing, floor, gate order,
      chatter bounds, budget, timeout);
  (1) floor: while Henk's typed turn is open, Karel does
      not answer Bep; when Henk's endstream lands, his
      own unaddressed text is listened to (not answered)
      and Bep - who addressed Karel - gets the answer;
  (2) group: an A<->B exchange naming each other gets no
      clone reply (both turns listened to), and a
      nameless text from the current partner is answered;
  (3) chatter: Henk's introduction seeds a bounded
      exchange - seed + four chatter turns, alternating,
      then quiet at the exchange bound; each clone meters
      only its own replies (log lines and the API's
      per-clone llm rows agree);
  (4) chatter budget: with Sjaan's hourly budget at 1,
      the exchange stops at her budget, logged as such;
  (5) different rooms: after map v2 moves the spawn to
      the kitchen (door open), a restarted Sjaan hears
      the seed through the door but her gate refuses it
      (room) - no exchange;
  (6) promise: a reply holding "Ik beloof ..." is
      recorded as a promise goal (the review's own
      material shows it marked [promise]); when the
      promised act is confirmed ("Het is gelukt."), the
      conversation-end review marks the promise kept;
  (7) the decide gate at zero balance mid-group: the
      in-flight slow turn finishes, the balance cache
      lands on zero, the next addressed turn gets the
      one graceful line, the turn after that gets
      silence - and none of the wind-down is metered;
  (8) the recording indicator: Karel's log states it was
      sent after the welcome, and Axon's own behaviour
      (accepts and ignores) is the documented boundary -
      no participant receives one.

Presence choreography: a joiner never learns who was
already present (the built Axon sends presence only to
the others), so the two clones are started in an order
with one restart - Karel, Sjaan, Karel again - after
which each has seen the other's join and knows its type.

    python3 tests/test_brains_step4.py [brains-binary] [axon-binary]

Defaults: ../build/brains and ~/workspace/axon/build/axon.
Needs MariaDB locally with root socket access and the
built Yvonta API at ~/workspace/yvonta-api/build/yvontaapi.
Prints one PASS/FAIL line per check; exit code 0 only if
all pass. Standard library only.
"""
import importlib.util
import json
import os
import re
import signal
import struct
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

API_PORT = 18103
AXON_PORT = 18104
MOCK_PORT = 18105
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES
SLOW_FIRST = llm.SLOW_FIRST
SLOW_SECOND = llm.SLOW_SECOND

SEED = ("Sjaan, dit is Henk, een vriend van mij, en Henk, dit is "
        "Sjaan, zij woont hier ook.")
SEED_SJAAN = ("Karel, dit is Henk, een vriend van mij, hij logeert "
              "hier vanavond.")
SJAAN_ANS = "Karel, de tuin doet het goed en de rozen bloeien mooi."
KAREL_ANS = "Sjaan, de tuin doet het goed en de perenboom krijgt al knoppen."
PROMISE_REPLY = ["Natuurlijk, dat doe ik graag.",
                 "Ik beloof dat ik de plant water geef."]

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


def clone_chats_ordered(human, parts):
    """All clone chat texts a human received, in arrival
    order, as (participant, text) - the room's ear."""
    out = []
    for typ, payload in human.messages:
        if typ == CHAT and len(payload) > 8:
            part, _seq = struct.unpack_from("<II", payload, 0)
            if part in parts:
                out.append((part, payload[8:].decode(errors="replace")))
    return out


def main():
    tmp = tempfile.mkdtemp(prefix="brainsstep4-")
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
        # --- (0) the floor module's unit test -------------
        unitbin = os.path.join(tmp, "test_floor")
        build = subprocess.run(
            ["cc", "-std=c11", "-Wall", "-Wextra", "-Isrc",
             os.path.join(HERE, "test_floor.c"),
             "src/floor.c", "src/log.c", "src/commons.c",
             "src/linkedlist.c", "-o", unitbin],
            cwd=os.path.join(HERE, ".."), capture_output=True, text=True)
        if build.returncode != 0:
            report("(0) floor unit test builds", False, build.stderr[-600:])
            return 1
        unit = subprocess.run([unitbin], capture_output=True, text=True)
        lastline = unit.stdout.strip().splitlines()[-1] if unit.stdout else ""
        report("(0) floor unit test: addressing, floor, gate order, "
               "chatter bounds, budget, timeout",
               unit.returncode == 0 and "0 failed" in lastline, lastline)

        # --- fixtures: real API on real MariaDB -----------
        prep = subprocess.run(
            [sys.executable, os.path.join(HERE, "step4fixtures.py"),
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
            [sys.executable, os.path.join(HERE, "step4fixtures.py"),
             "fixtures", tmp, str(API_PORT)], capture_output=True, text=True)
        if fx.returncode != 0:
            report("setup: fixtures built", False, fx.stdout + fx.stderr)
            return 1
        with open(os.path.join(tmp, "fixtures.json")) as f:
            fixtures = json.load(f)
        karel_fx, sjaan_fx = fixtures["karel"], fixtures["sjaan"]
        henk_fx, bep_fx = fixtures["henk"], fixtures["bep"]
        apikey = fixtures["apikey"]
        report("setup: real api + fixtures (one maintainer, two clones, "
               "two humans, living-room spawn)",
               True, f"world={fixtures['worldid']} "
                     f"karel={karel_fx['cloneid']} sjaan={sjaan_fx['cloneid']}")

        # --- mock Cortex + real Axon (text-only) ----------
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
        thinkoff = ["thinkbudgetperhour=0", "thinkmaxperconversation=0",
                    "consolidationbudgetpernight=0"]
        thinkon = ["thinktickseconds=1", "thinkidleseconds=3600",
                   "thinkbudgetperhour=20000", "thinkmaxperconversation=4000",
                   "consolidationbudgetpernight=0"]

        def brains_conf(entry, persona, extra):
            return [f"axonurl={AXON_URL}", f"apikey={apikey}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}",
                    f"cortexbaseurl={MOCK_URL}", f"cortexapikey={MOCK_KEY}",
                    "llmmodel=gemma2:2b", f"persona={persona}"] + memconf + extra

        karel_conf = brains_conf(karel_fx, "Je bent Kloon Karel, een "
                                           "vriendelijke kloon.", thinkoff)
        sjaan_conf = brains_conf(sjaan_fx, "Je bent Kloon Sjaan, een "
                                           "vriendelijke kloon.", thinkoff)

        # ============ phase 1: floor and group ============
        mariadb(f"DROP DATABASE IF EXISTS clone{karel_fx['cloneid']}")
        karel, klog = start_brains("karel1", karel_conf)
        live = wait_log(klog, "step 3 live")
        karelpart = welcome_participant(klog)
        henk = join_human(apikey, henk_fx["humantoken"])
        bep = join_human(apikey, bep_fx["humantoken"])
        report("(setup) karel live in the living room, henk and bep present",
               live and karelpart is not None
               and henk.participant is not None and bep.participant is not None)

        # (8) the recording indicator's wire truth
        logtext = read_file(klog)
        report("(8) recording indicator sent after the welcome (axon "
               "accepts and ignores it; nobody receives one)",
               "recording indicator sent" in logtext
               and "the built axon accepts and ignores it" in logtext)

        # (1) Henk's turn stays open; Bep addresses Karel
        henk.messages.clear()
        bep.messages.clear()
        henk.send(CHAT, "Ik vertel nog even door over mijn weekend".encode())
        bep.send(CHAT, "Karel, wat vind jij van het weer".encode())
        bep.send(ENDSTREAM, b"")
        waited = wait_log(klog, "waits: another participant holds the floor",
                          timeout=15)
        # henk keeps telling (a fresh partial, still no
        # endstream): his turn stays genuinely open, so it
        # cannot settle as final while bep waits. The
        # check runs one second after the partial - inside
        # the settle window (1.5 s), so a clone that had
        # NOT waited would already have answered, and a
        # waiting one still holds.
        henk.send(CHAT, "en toen gingen we naar het strand".encode())
        time.sleep(1.0)
        nochats = (henk.clone_chats(karelpart) == []
                   and bep.clone_chats(karelpart) == [])
        report("(1a) floor: while henk's turn is open, karel does not "
               "answer bep (the reply waits, nothing is sent)",
               waited and nochats,
               f"waited={waited} chats henk={henk.clone_chats(karelpart)} "
               f"bep={bep.clone_chats(karelpart)}")
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = bep.clone_chats(karelpart)
            if len(chats) >= 3 and bep.clone_endstream(karelpart):
                break
            bep.poll(0.2)
        # henk's own turn is taken (and listened to) on the
        # ticks right after bep's answer lands
        wait_log(klog, f"listened to participant {henk.participant} "
                       f"without answering", timeout=10)
        logtext = read_file(klog)
        report("(1b) floor frees: henk's own text is listened to, and bep "
               "(who addressed karel) gets the answer",
               chats == SENTENCES
               and f"listened to participant {henk.participant} without "
                   f"answering (notaddressed)" in logtext
               and f"replied to participant {bep.participant}:" in logtext,
               f"chats={chats}")

        # (2) the A<->B exchange, then the partner rule
        henk.messages.clear()
        bep.messages.clear()
        logmark = len(read_file(klog))
        henk.send(CHAT, "Bep, heb jij de sleutel van de schuur".encode())
        henk.send(ENDSTREAM, b"")
        time.sleep(2.5)
        bep.send(CHAT, "Henk, ja die heb ik hier".encode())
        bep.send(ENDSTREAM, b"")
        time.sleep(3.0)
        nochats = (henk.clone_chats(karelpart) == []
                   and bep.clone_chats(karelpart) == [])
        listened = read_file(klog)[logmark:].count("listened to participant")
        report("(2a) group: an exchange between henk and bep that names "
               "each other gets no clone reply (both turns listened to)",
               nochats and listened == 2,
               f"nochats={nochats} listened={listened}")
        bep.messages.clear()
        bep.send(CHAT, "En wat vind je daarvan".encode())
        bep.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = bep.clone_chats(karelpart)
            if len(chats) >= 3 and bep.clone_endstream(karelpart):
                break
            bep.poll(0.2)
        report("(2b) group: a nameless text from the current partner "
               "(bep) is answered", chats == SENTENCES, f"chats={chats}")
        code = stop_brains(karel)
        report("phase 1: karel exits clean on sigterm", code == 0,
               f"exit={code}")
        henk.close()
        bep.close()

        # ============ phase 2: clone-to-clone =============
        # presence on the built axon reaches only the
        # participants already present, so the clone that
        # must know the other's type starts FIRST: sjaan
        # sees karel join and runs the chatter gate on her
        # side; karel answers her texts under the human
        # rules (name addressing, floor, balance), which
        # is the designed degradation, and her bound still
        # ends the exchange. The balance is topped up per
        # phase: two brains reporting at once can hit the
        # api's concurrent-debit race (found by this
        # suite; the api's balance can drop to zero
        # mid-phase), and no phase may start on an
        # accidental zero.
        api_sql("UPDATE users SET balancecredits = 1000 "
                "WHERE type = 'maintainer'")
        mariadb(f"DROP DATABASE IF EXISTS clone{sjaan_fx['cloneid']}")
        sjaan, slog = start_brains("sjaan2", sjaan_conf)
        wait_log(slog, "step 3 live")
        karel, klog = start_brains("karel2", karel_conf)
        wait_log(klog, "step 3 live")
        karelpart = welcome_participant(klog)
        sjaanpart = welcome_participant(slog)
        henk = join_human(apikey, henk_fx["humantoken"])
        report("(setup) two brains in one room (sjaan first: she sees "
               "karel join and knows his type; karel answers her under "
               "the human rules)",
               karelpart is not None and sjaanpart is not None)

        henk.messages.clear()
        henk.send(CHAT, "Karel, stel Sjaan eens aan me voor.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 25
        seen = []
        while time.time() < deadline:
            seen = clone_chats_ordered(henk, {karelpart, sjaanpart})
            if len(seen) >= 5:
                break
            henk.poll(0.2)
        time.sleep(5.0)
        seen = clone_chats_ordered(henk, {karelpart, sjaanpart})
        expected = [(karelpart, SEED), (sjaanpart, SJAAN_ANS),
                    (karelpart, KAREL_ANS), (sjaanpart, SJAAN_ANS),
                    (karelpart, KAREL_ANS)]
        klogtext = read_file(klog)
        slogtext = read_file(slog)
        report("(3a) chatter: the introduction seeds a bounded exchange "
               "(seed + 4 turns alternating), then quiet at the bound",
               seen == expected
               and f"listened to participant {karelpart} without answering "
                   f"(exchangebound)" in slogtext,
               f"seen={seen}")
        k_metered = len(re.findall(
            r"metered reply to participant \d+: 18 llm units", klogtext))
        s_metered = len(re.findall(
            r"metered reply to participant \d+: 18 llm units", slogtext))
        k_rows = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE stage = 'llm' AND "
            f"cloneid = {karel_fx['cloneid']}"))
        s_rows = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE stage = 'llm' AND "
            f"cloneid = {sjaan_fx['cloneid']}"))
        report("(3b) chatter metering: each clone meters only its own "
               "replies (this phase: karel seed + two chatter = 3 in his "
               "log, sjaan two chatter = 2; api rows: karel 5 with phase "
               "1's two, sjaan 2)",
               k_metered == 3 and s_metered == 2
               and k_rows == "5" and s_rows == "2",
               f"karel log={k_metered} rows={k_rows}; sjaan log={s_metered} "
               f"rows={s_rows}")

        # (4) the budget: sjaan restarts with an hourly budget of 1
        stop_brains(sjaan)
        sjaan, slog = start_brains(
            "sjaan2b", brains_conf(sjaan_fx, "Je bent Kloon Sjaan, een "
                                             "vriendelijke kloon.",
                                   thinkoff + ["chatterbudgetperhour=1",
                                               "chattercooldownseconds=5"]))
        wait_log(slog, "step 3 live")
        stop_brains(karel)
        karel, klog = start_brains("karel2c", karel_conf)
        wait_log(klog, "step 3 live")
        karelpart = welcome_participant(klog)
        sjaanpart = welcome_participant(slog)
        henk.messages.clear()
        henk.send(CHAT, "Karel, stel Sjaan eens aan me voor.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 20
        seen = []
        while time.time() < deadline:
            seen = clone_chats_ordered(henk, {karelpart, sjaanpart})
            if len(seen) >= 3:
                break
            henk.poll(0.2)
        time.sleep(5.0)
        seen = clone_chats_ordered(henk, {karelpart, sjaanpart})
        slogtext = read_file(slog)
        report("(4) chatter budget: with sjaan's budget at 1 the exchange "
               "stops at her budget (seed + her one answer + karel's reply "
               "to it), logged as budget",
               seen == [(karelpart, SEED), (sjaanpart, SJAAN_ANS),
                        (karelpart, KAREL_ANS)]
               and "(budget)" in slogtext,
               f"seen={seen}")

        # (5) different rooms: map v2 moves the default
        # spawn into the kitchen. Karel (started under v1)
        # stays in the living room and sees sjaan rejoin,
        # so he knows her type; she respawns in the
        # kitchen. Henk asks SJAAN for the introduction:
        # her reply (naming karel first) reaches karel
        # through the open door, and HIS chatter gate
        # refuses it - different rooms.
        pub = subprocess.run(
            [sys.executable, os.path.join(HERE, "step4fixtures.py"),
             "map2", tmp], capture_output=True, text=True)
        stop_brains(sjaan)
        sjaan, slog = start_brains("sjaan2c", sjaan_conf)
        wait_log(slog, "step 3 live")
        sjaanpart = welcome_participant(slog)
        slogtext = read_file(slog)
        henk.messages.clear()
        henk.send(CHAT, "Sjaan, stel Karel eens aan me voor.".encode())
        henk.send(ENDSTREAM, b"")
        time.sleep(6.0)
        seen = clone_chats_ordered(henk, {karelpart, sjaanpart})
        klogtext = read_file(klog)
        report("(5) different rooms: sjaan respawned in the kitchen "
               "(map v2) and answered henk; karel heard her text "
               "through the open door and his gate refused it (room) "
               "- no exchange",
               pub.returncode == 0 and "spawn (5.0, 0.0, 0.0)" in slogtext
               and seen == [(sjaanpart, SEED_SJAAN)]
               and f"listened to participant {sjaanpart} without answering "
                   f"(room)" in klogtext,
               f"seen={seen} spawnlog={'spawn (5.0' in slogtext}")
        code = stop_brains(karel)
        code2 = stop_brains(sjaan)
        report("phase 2: both brains exit clean on sigterm",
               code == 0 and code2 == 0, f"exit={code}/{code2}")
        henk.close()

        # ============ phase 3: the promise ================
        api_sql("UPDATE users SET balancecredits = 1000 "
                "WHERE type = 'maintainer'")
        karel, klog = start_brains(
            "karel3", brains_conf(karel_fx, "Je bent Kloon Karel, een "
                                            "vriendelijke kloon.", thinkon))
        wait_log(klog, "step 3 live")
        karelpart = welcome_participant(klog)
        henk = join_human(apikey, henk_fx["humantoken"])
        henk.messages.clear()
        henk.send(CHAT, "Karel, doe me een belofte over de plant.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(karelpart)
            if len(chats) >= 2 and henk.clone_endstream(karelpart):
                break
            henk.poll(0.2)
        recorded = wait_log(klog, "now stands as promise goal", timeout=20)
        goals = scalar(mariadb(
            f"SELECT COUNT(*) FROM clone{karel_fx['cloneid']}.goals"))
        report("(6a) promise: the reply held the promise, and the think "
               "loop recorded it as a promise goal (one goals row)",
               chats == PROMISE_REPLY and recorded and goals == "1",
               f"chats={chats} recorded={recorded} goals={goals}")
        henk.messages.clear()
        henk.send(CHAT, "Het is gelukt.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(karelpart)
            if len(chats) >= 3 and henk.clone_endstream(karelpart):
                break
            henk.poll(0.2)
        # collect the mock's dump of any review-step call
        # while the conversation-end review runs
        review_material = ""
        henk.close()
        deadline = time.time() + 40
        kept = False
        while time.time() < deadline:
            try:
                with open(dump) as f:
                    call = json.load(f)
                system = " ".join(m.get("content") or "" for m in
                                  call.get("messages") or []
                                  if m.get("role") == "system")
                if "review step" in system:
                    review_material = json.dumps(call)
            except (OSError, ValueError):
                pass
            if "was kept" in read_file(klog):
                kept = True
                break
            time.sleep(0.3)
        logtext = read_file(klog)
        report("(6b) promise kept: the review's material showed the goal "
               "marked [promise], and the review marked it kept",
               kept and "[promise," in review_material
               and "Ik beloof dat ik de plant water geef." in review_material
               and "was kept" in logtext,
               f"kept={kept} materialmarked={'[promise,' in review_material}")
        code = stop_brains(karel)
        report("phase 3: karel exits clean on sigterm", code == 0,
               f"exit={code}")

        # ============ phase 4: the gate at zero ===========
        api_sql(f"UPDATE users SET balancecredits = 1000 WHERE id = "
                f"{fixtures['maintainerid']}")
        karel, klog = start_brains("karel4", karel_conf)
        wait_log(klog, "step 3 live")
        karelpart = welcome_participant(klog)
        henk = join_human(apikey, henk_fx["humantoken"])
        bep = join_human(apikey, bep_fx["humantoken"])
        henk.messages.clear()
        henk.send(CHAT, "Karel, vertel het traag.".encode())
        henk.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        first = []
        while time.time() < deadline:
            first = henk.clone_chats(karelpart)
            if first:
                break
            henk.poll(0.2)
        api_sql(f"UPDATE users SET balancecredits = 0 WHERE id = "
                f"{fixtures['maintainerid']}")
        deadline = time.time() + 20
        chats = []
        while time.time() < deadline:
            chats = henk.clone_chats(karelpart)
            if len(chats) >= 2 and henk.clone_endstream(karelpart):
                break
            henk.poll(0.2)
        report("(7a) decide gate: the in-flight slow turn finishes after "
               "the balance hits zero (both sentences + endstream)",
               first == [SLOW_FIRST] and chats == [SLOW_FIRST, SLOW_SECOND],
               f"first={first} chats={chats}")
        rows_before = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE stage = 'llm' AND "
            f"cloneid = {karel_fx['cloneid']}"))
        zeroed = wait_log(klog, "api balance is now 0 credits", timeout=100)
        bep.messages.clear()
        bep.send(CHAT, "Karel, vertel nog eens iets.".encode())
        bep.send(ENDSTREAM, b"")
        deadline = time.time() + 15
        gchats = []
        while time.time() < deadline:
            gchats = bep.clone_chats(karelpart)
            if gchats and bep.clone_endstream(karelpart):
                break
            bep.poll(0.2)
        henk.messages.clear()
        henk.send(CHAT, "Karel, en nu weer iets.".encode())
        henk.send(ENDSTREAM, b"")
        time.sleep(4.0)
        quiet = henk.clone_chats(karelpart) == []
        logtext = read_file(klog)
        rows_after = scalar(api_sql(
            f"SELECT COUNT(*) FROM usagereports WHERE stage = 'llm' AND "
            f"cloneid = {karel_fx['cloneid']}"))
        report("(7b) decide gate: at zero, one graceful line to bep, then "
               "quiet for henk - and the wind-down meters nothing",
               zeroed and gchats == [GRACE] and quiet
               and f"graceful line delivered to participant "
                   f"{bep.participant}" in logtext
               and "the balance is zero and the clone is quiet" in logtext
               and rows_after == rows_before,
               f"zeroed={zeroed} grace={gchats} quiet={quiet} "
               f"rows {rows_before}->{rows_after}")
        code = stop_brains(karel)
        report("phase 4: karel exits clean on sigterm", code == 0,
               f"exit={code}")
        henk.close()
        bep.close()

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
            for tag in ("karel", "sjaan"):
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
