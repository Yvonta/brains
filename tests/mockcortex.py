#!/usr/bin/env python3
"""Mock Cortex for Brains step-2 tests.

Implements the two Cortex surfaces the tests exercise:

  POST /api/chat                  (Brains' LLM route)
      Ollama chat with NDJSON streaming, API-Key enforced
      (401 on a wrong or missing key). The think loop's
      call shapes (v2 layer 4, plus layer 5's review and
      wish reflections, plus layer 7's consolidation and
      the review's trait verdicts) are routed on their
      system messages - a praise/criticism classification,
      a private-thought reflection with known marker
      sentences, the review step's directive answers, and
      the nightly consolidation's directive answers;
      see the routing below. Every other answer
      is fixed and tokenised awkwardly on purpose (tokens
      split mid-word), so the suite proves Brains' sentence
      splitter, not the mock's politeness:
        normal: "De mock geeft antwoord." / "Dit is de
                tweede zin!" / "En dit is zin drie?"
        slow (the last user text contains "traag"): a first
                sentence, a 6-second pause, a second
                sentence - the barge-in window.
        The narration suite's shapes are keyed on
        "toneel..." words in the last user text: replies
        in stage directions (a whole parenthesised reply,
        leading bracket or asterisk segments, a stage
        sentence between spoken ones, brackets inside a
        spoken sentence), for the reply guard's checks.
      The final (done) object carries Ollama's token counts
      (prompt_eval_count 11, eval_count 7), as the real
      Ollama does - step 3's metering units come from
      exactly those fields. When a dump path is given as
      argv[2], the last chat request body is written there
      as JSON, so a suite can assert what the prompt held.
  POST /api/embed                 (Brains' embedding route,
                                   v2 layer 3)
      Ollama's embed shape: {model, input} in (input a
      string or a list), {model, embeddings: [[...]],
      prompt_eval_count} out, API-Key enforced. Only the
      model "nomic-embed-text" exists here; any other model
      gets Ollama's 404, exactly as the real server answers
      an unknown model through Cortex. The vectors are
      deterministic bag-of-content-words vectors of 768
      dimensions: each distinct content word (the same
      normalisation Brains' blind index uses - lowercase,
      words of 3+ letters/digits, Dutch/English function
      words dropped) owns one dimension for the life of
      this process, so two texts score cosine > 0 exactly
      when they share content words and exactly 0 when they
      share none. prompt_eval_count is the whitespace-token
      count of the inputs. When a dump path is given as
      argv[3], every embed request's inputs are appended
      there as JSON lines, so a suite can recompute the
      counts the metering must report.
  POST /api/v1/tts/stream         (Axon's speech route)
      Returns 8 seconds of 16 kHz s16le silence, so Axon
      has a TTS utterance "playing" while the clone is
      still generating - what makes Axon send its barge-in
      signal when the human starts speaking.
  POST /v1/audio/transcriptions   (Axon's STT fallback)
      An empty transcript: the barge-in test's human "speech"
      is raw PCM noise and must not become a new turn.

Everything else (including Axon's WebSocket STT upgrade
attempt) gets a 404/501, which Axon answers with its
per-segment POST fallback - the same shape Dirk's real
setup showed before streaming worked there.

    python3 tests/mockcortex.py [port]     (default 18092)

Standard library only.
"""
import json
import re
import sys
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

APIKEY = "mockcortex-testkey-0123456789"
PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 18092
DUMP = sys.argv[2] if len(sys.argv) > 2 else None
EMBEDDUMP = sys.argv[3] if len(sys.argv) > 3 else None
PROMPT_TOKENS = 11
EVAL_TOKENS = 7

NORMAL_TOKENS = ["De mock geeft ant", "woord. Dit is de tweed",
                 "e zin! En dit", " is zin drie?"]
SLOW_FIRST = ["Eerste ", "trage ", "zin."]
# Real token streams carry the separating space in the next
# token (" Tweede"); without it the two sentences would be
# one unbreakable string for any sentence splitter.
SLOW_SECOND = [" Tweede ", "trage ", "zin."]
SLOW_PAUSE = 6.0


def ndjson(obj):
    return (json.dumps(obj) + "\n").encode()


# The embed double: a fixed 768-dimension space (the real
# nomic-embed-text size) where each distinct content word
# owns one dimension for the life of this process. The
# stopword list mirrors the one in Brains' memory module,
# so the mock's notion of a content word matches the blind
# index's.
EMBED_DIM = 768
EMBED_MODEL = "nomic-embed-text"
STOPWORDS = set("""the and for are but not you all any can had her was one
our out has have this that with they them then than what when your about
would there their will just over such into een het van dat die zijn maar
ook als bij nog wel zou dit deze tot uit waar hoe wie wat waarom toen veel
meer naar door onder tussen zonder tegen sinds tijdens mijn haar hun wij
jij zij ons hem daar hier ben bent heb heeft hebben wordt worden waren
welke eens even weer toch dus want omdat terwijl niet geen nou aan met
kan per""".split())
_worddims = {}


def content_words(text):
    words = []
    for word in re.findall(r"[a-z0-9]+", (text or "").lower()):
        if len(word) >= 3 and word not in STOPWORDS:
            words.append(word)
    return words


def embed_vector(text):
    vector = [0.0] * EMBED_DIM
    for word in content_words(text):
        if word not in _worddims:
            if len(_worddims) >= EMBED_DIM:
                continue
            _worddims[word] = len(_worddims)
        vector[_worddims[word]] += 1.0
    return vector


def consolidation_answer(material):
    """The mock consolidator's verdicts (v2 layer 7),
    computed from the consolidation call's own listing:
    lines "E<n> [origin/kind, date, about X, importance
    n] text" are the experiences being settled. Only
    lived lines teach facts here. The rules are
    deliberately mechanical, so the suite can predict
    every directive:

    - two or more lived lines holding "perenboom" yield
      one fact about the first such line's person:
      "Fact: De perenboom staat in de tuin van Henk. |
      About: Henk | Sources: E<a>, E<b>";
    - a lived line holding "thee" yields a preference:
      "Preference: Ik drink graag thee in de ochtend. |
      Sources: E<n>";
    - a lived line holding "woon" yields a self fact:
      "Selffact: Karel woont in het dorp aan de rivier. |
      Sources: E<n>";
    - every distinct person named as a lived line's
      "about" gets a person note: "Person: <name> |
      Seemed: Hij leek vriendelijk en op zijn gemak. |
      Pending: -";
    - a lived line holding "verraad" yields a betrayal
      of its person: "Betrayal: <name> | Sources: E<n>";
    - with at least one lived line, the day gets its
      narrative line, thinking of the first lived line's
      longest content word.
    Nothing lived -> "Nothing to settle."
    """
    lived = []
    for line in (material or "").splitlines():
        match = re.match(
            r"E(\d+) \[(\w+)/(\w+), [^,]*, about ([^,]*), "
            r"importance \d+\] (.*)", line)
        if match and match.group(2) == "lived":
            lived.append((int(match.group(1)),
                          match.group(4).strip(),
                          match.group(5)))
    if not lived:
        return "Nothing to settle."
    directives = []
    peren = [(n, about) for n, about, text in lived
             if "perenboom" in text.lower()]
    if len(peren) >= 2:
        directives.append(
            f"Fact: De perenboom staat in de tuin van Henk. | "
            f"About: {peren[0][1]} | Sources: E{peren[0][0]}, "
            f"E{peren[1][0]}")
    for number, _about, text in lived:
        if "thee" in text.lower():
            directives.append(
                f"Preference: Ik drink graag thee in de ochtend. | "
                f"Sources: E{number}")
            break
    for number, _about, text in lived:
        if "woon" in text.lower():
            directives.append(
                f"Selffact: Karel woont in het dorp aan de rivier. | "
                f"Sources: E{number}")
            break
    seen = []
    for _number, about, _text in lived:
        if about and about != "-" and about not in seen:
            seen.append(about)
            directives.append(
                f"Person: {about} | Seemed: Hij leek vriendelijk "
                f"en op zijn gemak. | Pending: -")
    for number, about, text in lived:
        if "verraad" in text.lower():
            directives.append(
                f"Betrayal: {about} | Sources: E{number}")
            break
    words = content_words(lived[0][2])
    salient = max(words, key=len) if words else "dit"
    directives.append(
        f"Narrative: Ik heb vandaag vooral aan {salient} gedacht.")
    return " ".join(directives)


def review_answer(material):
    """The mock reviewer's verdicts (v2 layer 5), computed
    from the review call's own listing: lines "T<n> [kind]
    text (proposal: ...)" are the thoughts under review,
    lines "G<n> [...] text" the active goals. The rules
    are deliberately mechanical, so the suite can predict
    every directive:

    - the first wish/frustration/insight thought whose
      "Goal:" proposal names an aim that is not already a
      goal becomes "Goal: From: T<n> | Importance: 70 |
      Horizon: soon" (plus "| About: Henk" when Henk is
      named in the wish);
    - any thought holding "blokkade" while a goal exists
      blocks the first goal: "Blocked: G<n> | note";
    - any thought holding "gelukt" completes the first
      goal: "Done: G<n>.";
    - any thought holding "belangrijker" raises the first
      goal's importance: "Importance: G<n> | 90.";
    - any thought holding "verband" yields an insight.
    Nothing applicable -> "Nothing to change."
    """
    thoughts = []
    goals = []
    for line in (material or "").splitlines():
        match = re.match(r"T(\d+) \[(\w+)\] (.*)", line)
        if match:
            text = match.group(3)
            proposal = ""
            propmatch = re.search(r"\(proposal: (.*)\)$", text)
            if propmatch:
                proposal = propmatch.group(1)
                text = text[:propmatch.start()].rstrip()
            thoughts.append((int(match.group(1)), match.group(2),
                             text, proposal))
            continue
        match = re.match(r"G(\d+) \[[^\]]*\] ([^(]*)", line)
        if match:
            goals.append((int(match.group(1)), match.group(2).strip()))
    directives = []
    goalaims = {text for _, text in goals}
    for number, kind, text, proposal in thoughts:
        if kind not in ("wish", "frustration", "insight"):
            continue
        aim = ""
        if proposal.lower().startswith("goal:"):
            aim = proposal[5:].strip()
        if aim and aim not in goalaims:
            directive = (f"Goal: From: T{number} | Importance: 70 "
                         f"| Horizon: soon")
            if "henk" in (proposal + " " + text).lower():
                directive += " | About: Henk"
            directives.append(directive)
            goalaims.add(aim)
    alltext = " ".join(text for _, _, text, _ in thoughts).lower()
    if goals:
        first = goals[0][0]
        if "blokkade" in alltext:
            directives.append(
                f"Blocked: G{first} | De weg naar de wensboom blijft "
                f"steeds versperd.")
        if "gelukt" in alltext:
            directives.append(f"Done: G{first}.")
        if "belangrijker" in alltext:
            directives.append(f"Importance: G{first} | 90.")
    if "verband" in alltext:
        directives.append(
            "Insight: De wensboom en de blokkade horen bij hetzelfde "
            "verhaal.")
    # V2 layer 7: thoughts holding "geduldig" propose the
    # trait "patient", citing every such thought - the
    # self module's three-days rule then disposes, and
    # the note holds the word too, so the plan thought a
    # refused proposal is stored as stays citable.
    geduldig = [number for number, _kind, text, _proposal in thoughts
                if "geduldig" in text.lower()]
    if geduldig:
        evidence = ", ".join(f"T{n}" for n in geduldig)
        directives.append(
            f"Trait: patient | Direction: up | Evidence: {evidence} "
            f"| Note: Ik merk dat ik geduldig blijf in gesprekken.")
    # V2 layer 8: a wish whose proposal is a biography
    # export is carried out by the review itself - the
    # clone's own path, and the only one there is
    # (decision 12).
    for number, kind, _text, proposal in thoughts:
        if kind == "wish" and proposal.lower().startswith("export:"):
            directives.append(f"Export: T{number}")
    if not directives:
        return "Nothing to change."
    return " ".join(directives)


def parse_answer(source):
    """The mock biography parser's answer (v2 layer 8),
    computed from the biography text in the parse call's
    user message. The rules are deliberately mechanical,
    so the suite can predict every record:

    - a line "YYYY: <text>" or "YYYY-YYYY: <text>" becomes
      "Event: <when> | Text: <text> | Certainty: stated |
      About: <name or ->", the About being a married or
      born name the line names;
    - a line holding "marries <Firstname Lastname>" also
      yields that person as a partner at heart closeness,
      significance 95; a line holding "daughter,
      <Firstname Lastname>," yields her as family,
      significance 90;
    - a line "Fact: <key> | <text>" becomes a Fact record
      with that key and text;
    - a silence of five years or more between two dated
      entries becomes a Gap record for the years between.
    Nothing recognised -> "Nothing to parse."
    """
    text = (source or "").split("\n\n", 1)[-1]
    records = []
    dated = []
    for line in text.splitlines():
        line = line.strip()
        match = re.match(r"(\d{4})(?:-(\d{4}))?:\s+(.+)", line)
        if match:
            start = int(match.group(1))
            end = int(match.group(2)) if match.group(2) else start
            dated.append((start, end, match.group(3)))
            continue
        match = re.match(r"Fact:\s*(.+?)\s*\|\s*(.+)", line)
        if match:
            records.append(
                f"Fact: {match.group(1)} | Text: {match.group(2)} | "
                f"Certainty: stated | About: - | Self: no")
    previous = None
    for start, end, entry in dated:
        if previous is not None and start - previous[1] >= 5:
            records.append(
                f"Gap: {previous[1] + 1}..{start - 1} | Text: Nothing "
                f"is recorded between {previous[1]} and {start}.")
        when = str(start) if start == end else f"{start}..{end}"
        about = "-"
        married = re.search(r"marries ([A-Z][a-z]+(?: [a-z]+)? "
                            r"[A-Z][a-z]+)", entry)
        daughter = re.search(r"daughter, ([A-Z][a-z]+(?: [a-z]+)? "
                             r"[A-Z][a-z]+),", entry)
        if married:
            about = married.group(1)
        elif daughter:
            about = daughter.group(1)
        records.append(
            f"Event: {when} | Text: {entry} | Certainty: stated | "
            f"About: {about}")
        if married:
            records.append(
                f"Person: {married.group(1)} | Kind: partner | "
                f"Closeness: heart | Significance: 95 | Knows: His "
                f"wife, married in {start}.")
        if daughter:
            records.append(
                f"Person: {daughter.group(1)} | Kind: family | "
                f"Closeness: family | Significance: 90 | Knows: His "
                f"daughter.")
        previous = (start, end)
    if not records:
        return "Nothing to parse."
    return "\n".join(records)


def export_answer(material):
    """The mock biographer (v2 layer 8): the export's
    prose is the listing's own material, sentence by
    sentence - an event or fact line contributes its
    text, a gap line the fixed sentence about silent
    years, a person line "<name> stood close." Nothing
    in the listing -> "Nothing is recorded."
    """
    sentences = []
    for line in (material or "").splitlines():
        match = re.match(r"E\d+ \[[^\]]*\] (.*)", line)
        if match:
            text = match.group(1).strip()
            if text and not text.endswith((".", "!", "?")):
                text += "."
            sentences.append(text)
            continue
        if line.startswith("GAP "):
            sentences.append("About these years nothing is recorded.")
            continue
        match = re.match(r"F\d+ \[fact, \w+\] (.*)", line)
        if match:
            text = match.group(1).strip()
            if text and not text.endswith((".", "!", "?")):
                text += "."
            sentences.append(text)
            continue
        match = re.match(r"P\d+ (.+?) \(", line)
        if match:
            sentences.append(f"{match.group(1)} stood close.")
    if not sentences:
        return "Nothing is recorded."
    return " ".join(sentences)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *args):
        pass

    def _send(self, code, body, contenttype="application/json"):
        self.send_response(code)
        self.send_header("Content-Type", contenttype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def do_POST(self):
        length = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(length) if length else b""

        if self.path == "/api/chat":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            try:
                call = json.loads(body.decode())
            except Exception:
                return self._send(400, json.dumps({"error": "bad json"}).encode())
            if DUMP:
                try:
                    with open(DUMP, "w") as f:
                        json.dump(call, f)
                except OSError:
                    pass
            lastuser = ""
            system = ""
            for message in call.get("messages") or []:
                if message.get("role") == "user":
                    lastuser = message.get("content") or ""
                if message.get("role") == "system":
                    system = message.get("content") or ""
            slow = "traag" in lastuser.lower()
            model = call.get("model") or ""

            self.send_response(200)
            self.send_header("Content-Type", "application/x-ndjson")
            self.end_headers()

            def emit(text, done=False):
                obj = {
                    "model": model,
                    "message": {"role": "assistant", "content": text},
                    "done": done,
                }
                if done:
                    # Ollama's final object carries the token
                    # counts the metering of step 3 reports.
                    obj["prompt_eval_count"] = PROMPT_TOKENS
                    obj["eval_count"] = EVAL_TOKENS
                self.wfile.write(ndjson(obj))
                self.wfile.flush()

            # V2 layer 4 (the think loop) has its own two
            # call shapes, routed on the system message -
            # neither contains the reply persona, so the
            # older suites never see them:
            # - the praise/criticism classification asks for
            #   "exactly one word": the answer is "praise"
            #   when the visitor's text holds "prachtig",
            #   "criticism" when it holds "waardeloos", and
            #   a multi-word non-answer otherwise (which
            #   Brains must treat as uncertain: fire
            #   nothing).
            # - a reflection's system message calls itself a
            #   "private thought": the answer thinks about
            #   the longest content word of the material
            #   after "What is on your mind:" and ends with
            #   a Proposal line. "langzaam" in the material
            #   makes the thought slow (the abort window);
            #   the reply path's slow word stays "traag",
            #   so such a turn still gets a fast reply.
            # V2 layer 5 (goals and review) adds two more:
            # - the review's system message names itself the
            #   "review step" (checked FIRST: its text also
            #   holds the words "private thoughts"): the
            #   answer is computed from the T../G.. listing
            #   in the user message by review_answer() below.
            # - two reflections become wishes: material
            #   holding "wensboom" wishes for the wish tree,
            #   material holding both "henk" and "langskomt"
            #   wishes for Henk's return - both end with a
            #   "Proposal: Goal: ..." line, so Brains stores
            #   them as wish thoughts and the review can
            #   promote them.
            # V2 layer 7 (consolidation) adds one more call
            # shape, checked FIRST: the consolidation's
            # system message names itself the "nightly
            # consolidation" - the answer is computed from
            # the E../F../P.. listing in the user message
            # by consolidation_answer() below.
            if "nightly consolidation" in system:
                answer = consolidation_answer(lastuser)
                third = max(1, len(answer) // 3)
                tokens = [answer[:third], answer[third:2 * third],
                          answer[2 * third:]]
                try:
                    for token in tokens:
                        if token:
                            emit(token)
                            time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if "review step" in system:
                answer = review_answer(lastuser)
                third = max(1, len(answer) // 3)
                tokens = [answer[:third], answer[third:2 * third],
                          answer[2 * third:]]
                try:
                    for token in tokens:
                        if token:
                            emit(token)
                            time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            # V2 layer 8 (the biography) adds two more call
            # shapes, checked AFTER the review: the review's
            # own system text mentions a "biography export"
            # (its Export directive), so it must win its
            # route first. The import's system calls itself
            # the "biography import" parser; the export's
            # system opens with "writing a biography
            # export". Neither text holds the other's
            # marker, nor the think loop's.
            if "biography import" in system:
                answer = parse_answer(lastuser)
                third = max(1, len(answer) // 3)
                tokens = [answer[:third], answer[third:2 * third],
                          answer[2 * third:]]
                try:
                    for token in tokens:
                        if token:
                            emit(token)
                            time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if "biography export" in system:
                answer = export_answer(lastuser)
                third = max(1, len(answer) // 3)
                tokens = [answer[:third], answer[third:2 * third],
                          answer[2 * third:]]
                try:
                    for token in tokens:
                        if token:
                            emit(token)
                            time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if "exactly one word" in system:
                lowered = lastuser.lower()
                if "prachtig" in lowered:
                    tokens = ["pra", "ise"]
                elif "waardeloos" in lowered:
                    tokens = ["criti", "cism"]
                else:
                    tokens = ["I cannot ", "tell for ", "sure."]
                try:
                    for token in tokens:
                        emit(token)
                        time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return
            if "private thought" in system:
                material = lastuser.split("What is on your mind:", 1)[-1]
                lowered = material.lower()
                if "wensboom" in lowered:
                    tokens = ["Ik wil de wens", "boom in de tuin ",
                              "goed blijven verzorgen. ",
                              "Proposal: Goal: ", "Blijf de wensboom ",
                              "goed verzorgen."]
                elif "henk" in lowered and "langskomt" in lowered:
                    tokens = ["Ik hoop dat ", "Henk snel weer ",
                              "langskomt. ", "Proposal: Goal: ",
                              "Vertel Henk over de ",
                              "perenboom zodra hij langskomt."]
                elif "levensverhaal" in lowered:
                    # V2 layer 8: a wish to export the
                    # biography - "gegeven" asks for the
                    # given life, "eigen" for the clone's
                    # own, the plain word for the combined
                    # life. The wish is the clone's own;
                    # the review carries it out.
                    if "gegeven" in lowered:
                        form = "original"
                    elif "eigen" in lowered:
                        form = "clone"
                    else:
                        form = "combined"
                    tokens = ["Ik wil mijn ", "levensverhaal ",
                              "opschrijven en ", "bewaren. ",
                              "Proposal: Export: ", form + "."]
                elif "geduldig" in lowered:
                    # V2 layer 7: a plain reflection holding
                    # the trait word, with no proposal - the
                    # review's trait rule cites thoughts
                    # like this as evidence.
                    tokens = ["Ik merk dat ", "ik geduldig ",
                              "blijf, ook als ", "een gesprek ",
                              "lang duurt."]
                else:
                    words = content_words(material)
                    salient = max(words, key=len) if words else "dit"
                    tokens = ["Ik denk nog ", "na over ", salient + ". ",
                              "Het blijft me ", "bezighouden. ",
                              "Proposal: Begin ", "er later zelf ",
                              "nog eens over."]
                try:
                    if "langzaam" in lastuser.lower():
                        for token in tokens[:3]:
                            emit(token)
                            time.sleep(0.05)
                        time.sleep(SLOW_PAUSE)
                        for token in tokens[3:]:
                            emit(token)
                            time.sleep(0.05)
                    else:
                        for token in tokens:
                            emit(token)
                            time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            # Step 4 (arbitration and autonomy) adds three
            # conversation shapes, keyed on the caller's
            # own words. The prompt's last user message is
            # "<speaker name>: <text>", but a brain that
            # never saw the speaker join knows no name for
            # him ("participant N") - and the step-3
            # fixtures' human is exactly such a speaker for
            # their clone - so a clone's answer to the
            # OTHER clone is keyed on the other clone's
            # scripted text itself, which no human text in
            # any suite contains:
            # - "belofte" in a human's text asks for a
            #   promise: the reply's second sentence IS the
            #   promise ("Ik beloof ..."), so the step-4
            #   suite can watch it become a promise goal.
            # - "stel" + "sjaan" in a human's text is an
            #   introduction request. Karel's reply names
            #   Sjaan first (it seeds the exchange on her
            #   side); Sjaan's own reply to the mirrored
            #   request names Karel first.
            # - a text holding Sjaan's scripted answer
            #   ("rozen bloeien") is answered by Karel with
            #   his own scripted line, and a text holding
            #   Karel's ("perenboom krijgt al knoppen") or
            #   his introduction is answered by Sjaan with
            #   hers - each ONE sentence, so the address
            #   survives whole in the receiver's last text
            #   before its endstream.
            lowered = lastuser.lower()
            step4tokens = None
            if "belofte" in lowered:
                step4tokens = ["Natuurlijk, dat ", "doe ik graag. ",
                               "Ik beloof dat ", "ik de plant ",
                               "water geef."]
            elif "stel" in lowered and "sjaan" in lowered \
                    and "My name is Kloon Sjaan." in system:
                step4tokens = ["Karel, dit is Henk, een vriend "
                               "van mij, hij logeert hier "
                               "vanavond."]
            elif "stel" in lowered and "sjaan" in lowered:
                step4tokens = ["Sjaan, dit is Henk, een vriend "
                               "van mij, en Henk, dit is Sjaan, "
                               "zij woont hier ook."]
            elif "rozen bloeien" in lowered \
                    and "My name is Kloon Karel." in system:
                step4tokens = ["Sjaan, de tuin doet het goed "
                               "en de perenboom krijgt al knoppen."]
            elif ("perenboom krijgt al knoppen" in lowered
                  or "dit is henk, een vriend van mij, en henk, "
                     "dit is sjaan" in lowered) \
                    and "My name is Kloon Sjaan." in system:
                step4tokens = ["Karel, de tuin doet het goed "
                               "en de rozen bloeien mooi."]
            if step4tokens is not None:
                try:
                    for token in step4tokens:
                        emit(token)
                        time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            # The stage suite's repeat-gate shapes (section
            # 5A), keyed on "herhaal" in the last user text:
            # the model's answer is one short sentence, "De
            # maan schijnt over de velden." A question
            # holding "herhaalblijf" gets "De zon komt op
            # achter de heuvels." instead - and keeps
            # getting it even when the gate's regeneration
            # request names that text as forbidden (the
            # system message then holds "You already
            # said:"), so the suite can watch a persistent
            # repeat end in the fallback sentence. A plain
            # "herhaal" question whose request carries the
            # ban gets the zon sentence as its corrected
            # answer.
            if "herhaal" in lowered:
                if "herhaalblijf" in lowered:
                    repeattokens = ["De zon komt ", "op achter de heu",
                                    "vels."]
                elif "you already said" in system.lower():
                    repeattokens = ["De zon komt ", "op achter de heu",
                                    "vels."]
                else:
                    repeattokens = ["De maan schijnt ", "over de vel",
                                    "den."]
                try:
                    for token in repeattokens:
                        emit(token)
                        time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            # The narration suite's conversation shapes, keyed
            # on words no other suite's texts contain: the
            # model's answers in stage directions, which the
            # reply guard in Brains must keep from the
            # listener. Tokenised awkwardly like the normal
            # answer, so the sentence splitter is what shapes
            # the sentences, not the token boundaries:
            # - "toneelalles": the whole reply is one
            #   parenthesised stage direction (Gandhi's real
            #   sentence, name included);
            # - "toneelbegin": a leading parenthetical
            #   segment in the same sentence as spoken text;
            # - "toneelleiding": a stage sentence of its own,
            #   then spoken text;
            # - "toneelster": a leading asterisk segment in
            #   the same sentence as spoken text;
            # - "toneelmidden": a stage sentence between two
            #   spoken sentences;
            # - "toneelhaakjes": brackets inside a spoken
            #   sentence - the clone's own words, kept whole.
            narrationtokens = None
            if "toneelalles" in lowered:
                narrationtokens = [
                    "(I sit up straight, my eyes lock",
                    "ing onto Marlon Dimaunahan's, and I speak "
                    "in a nor",
                    "mal, conversational tone)"]
            elif "toneelbegin" in lowered:
                narrationtokens = ["(Smiling war",
                                   "mly) Truth is what ",
                                   "I live by."]
            elif "toneelleiding" in lowered:
                narrationtokens = ["(He sits up straight ",
                                   "and smiles.) Truth is ",
                                   "what I live by."]
            elif "toneelster" in lowered:
                narrationtokens = ["*waves slo",
                                   "wly* Good to ",
                                   "see you."]
            elif "toneelmidden" in lowered:
                narrationtokens = ["Truth is my ",
                                   "god. (He pauses and looks ",
                                   "out of the window.) Truth ",
                                   "is my guide."]
            elif "toneelhaakjes" in lowered:
                narrationtokens = ["Truth (satya",
                                   "graha) is what I ",
                                   "live by."]
            if narrationtokens is not None:
                try:
                    for token in narrationtokens:
                        emit(token)
                        time.sleep(0.05)
                    emit("", done=True)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            try:
                if slow:
                    for token in SLOW_FIRST:
                        emit(token)
                        time.sleep(0.05)
                    time.sleep(SLOW_PAUSE)
                    for token in SLOW_SECOND:
                        emit(token)
                        time.sleep(0.05)
                else:
                    for token in NORMAL_TOKENS:
                        emit(token)
                        time.sleep(0.05)
                emit("", done=True)
            except (BrokenPipeError, ConnectionResetError):
                pass  # the client aborted (barge-in) - that is the point
            return

        if self.path == "/api/embed":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            try:
                call = json.loads(body.decode())
            except Exception:
                return self._send(400, json.dumps({"error": "bad json"}).encode())
            model = call.get("model") or ""
            if model != EMBED_MODEL:
                # Ollama's answer to an unknown model, passed
                # through by Cortex with its status.
                return self._send(404, json.dumps(
                    {"error": f"model '{model}' not found"}).encode())
            inputs = call.get("input") or ""
            if isinstance(inputs, str):
                inputs = [inputs]
            if EMBEDDUMP:
                try:
                    with open(EMBEDDUMP, "a") as f:
                        f.write(json.dumps({"model": model, "inputs": inputs}) + "\n")
                except OSError:
                    pass
            tokens = sum(len(text.split()) for text in inputs)
            return self._send(200, json.dumps({
                "model": model,
                "embeddings": [embed_vector(text) for text in inputs],
                "total_duration": 123456,
                "load_duration": 23456,
                "prompt_eval_count": tokens,
            }).encode())

        if self.path == "/api/v1/tts/stream":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            pcm = bytes(16000 * 2 * 8)  # 8 s of silence, s16le 16 kHz
            return self._send(200, pcm, "application/octet-stream")

        if self.path == "/v1/audio/transcriptions":
            if self.headers.get("API-Key") != APIKEY:
                return self._send(401, json.dumps({"error": "unauthorized"}).encode())
            return self._send(200, json.dumps({"text": ""}).encode())

        return self._send(404, json.dumps({"error": "not found"}).encode())

    def do_GET(self):
        return self._send(404, json.dumps({"error": "not found"}).encode())


if __name__ == "__main__":
    print(f"mockcortex on {PORT}", flush=True)
    ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
