#!/usr/bin/env python3
"""Brains v2 layer-3 integration tests: hybrid retrieval.

Runs the full real stack of the step-3 suite (real Yvonta
API on real MariaDB, real Axon, real Brains) with the mock
Cortex extended by /api/embed: deterministic
bag-of-content-words vectors of 768 dimensions in Ollama's
embed shape, API-Key enforced, unknown model = 404, and
every embed request's inputs dumped (argv[3]) so the suite
can recompute the token counts the metering must report.

Checks (the layer's contract):
  (1) a distinctive conversation (a Sunday visit to a
      father, coffee at the pear tree) is stored at the
      visitor's departure as ONE experience: payload
      ciphertext (the visit's words are NOT in the raw
      bytes), one embeddings row, blind-index tokens;
  (2) in a later conversation (after a restart, with the
      visit's first turn out of the 10-turn history window)
      an unrelated cue recalls nothing, and a related cue
      recalls the experience - proven in the recall log's
      scores, as the layer always logged them. Since
      section 5A the recalled text itself no longer
      enters the conversation prompt (retrieval's
      customer is the thinker now), and the check asserts
      its absence there too;
  (3) emotion match matters: two experiences with similar
      text but different emotion snapshots (a friendly
      visit vs a barged-into one), and in a later
      conversation whose live feeling matches the first
      snapshot, the first ranks first in the recall log's
      order and its emotion component is 1.00 against the
      other's lower value (the states between the visits
      are reset
      through the state table as fixture surgery, so each
      snapshot is driven purely by that visit's appraisals);
  (4) every embedding call lands at the API exactly once
      as a usagereports row with stage=embedding and units
      equal to the mock's prompt_eval_count for that call
      (the multiset of reported units equals the multiset
      of the mock's embed-input token counts);
  (5) with the embedding model unknown to Cortex (404),
      conversation still works, the experience is stored
      vectorless, a later keyword cue still recalls it
      (vector component 0.00), and no embedding report is
      produced.

    python3 tests/test_brains_retrieval.py [brains-binary] [axon-binary]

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

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

spec = importlib.util.spec_from_file_location(
    "llmsuite", os.path.join(HERE, "test_brains_llm.py"))
llm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(llm)
Human = llm.Human
FRAME = llm.FRAME
CHAT, ENDSTREAM, WELCOME, PCM = llm.CHAT, llm.ENDSTREAM, llm.WELCOME, llm.PCM

BRAINS = os.path.abspath(sys.argv[1] if len(sys.argv) > 1
                         else os.path.join(HERE, "..", "build", "brains"))
AXON = os.path.abspath(sys.argv[2] if len(sys.argv) > 2
                       else os.path.expanduser("~/workspace/axon/build/axon"))
API = os.path.expanduser("~/workspace/yvonta-api/build/yvontaapi")

API_PORT = 18293
AXON_PORT = 18294
MOCK_PORT = 18295
AXON_B_PORT = 18296
AXON_URL = f"ws://127.0.0.1:{AXON_PORT}"
AXON_B_URL = f"ws://127.0.0.1:{AXON_B_PORT}"
MOCK_URL = f"http://127.0.0.1:{MOCK_PORT}"
MOCK_KEY = llm.MOCK_KEY

CANNED = "Hallo! Ik ben Karel, maar ik kan nog niet echt praten."
FALLBACK = "Sorry, ik kan nu even niet antwoorden."
GRACE = "Het spijt me, mijn credits zijn op."
SENTENCES = llm.SENTENCES
SLOW_FIRST = "Eerste trage zin."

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


def system_message(dump):
    try:
        call = json.loads(read_file(dump))
    except Exception:
        return ""
    for message in call.get("messages") or []:
        if message.get("role") == "system":
            return message.get("content") or ""
    return ""


def embed_dump_counts(path):
    """The mock's embed-input token counts, one per embedded
    text, sorted - the multiset the API's embedding reports
    must equal exactly."""
    counts = []
    for line in read_file(path).splitlines():
        if not line.strip():
            continue
        entry = json.loads(line)
        for text in entry["inputs"]:
            counts.append(len(text.split()))
    return sorted(counts)


def api_embedding_units(cloneid):
    rows = api_sql(
        f"SELECT units FROM usagereports WHERE cloneid = {cloneid} "
        f"AND stage = 'embedding' ORDER BY id")
    return sorted(int(x) for x in rows.split())


def main():
    tmp = tempfile.mkdtemp(prefix="brainsretrieval-")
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
        cid = rijk["cloneid"]
        report("setup: real api + fixtures", True, f"clone rijk={cid}")

        # --- mock Cortex (chat + embed) and two Axons ---------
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
            report("setup: axon (text) up", False,
                   read_file(os.path.join(tmp, "axon.log")))
            return 1
        axonbconf = os.path.join(tmp, "axon-b.conf")
        with open(axonbconf, "w") as f:
            f.write(f"port={AXON_B_PORT}\n")
            f.write(f"apibaseurl=http://127.0.0.1:{API_PORT}\n")
            f.write(f"cortexbaseurl={MOCK_URL}\n")
            f.write(f"cortexapikey={MOCK_KEY}\n")
        spawn([AXON, "--config", axonbconf], os.path.join(tmp, "axon-b.log"))
        if not wait_port(AXON_B_PORT):
            report("setup: axon (speech) up", False,
                   read_file(os.path.join(tmp, "axon-b.log")))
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

        def brains_conf(entry, axon_url, extra):
            return [f"axonurl={axon_url}", f"apikey={entry['apikey']}",
                    f"userid={entry['clonetoken']}", f"replytext={CANNED}",
                    f"fallbacktext={FALLBACK}", f"graceline={GRACE}"] \
                + memconf + extra

        obs = join_human(AXON_URL, rijk["apikey"], rijk["beptoken"])
        obs2 = join_human(AXON_B_URL, rijk["apikey"], rijk["beptoken"])

        # ============ phase 1: the visit becomes an experience
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        brains, log1 = start_brains(
            "een", brains_conf(rijk, AXON_URL, llmconf))
        live = wait_log(log1, "step 3 live")
        clonepart = welcome_participant(log1)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        report("(setup) phase 1: brains live, human walks up",
               live and arrived and clonepart is not None)

        # the distinctive exchange - its marker word
        # (perenboom) appears in this first turn only, so the
        # later phases can tell a recall apart from the
        # 10-turn history window
        chats = converse(henk, clonepart,
                         "Ik kom zondag bij mijn vader op bezoek, "
                         "we drinken koffie bij de perenboom.")
        ok = chats == SENTENCES
        # six neutral exchanges push the first turn out of
        # the history window (7 exchanges = 14 turns > 10)
        for text in [
                "Hoe laat begint de markt in het dorp?",
                "De trein naar Utrecht vertrekt vanaf spoor vijf.",
                "Mijn fiets heeft een lekke band sinds gisteren.",
                "Het regent al de hele ochtend pijpenstelen.",
                "De bakker op de hoek verkoopt lekkere broodjes.",
                "Morgen ga ik een nieuwe jas kopen in de stad."]:
            ok = converse(henk, clonepart, text) == SENTENCES and ok
        report("(setup) phase 1: seven exchanges answered by the LLM", ok)

        henk.close()
        stored = wait_log(log1, "stored as experience")
        logtext = read_file(log1)
        report("(1a) the departure stores the visit as experience 1, "
               "snapshot anticipation (seven addressed turns)",
               stored and "stored as experience 1 (emotion anticipation/" in logtext,
               "" if stored else logtext[-600:])
        report("(1b) the write-time embedding landed (768 dimensions)",
               "experience 1 embedded (768 dimensions, model nomic-embed-text)"
               in logtext)

        exps = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.experiences"))
        payload = mariadb(f"SELECT payload FROM clone{cid}.experiences "
                          f"ORDER BY id LIMIT 1", raw=True)
        embs = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.embeddings"))
        dim = scalar(mariadb(f"SELECT dimension FROM clone{cid}.embeddings "
                             f"ORDER BY id LIMIT 1"))
        toks = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.memorytokens "
                              f"WHERE recordtype = 'experience'"))
        report("(1) one experience, ciphertext payload, one embedding row "
               "(dim 768), blind-index tokens written",
               exps == "1" and b"perenboom" not in payload
               and b"vader" not in payload and len(payload) > 60
               and embs == "1" and dim == "768" and int(toks or 0) >= 8,
               f"experiences={exps} payloadbytes={len(payload)} embeddings={embs} "
               f"dim={dim} tokens={toks}")

        # the outbox drains, then every embed call of the
        # phase (7 recall queries + 1 visit embedding) must
        # be at the API exactly once, stage=embedding, units
        # equal to the mock's counts
        drained = False
        deadline = time.time() + 20
        while time.time() < deadline:
            if scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.outbox")) == "0":
                drained = True
                break
            time.sleep(0.5)
        dumpcounts = embed_dump_counts(embeddump)
        apiunits = api_embedding_units(cid)
        report("(4a) embedding metering: 8 embed calls, each exactly once at "
               "the api as stage=embedding with the mock's token units",
               drained and dumpcounts == apiunits and len(apiunits) == 8,
               f"dump={dumpcounts} api={apiunits} drained={drained}")
        code = stop_brains(brains)
        report("phase 1: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ phase 2: restart; unrelated vs related cue
        brains, log2 = start_brains(
            "twee", brains_conf(rijk, AXON_URL, llmconf))
        live = wait_log(log2, "step 3 live")
        clonepart = welcome_participant(log2)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        report("(setup) phase 2: brains restarted, human walks up",
               live and arrived and clonepart is not None)

        chats = converse(henk, clonepart, "Wat is de hoofdstad van Frankrijk?")
        prompt = read_file(dump)
        logtext = read_file(log2)
        report("(2a) an unrelated cue recalls nothing (no recall block, "
               "the marker word nowhere in the prompt)",
               chats == SENTENCES and "recall: 0 memories surfaced" in logtext
               and "Things I remember" not in prompt
               and "perenboom" not in prompt,
               f"chats={chats}")

        chats = converse(henk, clonepart,
                         "Vertel nog eens over die zondag bij je vader.")
        prompt = read_file(dump)
        system = system_message(dump)
        logtext = read_file(log2)
        m = re.search(r"recall: experience 1 score ([\d.]+) \(vector ([\d.]+), "
                      r"emotion ([\d.]+), keyword ([\d.]+)", logtext)
        report("(2) a related cue recalls the Sunday visit (the log "
               "scores it, with its five components) - and since "
               "section 5A the raw recall no longer stands in the "
               "conversation prompt: no recall block, no marker "
               "word, retrieval's customer is the thinker now",
               chats == SENTENCES and "recall: 1 memory surfaced" in logtext
               and "Things I remember that may matter now:" not in system
               and "(my own life, lived," not in system
               and "perenboom" not in system and m is not None,
               f"score={m.group(1) if m else '?'} vector={m.group(2) if m else '?'} "
               f"keyword={m.group(4) if m else '?'}")
        dumpcounts = embed_dump_counts(embeddump)
        apiunits = api_embedding_units(cid)
        report("(4b) after two more query embeddings the api multiset still "
               "equals the mock's exactly (10 calls, none lost, none doubled)",
               dumpcounts == apiunits and len(apiunits) == 10,
               f"dump={len(dumpcounts)} api={len(apiunits)}")
        henk.close()
        code = stop_brains(brains)
        report("phase 2: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ phase 3: emotion match decides the ranking
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")

        def reset_state():
            # fixture surgery between the visits: each
            # visit's snapshot must be driven by that visit's
            # own appraisals alone
            mariadb(f"DELETE FROM clone{cid}.state WHERE statekey IN "
                    f"('emotionstate','mood','bodystate')")

        # visit 1: friendly, on the topic; appeltaart only
        # in the first exchange
        brains, log3 = start_brains(
            "drie", brains_conf(rijk, AXON_URL, llmconf))
        live = wait_log(log3, "step 3 live")
        clonepart = welcome_participant(log3)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        ok = live and arrived
        for text in [
                "Die zondag bij mijn vader was fijn, we dronken koffie "
                "en aten appeltaart in de tuin.",
                "Mijn vader vertelde honderduit over vroeger en de tuin.",
                "De koffie smaakte heerlijk, net als altijd bij hem.",
                "We zaten de hele middag buiten in de zon.",
                "Volgende zondag ga ik weer naar mijn vader toe."]:
            ok = converse(henk, clonepart, text) == SENTENCES and ok
        henk.close()
        stored = wait_log(log3, "stored as experience")
        logtext = read_file(log3)
        report("(3a) the friendly visit is stored with an anticipation "
               "snapshot", stored
               and "stored as experience 1 (emotion anticipation/" in logtext
               and ok, "" if stored else logtext[-600:])
        code = stop_brains(brains)
        reset_state()
        time.sleep(0.5)

        # visit 2: the same topic, but the clone is barged
        # into mid-reply - the startle appraisal drives the
        # snapshot to surprise
        brains, log4 = start_brains(
            "vier", brains_conf(rijk, AXON_B_URL, llmconf))
        live = wait_log(log4, "step 3 live")
        clonepart = welcome_participant(log4)
        henk = join_human(AXON_B_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs2)
        henk.messages.clear()
        henk.send(CHAT, ("Vertel het traag over de zondag bij mijn vader, "
                         "de koffie en de pruimentaart.").encode())
        henk.send(ENDSTREAM, b"")
        first = henk.wait_for(
            CHAT, timeout=20,
            pred=lambda p: len(p) > 8 and p[8:] == SLOW_FIRST.encode())
        barged = False
        if first is not None:
            henk.send(PCM, bytes(640))
            henk.send(ENDSTREAM, b"")
            deadline = time.time() + 3
            while time.time() < deadline:
                henk.poll(0.2)
            barged = "aborted" in read_file(log4)
        henk.close()
        stored = wait_log(log4, "stored as experience")
        logtext = read_file(log4)
        report("(3b) the barged-into visit is stored with a surprise "
               "snapshot (the barge-in appraisal)",
               live and arrived and barged and stored
               and "stored as experience 2 (emotion surprise/" in logtext,
               f"barged={barged} stored={stored} "
               f"{'' if stored else logtext[-600:]}")
        code = stop_brains(brains)
        reset_state()
        time.sleep(0.5)

        # visit 3: two friendly turns put the live feeling
        # back to attentiveness (anticipation); the topic
        # cue must now rank the friendly visit first
        brains, log5 = start_brains(
            "vijf", brains_conf(rijk, AXON_URL, llmconf))
        live = wait_log(log5, "step 3 live")
        clonepart = welcome_participant(log5)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        ok = live and arrived
        ok = converse(henk, clonepart, "Hallo Karel, daar ben ik weer.") \
            == SENTENCES and ok
        ok = converse(henk, clonepart, "Leuk je weer te zien vandaag.") \
            == SENTENCES and ok
        chats = converse(henk, clonepart,
                         "Denk eens terug aan die zondag bij mijn vader "
                         "met de koffie.")
        system = system_message(dump)
        lines = [ln for ln in read_file(log5).splitlines()
                 if "recall: experience" in ln]
        emo = []
        for ln in lines[-2:]:
            m = re.search(r"emotion ([\d.]+)", ln)
            emo.append(float(m.group(1)) if m else -1.0)
        report("(3) emotion match ranks: the anticipation experience "
               "precedes the surprise one in the recall log's order, "
               "its emotion component 1.00 against a lower one - and "
               "neither stands raw in the prompt (section 5A)",
               chats == SENTENCES and "appeltaart" not in system
               and "pruimentaart" not in system
               and len(emo) == 2 and emo[0] == 1.0 and emo[1] < 1.0,
               f"emotion components of the last two recall lines: {emo}")
        henk.close()
        code = stop_brains(brains)
        report("phase 3: brains exits clean on sigterm", code == 0, f"exit={code}")
        time.sleep(0.5)

        # ============ phase 4: the embedding service fails
        mariadb(f"DROP DATABASE IF EXISTS clone{cid}")
        emb_before = len(api_embedding_units(cid))
        brains, log6 = start_brains(
            "zes", brains_conf(rijk, AXON_URL,
                               llmconf + ["embedmodel=bestaat-niet"]))
        live = wait_log(log6, "step 3 live")
        clonepart = welcome_participant(log6)
        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        ok = live and arrived
        ok = converse(henk, clonepart,
                      "Er zaten twee kanaries op de vensterbank te fluiten.") \
            == SENTENCES and ok
        ok = converse(henk, clonepart,
                      "De kanaries zingen elke ochtend heel vrolijk.") \
            == SENTENCES and ok
        henk.close()
        stored = wait_log(log6, "stored without an embedding")
        exps = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.experiences"))
        embs = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.embeddings"))
        toks = scalar(mariadb(f"SELECT COUNT(*) FROM clone{cid}.memorytokens "
                              f"WHERE recordtype = 'experience'"))
        report("(5a) embed failing (unknown model): conversation works, "
               "the experience is stored vectorless, tokens written",
               ok and stored and exps == "1" and embs == "0"
               and int(toks or 0) >= 4,
               f"experiences={exps} embeddings={embs} tokens={toks}")
        time.sleep(0.5)

        henk = join_human(AXON_URL, rijk["apikey"], rijk["humantoken"])
        arrived = henk.move_to(-5.0, 4.0, tracker=obs)
        chats = converse(henk, clonepart, "Vertel eens over de kanaries.")
        system = system_message(dump)
        logtext = read_file(log6)
        m = re.search(r"recall: experience 1 score [\d.]+ \(vector 0\.00, "
                      r"emotion [\d.]+, keyword ([\d.]+)", logtext)
        emb_after = len(api_embedding_units(cid))
        report("(5) the vectorless experience is still recalled by keyword "
               "(vector component 0.00, proven in the recall log), no "
               "embedding report was made - and the recalled text does "
               "not enter the conversation prompt (section 5A)",
               arrived and chats == SENTENCES
               and "Things I remember that may matter now:" not in system
               and "vensterbank" not in system and m is not None
               and emb_after == emb_before,
               f"keyword={m.group(1) if m else '?'} emb {emb_before}->{emb_after}")
        henk.close()
        code = stop_brains(brains)
        report("phase 4: brains exits clean on sigterm", code == 0, f"exit={code}")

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
