#include "brain.h"

#include <math.h>
#include <ctype.h>
#include <cjson/cJSON.h>

/* After a speaker's endstream, wait this long for the STT
   final that Axon delivers just after it before answering
   the newest buffered text (typed chat needs no wait for a
   final - its last chat already is one - but the grace costs
   a typed reply only this much delay). */
#define BRAIN_FINALGRACE 0.6

/* With no endstream at all (a client that sends typed chat
   without one), text that has not changed for this long is
   treated as the final. */
#define BRAIN_SETTLE 1.5

static double BRAIN_NOW()
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1000000000.0;
}

static BOOL BRAIN_SENDPACKAGE(BRAIN *v, uint16_t type, const void *payload, uint32_t payloadlen)
{
  BUSPACKAGE bp;
  BUSPACKAGE_INIT(&bp, type, ++v->serial, payload, payloadlen);
  return AXONCLIENT_SEND(v->client, &bp);
}

/* Movement intent is the only movement a brain ever sends:
   steering input, never a position (Axon integrates). */
static void BRAIN_SENDINTENT(BRAIN *v, float inputx, float inputz, float heading, uint8_t state)
{
  if(!v->canmove)
  {
    return;
  }
  BUSPACKAGEMOVEINPUT input;
  memset(&input, 0, sizeof(input));
  input.inputx = inputx;
  input.inputz = inputz;
  input.heading = heading;
  input.state = state;
  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_MOVEMENT, &input, sizeof(input));
}

static int BRAIN_PEERFIND(BRAIN *v, uint32_t participant, BOOL create)
{
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerid[i] == participant)
    {
      return i;
    }
  }
  if(!create || v->peercount >= BRAIN_MAXPEERS)
  {
    return -1;
  }
  int index = v->peercount++;
  v->peerid[index] = participant;
  v->peertype[index][0] = '\0';
  v->peername[index][0] = '\0';
  v->peerhasposition[index] = FALSE;
  v->peerpresent[index] = FALSE;
  v->peerconversed[index] = FALSE;
  return index;
}

static int BRAIN_SPEAKERFIND(BRAIN *v, uint32_t participant, BOOL create)
{
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(v->hastext[i] && v->speaker[i] == participant)
    {
      return i;
    }
  }
  if(!create)
  {
    return -1;
  }
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(!v->hastext[i])
    {
      v->speaker[i] = participant;
      return i;
    }
  }
  return -1;
}

/* A speaker's display name, learned from presence; falls
   back to a plain "participant N" when no presence was seen
   for them. The buffer is the caller's. */
static const char *BRAIN_SPEAKERNAME(BRAIN *v, uint32_t participant, char *buffer, int size)
{
  int peer = BRAIN_PEERFIND(v, participant, FALSE);
  if(peer >= 0 && v->peername[peer][0])
  {
    snprintf(buffer, (size_t)size, "%s", v->peername[peer]);
  }
  else
  {
    snprintf(buffer, (size_t)size, "participant %u", participant);
  }
  return buffer;
}

static void BRAIN_HISTORYADD(BRAIN *v, const char *role, const char *name, const char *text)
{
  if(v->historycount >= BRAIN_HISTORYTURNS)
  {
    /* full: drop the oldest turn */
    memmove(&v->historyrole[0], &v->historyrole[1], sizeof(v->historyrole[0]) * (BRAIN_HISTORYTURNS - 1));
    memmove(&v->historyname[0], &v->historyname[1], sizeof(v->historyname[0]) * (BRAIN_HISTORYTURNS - 1));
    memmove(&v->historytext[0], &v->historytext[1], sizeof(v->historytext[0]) * (BRAIN_HISTORYTURNS - 1));
    v->historycount = BRAIN_HISTORYTURNS - 1;
  }
  int slot = v->historycount++;
  snprintf(v->historyrole[slot], sizeof(v->historyrole[slot]), "%s", role);
  snprintf(v->historyname[slot], sizeof(v->historyname[slot]), "%s", name ? name : "");
  snprintf(v->historytext[slot], sizeof(v->historytext[slot]), "%s", text);
}

/* ---- V2 layer 2: the inner state ------------------------
   The emotion and body modules, wired into the
   conversation: appraisal where the events happen
   (presence, a taken turn, a barge-in), the slow dynamics
   on a one-second tick, the invars lines in the prompt,
   and persistence in the encrypted state table whenever
   the step-3 memory is ready. With memory off the state
   lives in RAM only, exactly as step 3's history does. */

/* One log line that says where the inner state stands:
   the strongest feeling, the strongest mood, and the body
   numbers a reader needs. Used at load and at save, so a
   restart can be checked against what was saved. */
static void BRAIN_INNERSUMMARY(BRAIN *v, const char *verb)
{
  char feeling[64] = "none";
  int feelingintensity = 0;
  EMOTION_STRONGEST(v->emotion, feeling, (int)sizeof(feeling), &feelingintensity);
  char mood[64] = "none";
  int moodintensity = 0;
  EMOTION_MOODSTRONGEST(v->emotion, mood, (int)sizeof(mood), &moodintensity);
  E("brain: inner state %s: strongest %s %d, mood %s %d, energy %.0f, sleepneed %.0f, "
    "tension %.0f, socialsaturation %.0f",
    verb, feeling, feelingintensity, mood, moodintensity,
    v->body->energy, v->body->sleepneed, v->body->tension, v->body->socialsaturation);
}

/* Load the three state rows after the memory connects.
   A row that does not decrypt resets that one state to
   baseline and logs it (datamodel section 4.7) - a lost
   mood, never a lost memory, and never fatal. Time that
   passed while the process was off is ticked through the
   dynamics at once: feelings decay while he is away too. */
static void BRAIN_INNERLOAD(BRAIN *v)
{
  char *plain = NULL;
  long long savedat = 0;
  BOOL loaded = FALSE;

  int got = MEMORY_STATEGET(v->memory, "emotionstate", &plain);
  if(got == 1)
  {
    savedat = EMOTION_DESERIALISESTATE(v->emotion, plain);
    free(plain);
    plain = NULL;
    loaded = TRUE;
  }
  else if(got < 0)
  {
    E("brain: the stored emotion state does not decrypt; reset to baseline "
      "(a lost mood, not a lost memory)");
  }

  got = MEMORY_STATEGET(v->memory, "mood", &plain);
  if(got == 1)
  {
    EMOTION_DESERIALISEMOOD(v->emotion, plain);
    free(plain);
    plain = NULL;
    loaded = TRUE;
  }
  else if(got < 0)
  {
    E("brain: the stored mood does not decrypt; reset to baseline "
      "(a lost mood, not a lost memory)");
  }

  got = MEMORY_STATEGET(v->memory, "bodystate", &plain);
  if(got == 1)
  {
    long long bodysavedat = BODY_DESERIALISE(v->body, plain);
    free(plain);
    plain = NULL;
    if(bodysavedat > savedat)
    {
      savedat = bodysavedat;
    }
    loaded = TRUE;
  }
  else if(got < 0)
  {
    E("brain: the stored body state does not decrypt; reset to baseline "
      "(a lost mood, not a lost memory)");
  }

  if(!loaded)
  {
    E("brain: inner state: fresh baselines (nothing stored yet)");
    return;
  }
  if(savedat > 0)
  {
    long long elapsed = (long long)time(NULL) - savedat;
    if(elapsed > 7 * 24 * 3600)
    {
      elapsed = 7 * 24 * 3600; /* a longer absence is a week of weather, capped */
    }
    if(elapsed > 0)
    {
      struct tm local;
      time_t now = time(NULL);
      localtime_r(&now, &local);
      EMOTION_TICK(v->emotion, (double)elapsed);
      /* Step 5: a clone who was asleep when his process
         stopped was asleep while it was off - the absence
         is settled through the sleep tick, not the day's
         drain (BRAIN_RESIDENTLOAD read the remembered
         tier before this load ran). */
      if(v->resumedsleep)
      {
        BODY_SLEEPTICK(v->body, (double)elapsed);
        E("brain: the body settled %lld s of sleep while the process was off "
          "(energy %.1f, sleepneed %.1f)",
          elapsed, v->body->energy, v->body->sleepneed);
      }
      else
      {
        BODY_TICK(v->body, (double)elapsed, FALSE, local.tm_hour);
      }
    }
  }
  BRAIN_INNERSUMMARY(v, "loaded from memory");
}

/* Persist the three state rows. Silent on success - the
   load line and the shutdown line are the bookends Dirk
   checks; a failure is logged, because a state that
   cannot be saved is a feeling the restart will lose. */
static void BRAIN_INNERSAVE(BRAIN *v)
{
  if(!v->memoryready)
  {
    return;
  }
  char buffer[4096];
  if(EMOTION_SERIALISESTATE(v->emotion, buffer, (int)sizeof(buffer)))
  {
    if(!MEMORY_STATESET(v->memory, "emotionstate", buffer))
    {
      E("brain: could not save the emotion state");
    }
  }
  if(EMOTION_SERIALISEMOOD(v->emotion, buffer, (int)sizeof(buffer)))
  {
    if(!MEMORY_STATESET(v->memory, "mood", buffer))
    {
      E("brain: could not save the mood");
    }
  }
  if(BODY_SERIALISE(v->body, buffer, (int)sizeof(buffer)))
  {
    if(!MEMORY_STATESET(v->memory, "bodystate", buffer))
    {
      E("brain: could not save the body state");
    }
  }
  /* Step 5: the resident state rides the same save - the
     tier and the dead-reckoned place, so a restart
     mid-day (or mid-sleep) resumes the day he was in
     the middle of, not a blank morning. Only a resident
     clone has a day to resume. */
  if(v->resident && SCHEDULE_SERIALISE(v->schedule, buffer, (int)sizeof(buffer)))
  {
    if(!MEMORY_STATESET(v->memory, "residentstate", buffer))
    {
      E("brain: could not save the resident state");
    }
  }
}

/* The inner tick, once a second of main-loop time: the
   dynamics advance, the body appraises into the emotions,
   and a changed state is saved at most every five
   seconds. Company is the presence fact of the moment. */
static void BRAIN_INNERTICK(BRAIN *v)
{
  double now = BRAIN_NOW();
  if(v->innerlastat == 0.0)
  {
    v->innerlastat = now;
    return;
  }
  double elapsed = now - v->innerlastat;
  if(elapsed < 1.0)
  {
    return;
  }
  v->innerlastat = now;

  BOOL incompany = FALSE;
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i])
    {
      incompany = TRUE;
      break;
    }
  }
  struct tm local;
  time_t nowsec = time(NULL);
  localtime_r(&nowsec, &local);
  EMOTION_TICK(v->emotion, elapsed);
  /* Step 5: while the resident tier is sleeping, the
     body runs on the sleep tick - the recovery path
     (energy restored, sleepneed falling) that the awake
     dynamics deliberately do not have. Dozing is not
     sleeping: a dozing clone's body still runs the day. */
  if(v->resident && v->schedule &&
      v->schedule->tier == SCHEDULE_TIER_SLEEPING)
  {
    BODY_SLEEPTICK(v->body, elapsed);
  }
  else
  {
    BODY_TICK(v->body, elapsed, incompany, local.tm_hour);
  }
  EMOTION_BODYFEEL(v->emotion, v->body->pain, v->body->energy, v->body->sleepneed,
                   v->body->comfort, v->body->warmth, elapsed);
  /* V2 layer 6: time passes in the world model too - a
     hot drink is cooling while all this ticks (section
     7.2). */
  WORLDMODEL_TICK(v->world, elapsed);
  v->innerdirty = TRUE;

  if(v->memoryready && v->innerdirty && now - v->innersaveat >= 5.0)
  {
    BRAIN_INNERSAVE(v);
    v->innersaveat = now;
    v->innerdirty = FALSE;
  }
}

/* A shouting-shaped text: at least eight letters, four
   fifths of them capitals. A judgement of form alone - no
   word is read - for the conflict appraisal. Bytes above
   ASCII count as letters but never as capitals. */
static BOOL BRAIN_SHOUTING(const char *text)
{
  int letters = 0;
  int capitals = 0;
  for(const unsigned char *p = (const unsigned char *)text; *p; p++)
  {
    if((*p >= 'A' && *p <= 'Z'))
    {
      letters++;
      capitals++;
    }
    else if((*p >= 'a' && *p <= 'z') || *p >= 128)
    {
      letters++;
    }
  }
  return letters >= 8 && capitals * 5 >= letters * 4;
}

/* ---- Step 3: persistence, metering, setup ---------------
   Everything in this section is live only when memoryready
   (memorykey configured, memory connected, canary ok). The
   step-1/2 paths call these helpers unconditionally; with
   memory off they are no-ops and the behaviour is exactly
   step 2's. */

/* Persist one user turn of a completed exchange. The
   speaker's API user id is not on the built Axon's wire
   (presence carries participant, type and name only), so
   the payload names the speaker and their kind, with no
   speakeruserid - the datamodel's field stays absent
   rather than invented (see the build log). */
static void BRAIN_PERSISTUSER(BRAIN *v, int index)
{
  if(!v->memoryready)
  {
    return;
  }
  uint32_t speaker = v->speaker[index];
  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  const char *kind = (peer >= 0 && strcmp(v->peertype[peer], "clone") == 0) ? "clone" : "human";
  char requestid[65];
  METERING_NEWREQUESTID("hist", v->dbid, requestid, (int)sizeof(requestid));
  if(!MEMORY_HISTORYADD(v->memory, requestid, v->text[index], 0, kind, speakername, v->worldid))
  {
    E("brain: could not persist the turn of participant %u in memory", speaker);
  }
}

/* Persist one of the clone's own delivered turns. */
static void BRAIN_PERSISTASSISTANT(BRAIN *v, const char *text)
{
  if(!v->memoryready || !text || !text[0])
  {
    return;
  }
  char requestid[65];
  METERING_NEWREQUESTID("hist", v->dbid, requestid, (int)sizeof(requestid));
  if(!MEMORY_HISTORYADD(v->memory, requestid, text, 0, "clone", v->name, v->worldid))
  {
    E("brain: could not persist the clone's own turn in memory");
  }
}

/* Note the speaker in the clone's persons store: one model
   per person, first seen kept, last seen refreshed. */
static void BRAIN_TOUCHPERSON(BRAIN *v, uint32_t speaker)
{
  if(!v->memoryready)
  {
    return;
  }
  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
  if(!MEMORY_PERSONTOUCH(v->memory, speakername))
  {
    E("brain: could not update the person model for participant %u", speaker);
  }
}

/* Meter one delivered LLM reply (design section 11.3):
   the report is persisted in the outbox here, before any
   send; the metering thread does the sending. No token
   counts from Cortex means no units to report - logged,
   never guessed. */
static void BRAIN_METERREPLY(BRAIN *v)
{
  if(!v->memoryready || !v->metering)
  {
    return;
  }
  long long units = v->genprompttokens + v->genevaltokens;
  if(units <= 0)
  {
    E("brain: reply to participant %u was delivered but cortex returned no token counts; not metered",
      v->genspeaker);
    return;
  }
  char requestid[65];
  if(METERING_REPORT(v->metering, v->memory, "llm", "llm", v->llmroute, units,
                     requestid, (int)sizeof(requestid)))
  {
    E("brain: metered reply to participant %u: %lld llm units (requestid %s, via outbox)",
      v->genspeaker, units, requestid);
  }
}

/* ---- V2 layer 3: experiences and hybrid retrieval -------
   A visit becomes an experience; a new text recalls. The
   embedding calls of both directions run through
   BRAIN_EMBED, which meters each one under the API's
   embedding stage (decision 5) through the same outbox as
   the llm reports - persisted first, sent by the metering
   thread, never on a path that can block the conversation
   beyond the one bounded Cortex call itself. */

/* Meter one embedding call: units are Ollama's
   prompt_eval_count for the embedded text. Zero reported
   tokens means nothing to report - logged by the caller
   paths, never guessed here. */
static void BRAIN_METEREMBED(BRAIN *v, long long tokens, const char *what)
{
  if(!v->memoryready || !v->metering || tokens <= 0)
  {
    return;
  }
  char requestid[65];
  if(METERING_REPORT(v->metering, v->memory, "embedding", "emb", v->llmroute, tokens,
                     requestid, (int)sizeof(requestid)))
  {
    E("brain: metered %s: %lld embedding units (requestid %s, via outbox)",
      what, tokens, requestid);
  }
}

/* Embed one text through Cortex and meter the call.
   Returns FALSE without a vector when there is no Cortex
   client or the call failed (the embedding service is
   down, or the configured model is unknown there): the
   caller degrades - a vectorless experience, a
   keyword/emotion-only recall - exactly as design v2
   section 9.4 prescribes. */
static BOOL BRAIN_EMBED(BRAIN *v, const char *text, float *vector, int *dimension,
                        const char *what)
{
  *dimension = 0;
  if(!v->cortex || !text)
  {
    return FALSE;
  }
  /* The embed input is capped at the visit buffer's size:
     a long visit's stored text keeps everything, the model
     truncates long inputs anyway. */
  char input[BRAIN_VISITCAP];
  snprintf(input, sizeof(input), "%s", text);
  long long tokens = 0;
  int status = CORTEX_EMBED(v->cortex, v->embedmodel, input, vector,
                            CORTEX_EMBEDCAP, dimension, &tokens);
  if(status != CORTEX_OK)
  {
    return FALSE;
  }
  BRAIN_METEREMBED(v, tokens, what);
  return TRUE;
}

/* Append one turn to a peer's open visit buffer, as a
   "Name: text" line. Bounded: a visit that outgrows the
   buffer keeps its first turns (the opening of a visit is
   what a later recall most needs verbatim). */
static void BRAIN_VISITADD(BRAIN *v, int peer, const char *name, const char *text)
{
  if(peer < 0 || !text || !text[0])
  {
    return;
  }
  char line[BRAIN_TEXTCAP + 160];
  snprintf(line, sizeof(line), "%s: %s\n", name ? name : "", text);
  size_t used = strlen(v->visittext[peer]);
  size_t room = sizeof(v->visittext[peer]) - used - 1;
  size_t add = strlen(line);
  if(add > room)
  {
    add = room;
  }
  memcpy(v->visittext[peer] + used, line, add);
  v->visittext[peer][used + add] = '\0';
  v->visitopen[peer] = TRUE;
}

/* Append one of the clone's delivered replies to the
   speaker's open visit. Called at exactly the points the
   reply is persisted to history, so the experience text
   and the history tell the same conversation. */
static void BRAIN_VISITREPLY(BRAIN *v, uint32_t speaker, const char *text)
{
  if(!text || !text[0])
  {
    return;
  }
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  if(peer < 0)
  {
    return;
  }
  BRAIN_VISITADD(v, peer, v->name, text);
}

/* The emotion+body snapshot of this moment, in the shape
   memory stores with an experience: the strongest
   feeling's three tiers and intensity, the moment's
   valence, and the body's seven values. Used by the visit
   store (layer 3) and by the think step (layer 4), whose
   stored thoughts carry the same snapshot. */
static void BRAIN_SNAPSHOT(BRAIN *v, MEMORYSNAPSHOT *snapshot)
{
  memset(snapshot, 0, sizeof(*snapshot));
  char nuance[64] = "";
  int intensity = 0;
  if(EMOTION_STRONGEST(v->emotion, nuance, (int)sizeof(nuance), &intensity))
  {
    int nuanceindex = EMOTION_NUANCEFIND(nuance);
    if(nuanceindex >= 0)
    {
      snprintf(snapshot->emotionmain, sizeof(snapshot->emotionmain), "%s",
               EMOTION_NUANCEMAINNAME(nuanceindex));
      snprintf(snapshot->emotionsub, sizeof(snapshot->emotionsub), "%s",
               EMOTION_NUANCESUBNAME(nuanceindex));
      snprintf(snapshot->emotionnuance, sizeof(snapshot->emotionnuance), "%s", nuance);
      snapshot->emotionintensity = intensity;
    }
  }
  snapshot->valence = EMOTION_VALENCE(v->emotion);
  snapshot->energy = (int)llround(v->body->energy);
  snapshot->sleepneed = (int)llround(v->body->sleepneed);
  snapshot->warmth = (int)llround(v->body->warmth);
  snapshot->comfort = (int)llround(v->body->comfort);
  snapshot->pain = (int)llround(v->body->pain);
  snapshot->tension = (int)llround(v->body->tension);
  snapshot->socialsaturation = (int)llround(v->body->socialsaturation);
}

/* Close one peer's visit: store it as one experience
   (design v2 sections 4.2/4.3), with the emotion+body
   snapshot of this moment - the encoding moment, after
   the leaving appraisal has had its say - then embed the
   text and store the vector. The importance is 50, the
   scale's middle: the design gives per-signal importance
   to goals and facts, not to a lived episode, and the
   consolidation layer re-ranks what time proves mattered.
   A failed embedding leaves the experience vectorless;
   the text, the tokens and the snapshot stand. */
static void BRAIN_VISITSTORE(BRAIN *v, int peer)
{
  if(peer < 0 || !v->visitopen[peer])
  {
    return;
  }
  v->visitopen[peer] = FALSE;
  BOOL conversed = v->peerconversed[peer];
  v->peerconversed[peer] = FALSE;
  if(conversed)
  {
    /* V2 layer 4: a conversation that happened is over -
       the think loop's per-conversation cap resets with
       it. */
    THINK_CONVERSATIONEND(v->think);
  }
  if(!v->memoryready || !v->visittext[peer][0])
  {
    v->visittext[peer][0] = '\0';
    return;
  }

  MEMORYSNAPSHOT snapshot;
  BRAIN_SNAPSHOT(v, &snapshot);

  char requestid[65];
  METERING_NEWREQUESTID("exp", v->dbid, requestid, (int)sizeof(requestid));
  long long id = MEMORY_EXPERIENCEADD(v->memory, requestid, v->visittext[peer],
                                      v->peername[peer], 50, &snapshot, v->worldid);
  if(id <= 0)
  {
    E("brain: could not store the visit of participant %u as an experience",
      v->peerid[peer]);
    v->visittext[peer][0] = '\0';
    return;
  }
  E("brain: visit of participant %u stored as experience %lld (emotion %s/%s %d, valence %d)",
    v->peerid[peer], id,
    snapshot.emotionmain[0] ? snapshot.emotionmain : "none",
    snapshot.emotionnuance[0] ? snapshot.emotionnuance : "none",
    snapshot.emotionintensity, snapshot.valence);

  /* Step 5: a new experience is one of the events that
     quiet the curiosity drive (section 2.4: quieted by
     events, not by the tick) - something happened; the
     world fed the drive a little. */
  if(v->schedule)
  {
    SCHEDULE_DRIVEQUIET(v->schedule, SCHEDULE_DRIVE_CURIOSITY, 30.0);
  }

  int dimension = 0;
  if(BRAIN_EMBED(v, v->visittext[peer], v->embedvector, &dimension, "the visit embedding"))
  {
    if(MEMORY_EMBEDDINGSET(v->memory, id, v->embedmodel, v->embedvector, dimension))
    {
      E("brain: experience %lld embedded (%d dimensions, model %s)",
        id, dimension, v->embedmodel);
    }
    else
    {
      E("brain: experience %lld embedding could not be stored; the text stands", id);
    }
  }
  else
  {
    E("brain: experience %lld stored without an embedding (the embedding call failed); "
      "keyword and emotion recall still find it", id);
  }
  v->visittext[peer][0] = '\0';
}

/* V2 layer 4: the think step, once a second of main-loop
   time like the inner tick. Two jobs, both cheap: drain
   the praise/criticism outcomes the think worker posted
   (the EMOTION struct lives on this thread, so the
   appraisal events fire here, with section 3.3's
   reasons), and hand the loop its weather - who is
   present, whether a conversation is live, whether a
   reply is being generated, and the rendered inner state
   a thought is thought WITH (the current feeling goes
   into the think prompt the way it goes into the reply
   prompt). Layer 5 adds the review's outcomes to the
   drain (a third-block frustration, an insight, a goal
   achieved - section 3.3's thoughts-and-goals source,
   raised through the same primitive) and the present
   peers' names to the weather, and ferries the goal
   slot back for the prompt. The thinking itself happens
   on the think thread, never here: this step is never
   on the reply path. */
/* Step 5: the day plan's composer lives with the
   resident section below; the think step recomposes the
   plan when the standing goal changes, so it is named
   here. */
static void BRAIN_PLANCOMPOSE(BRAIN *v, const char *reason);

static void BRAIN_THINKSTEP(BRAIN *v)
{
  if(!v->think)
  {
    return;
  }
  double now = BRAIN_NOW();
  if(v->thinkstepat > 0.0 && now - v->thinkstepat < 1.0)
  {
    return;
  }
  v->thinkstepat = now;

  int praise = 0;
  int criticism = 0;
  THINK_DRAINAPPRAISALS(v->think, &praise, &criticism);
  for(int i = 0; i < praise; i++)
  {
    EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_PRAISE,
                     "the think loop heard praise in the last exchange");
  }
  for(int i = 0; i < criticism; i++)
  {
    EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_CRITICISM,
                     "the think loop heard criticism in the last exchange");
  }
  if(praise > 0 || criticism > 0)
  {
    v->innerdirty = TRUE;
  }

  /* Layer 5: the review's appraisal outcomes, drained
     from the think worker and fired here like the praise
     and criticism above - the frustration of a goal
     blocked for the third time, the joy and interest of
     an insight, the pride of a goal achieved (design v2
     section 3.3, the thoughts-and-goals source). */
  int frustrations = 0;
  int insights = 0;
  int goalsdone = 0;
  int promisesbroken = 0;
  THINK_DRAINGOALEVENTS(v->think, &frustrations, &insights, &goalsdone,
                        &promisesbroken);
  for(int i = 0; i < frustrations; i++)
  {
    EMOTION_RAISE(v->emotion, "frustration", 14.0,
                  "the review found a goal blocked for the third time");
  }
  for(int i = 0; i < insights; i++)
  {
    EMOTION_RAISE(v->emotion, "delight", 10.0,
                  "the review step found a new connection in his thoughts");
    EMOTION_RAISE(v->emotion, "curiosity", 10.0,
                  "the review step found a new connection in his thoughts");
    /* Step 5: an insight is the other event that quiets
       the curiosity drive (section 2.4) - a connection
       found is curiosity answered. */
    if(v->schedule)
    {
      SCHEDULE_DRIVEQUIET(v->schedule, SCHEDULE_DRIVE_CURIOSITY, 30.0);
    }
  }
  for(int i = 0; i < goalsdone; i++)
  {
    EMOTION_RAISE(v->emotion, "satisfaction", 14.0,
                  "a goal of his was achieved");
    /* Step 5: an achieved goal also settles the
       completion drive that pressed for it (section
       2.4: quieted by completions). */
    if(v->schedule)
    {
      SCHEDULE_DRIVEQUIET(v->schedule, SCHEDULE_DRIVE_COMPLETION, 40.0);
    }
  }
  for(int i = 0; i < promisesbroken; i++)
  {
    /* Step 4: a promise closed unkept appraises as
       disappointment (design v2 section 3.3, the goals
       source) - raised through its nuance for a failure
       of his own word: regret. */
    EMOTION_RAISE(v->emotion, "regret", 12.0,
                  "a promise of his was broken (the review closed it unkept)");
  }
  if(frustrations > 0 || insights > 0 || goalsdone > 0 || promisesbroken > 0)
  {
    v->innerdirty = TRUE;
  }

  BOOL peerpresent = FALSE;
  BOOL inconversation = FALSE;
  char presentnames[512];
  presentnames[0] = '\0';
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i])
    {
      peerpresent = TRUE;
      if(v->peerconversed[i])
      {
        inconversation = TRUE;
      }
      if(v->peername[i][0])
      {
        if(presentnames[0])
        {
          strncat(presentnames, ", ",
                  sizeof(presentnames) - strlen(presentnames) - 1);
        }
        strncat(presentnames, v->peername[i],
                sizeof(presentnames) - strlen(presentnames) - 1);
      }
    }
  }
  char emotionline[256];
  char bodyline[256];
  EMOTION_INVARS(v->emotion, emotionline, (int)sizeof(emotionline));
  BODY_INVARS(v->body, bodyline, (int)sizeof(bodyline));
  MEMORYSNAPSHOT snapshot;
  BRAIN_SNAPSHOT(v, &snapshot);

  /* Step 5: the resident weather - the tier in the think
     loop's own terms, a drive that crossed its level on
     this second's drive tick (posted once; the schedule
     re-arms it only after it falls back), and the day
     plan. The drive tick runs on the think step's clock:
     the drives are slow variables, and a second is their
     finest grain. The plan is recomposed here when the
     standing goal changes under it - the review moves
     goals on its own thread, and this ferried text is
     how the main thread learns of it. */
  int thinktier = THINK_TIER_AWAKE;
  if(v->resident && v->schedule)
  {
    if(v->schedule->tier == SCHEDULE_TIER_DOZING)
    {
      thinktier = THINK_TIER_DOZING;
    }
    else if(v->schedule->tier == SCHEDULE_TIER_SLEEPING)
    {
      thinktier = THINK_TIER_SLEEPING;
    }
    BOOL hasgoal = v->goalblock[0] != '\0';
    int crossed = SCHEDULE_DRIVETICK(v->schedule, 1.0, peerpresent, hasgoal,
                                     v->body->sleepneed);
    if(crossed >= 0 && !v->drivewishpending[0])
    {
      snprintf(v->drivewishpending, sizeof(v->drivewishpending), "%s",
               SCHEDULE_DRIVENAME(crossed));
      v->drivewishlevelnow = (int)SCHEDULE_DRIVELEVEL(v->schedule, crossed);
      E("brain: resident: the %s drive crossed its level (%d of 100) - "
        "a wish candidate for the think loop",
        v->drivewishpending, v->drivewishlevelnow);
    }
    if(v->memoryready)
    {
      char goaltop[512];
      THINK_TOPGOAL(v->think, goaltop, (int)sizeof(goaltop));
      if(strcmp(goaltop, v->plangoal) != 0)
      {
        BRAIN_PLANCOMPOSE(v, "the standing goal changed");
      }
    }
  }
  THINK_WEATHER(v->think, peerpresent, inconversation, v->generating,
                emotionline, bodyline, presentnames, &snapshot, thinktier,
                v->drivewishpending, v->drivewishlevelnow, v->plantext);
  v->drivewishpending[0] = '\0';
  THINK_GOALSLOT(v->think, v->goalblock, (int)sizeof(v->goalblock));
  THINK_SELFBLOCK(v->think, v->selfblock, (int)sizeof(v->selfblock));
}

/* Step 5 uses two step-4 helpers defined below (the
   living-room word and the gate's facts); they are
   named here so the resident section can stand with the
   think step it rides on. */
static BOOL BRAIN_LIVINGROOM(const char *key, const char *name);
static void BRAIN_FLOORFACTS(BRAIN *v, uint32_t speaker, FLOORFACTS *facts);

/* ---- Step 5: resident life -------------------------------------
   The day rhythm of design v1 section 9.1, extended by
   design v2 section 12 item 9, for a clone whose record
   says resident. The schedule module holds the numbers
   and the state; this section is the wiring: the tiers
   and their transitions, the walk home and the morning
   drift (movement intents only - Axon integrates, and
   the clone's own place is the schedule's dead-reckoned
   estimate, because Axon never sends a participant his
   own state), the day plan, and the wake - where
   consolidation's step 6 (section 4.5: the mood reset
   toward baseline, the drives' partial reset) lands,
   the layer-7 build having left it to this one.
   Everything here is existence-level in the logs: tiers,
   body numbers, drive levels - never thought content,
   and plan content only as counts and names of kinds. */

static int BRAIN_LOCALMINUTES(void)
{
  struct tm local;
  time_t nowsec = time(NULL);
  localtime_r(&nowsec, &local);
  return local.tm_hour * 60 + local.tm_min;
}

static void BRAIN_TIMEOFDAY(int minutes, char *buffer, int size)
{
  minutes %= 1440;
  if(minutes < 0)
  {
    minutes += 1440;
  }
  snprintf(buffer, (size_t)size, "%02d:%02d", minutes / 60, minutes % 60);
}

/* Set a tier, log the transition, and persist the day
   (the resident state rides BRAIN_INNERSAVE). */
static void BRAIN_RESIDENTSETTIER(BRAIN *v, int tier, const char *reason)
{
  int old = v->schedule->tier;
  if(old == tier)
  {
    return;
  }
  SCHEDULE_SETTIER(v->schedule, tier, BRAIN_NOW());
  E("brain: resident tier %s -> %s (%s)",
    SCHEDULE_TIERNAME(old), SCHEDULE_TIERNAME(tier), reason);
  BRAIN_INNERSAVE(v);
}

/* The day plan (design v2 sections 10 and 2.4): the
   sleep window, the standing goal the think loop's
   review currently puts first, and the strongest drive
   - composed on this thread from the ferried goal text
   and the schedule's numbers, and stored encrypted in
   the state store (kind dayplan) as the clone's own
   record of his day. Recomposed when the day turns: at
   the memory connect, at every wake, and whenever the
   top goal's text changes under him. The rendered text
   rides the think weather, so his idle thoughts know
   the plan they are biased by. */
static void BRAIN_PLANCOMPOSE(BRAIN *v, const char *reason)
{
  if(!v->resident || !v->memoryready)
  {
    return;
  }
  char goaltop[512];
  goaltop[0] = '\0';
  if(v->think)
  {
    THINK_TOPGOAL(v->think, goaltop, (int)sizeof(goaltop));
  }
  struct tm local;
  time_t nowsec = time(NULL);
  localtime_r(&nowsec, &local);
  char date[16];
  strftime(date, sizeof(date), "%Y-%m-%d", &local);

  int best = 0;
  double bestlevel = -1.0;
  for(int i = 0; i < SCHEDULE_DRIVECOUNT; i++)
  {
    double level = SCHEDULE_DRIVELEVEL(v->schedule, i);
    if(level > bestlevel)
    {
      bestlevel = level;
      best = i;
    }
  }
  char sleepbegin[8];
  char sleepend[8];
  BRAIN_TIMEOFDAY(v->sleepstart, sleepbegin, (int)sizeof(sleepbegin));
  BRAIN_TIMEOFDAY((v->sleepstart + v->sleepminutes) % 1440,
                  sleepend, (int)sizeof(sleepend));

  char plantext[1024];
  if(goaltop[0])
  {
    snprintf(plantext, sizeof(plantext),
             "Today's plan: sleep %s-%s. Your standing goal: %s "
             "Your strongest pull today is your %s drive (%.0f of 100).",
             sleepbegin, sleepend, goaltop,
             SCHEDULE_DRIVENAME(best), bestlevel);
  }
  else
  {
    snprintf(plantext, sizeof(plantext),
             "Today's plan: sleep %s-%s. No standing goal today. "
             "Your strongest pull today is your %s drive (%.0f of 100).",
             sleepbegin, sleepend,
             SCHEDULE_DRIVENAME(best), bestlevel);
  }

  cJSON *json = cJSON_CreateObject();
  if(json)
  {
    cJSON_AddStringToObject(json, "date", date);
    cJSON_AddNumberToObject(json, "sleepstart", (double)v->sleepstart);
    cJSON_AddNumberToObject(json, "sleepminutes", (double)v->sleepminutes);
    cJSON_AddStringToObject(json, "goal", goaltop);
    cJSON_AddStringToObject(json, "drive", SCHEDULE_DRIVENAME(best));
    cJSON_AddNumberToObject(json, "drivelevel", bestlevel);
    cJSON_AddStringToObject(json, "plantext", plantext);
    char *printed = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if(printed)
    {
      if(!MEMORY_STATESET(v->memory, "dayplan", printed))
      {
        E("brain: the day plan could not be stored");
      }
      free(printed);
    }
  }
  snprintf(v->plantext, sizeof(v->plantext), "%s", plantext);
  snprintf(v->plangoal, sizeof(v->plangoal), "%s", goaltop);
  snprintf(v->plandate, sizeof(v->plandate), "%s", date);
  E("brain: day plan written (%s; sleep %s-%s, standing goal %s, "
    "strongest drive %s)",
    reason, sleepbegin, sleepend, goaltop[0] ? "named" : "none",
    SCHEDULE_DRIVENAME(best));
}

/* The morning drift of design v2 section 10: on waking,
   a resident clone drifts to the living room - a
   proposal like any other, judged by the decide step
   (FLOORACT_PROPOSAL: initiation belongs to the social
   and resident autonomy levels, and a clone at a known
   zero balance rests). The section's spoken greeting is
   not built: no greeting text exists anywhere in the
   design or the configuration to speak it with, and
   this build does not invent one - the build log says
   so. The room is the map's: a room whose key is
   "living", by the same word the chatter rule reads. */
static void BRAIN_DRIFT(BRAIN *v)
{
  if(!v->resident || !v->schedule->hasplace)
  {
    return;
  }
  int room = 0;
  double cx = 0.0;
  double cz = 0.0;
  BOOL found = FALSE;
  int roomcount = WORLDMODEL_ROOMCOUNT(v->world);
  for(int i = 1; i <= roomcount; i++)
  {
    if(BRAIN_LIVINGROOM(WORLDMODEL_ROOMKEY(v->world, i),
                        WORLDMODEL_ROOMNAME(v->world, i)) &&
        WORLDMODEL_ROOMCENTRE(v->world, i, &cx, &cz))
    {
      room = i;
      found = TRUE;
      break;
    }
  }
  if(!found)
  {
    return;
  }
  if(fabs(cx - v->schedule->estx) < 0.6 && fabs(cz - v->schedule->estz) < 0.6)
  {
    return; /* he wakes already where the drift would take him */
  }
  FLOORFACTS facts;
  BRAIN_FLOORFACTS(v, 0, &facts);
  FLOOROUTCOME outcome;
  int verdict = FLOOR_DECIDE(v->floor, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                             &facts, BRAIN_NOW(), &outcome);
  if(verdict != FLOOR_ALLOW)
  {
    E("brain: resident: the morning drift to %s was not taken up "
      "(decide step: %s)", WORLDMODEL_ROOMNAME(v->world, room),
      outcome.reason);
    return;
  }
  if(SCHEDULE_WALKTO(v->schedule, cx, cz, SCHEDULE_WALK_VISIT))
  {
    E("brain: resident: the morning drift takes him to %s "
      "(a proposal the decide step allowed)",
      WORLDMODEL_ROOMNAME(v->world, room));
  }
}

/* The wake, from whichever door it comes - the night's
   end, a visitor entering the world, or a restart that
   finds the night already over. Consolidation's step 6
   lands here (design v2 section 4.5): the mood resets
   most of the way toward baseline and the drives reset
   partially - rest mirrors the sleepneed the night
   itself settled - and the day is replanned before
   anything else happens. */
static void BRAIN_RESIDENTWAKE(BRAIN *v, const char *reason)
{
  double slept = BRAIN_NOW() - v->schedule->tierat;
  if(slept < 0.0)
  {
    slept = 0.0;
  }
  BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_AWAKE, reason);
  FLOOR_SETAUTONOMY(v->floor, v->cloneautonomy);
  v->lastactivityat = BRAIN_NOW();
  SCHEDULE_STOPWALK(v->schedule);
  BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_IDLE);
  EMOTION_SLEEPRESET(v->emotion);
  SCHEDULE_DRIVESRESET(v->schedule);
  E("brain: resident: he wakes (%s) after %.0f s in the tier - energy %.1f, "
    "sleepneed %.1f; the mood reset toward baseline and the drives halved "
    "ride with the wake (consolidation step 6)",
    reason, slept, v->body->energy, v->body->sleepneed);
  v->innerdirty = TRUE;
  BRAIN_INNERSAVE(v);
  BRAIN_PLANCOMPOSE(v, "the wake");
  BRAIN_DRIFT(v);
}

/* The resident state at the memory connect: the tier
   and place the store remembered (BRAIN_INNERSAVE rides
   them along). Read BEFORE BRAIN_INNERLOAD, so the
   inner load can settle the off-time through the right
   tick - a clone who was asleep when his process
   stopped was asleep while it was off. */
static void BRAIN_RESIDENTLOAD(BRAIN *v)
{
  if(!v->resident)
  {
    return;
  }
  char *plain = NULL;
  int got = MEMORY_STATEGET(v->memory, "residentstate", &plain);
  if(got == 1)
  {
    SCHEDULE_DESERIALISE(v->schedule, plain);
    free(plain);
    v->resumedtier = v->schedule->tier;
    v->resumedsleep = v->schedule->tier == SCHEDULE_TIER_SLEEPING;
    E("brain: resident state loaded: the day resumes in tier %s at "
      "(%.1f, %.1f)", SCHEDULE_TIERNAME(v->schedule->tier),
      v->schedule->estx, v->schedule->estz);
  }
  else if(got < 0)
  {
    E("brain: the stored resident state does not decrypt; the day starts awake");
  }
  else
  {
    E("brain: resident state: a fresh day (nothing stored yet)");
  }
}

/* The resident step, once a second of main-loop time:
   the doze clock, the tier transitions, the walk's
   intents and estimate, and the plan's freshness. A
   plan he follows loosely: conversation outranks it at
   every point - the walk home waits for the world to
   empty, sleep waits for the last visitor, and a
   visitor's arrival is the day's own event, not an
   interruption of it. */
static void BRAIN_RESIDENTSTEP(BRAIN *v)
{
  if(!v->resident || !v->welcomed || !v->schedule->hasplace)
  {
    return;
  }
  double now = BRAIN_NOW();
  BOOL empty = TRUE;
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i])
    {
      empty = FALSE;
      break;
    }
  }
  /* Present WITH him: a peer in his own room, by the
     world model's word (outdoors is a room too, number
     0 - two people outdoors are together). The tier
     table's "nobody present" for dozing is this
     presence, not the reality's roll: its own wake list
     (his name spoken in a transcript) is only reachable
     if someone present elsewhere in the world does not
     hold him awake. Sleep and the walk home keep the
     stricter word - the world empty, as section 9.1
     says of the night. */
  int selfroom = WORLDMODEL_SELFROOM(v->world);
  BOOL roommate = FALSE;
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i] &&
        WORLDMODEL_PARTICIPANTROOM(v->world, v->peerid[i]) == selfroom)
    {
      roommate = TRUE;
      break;
    }
  }
  if(v->residentlast == 0.0)
  {
    v->residentlast = now;
    v->lastroommateat = now;
    v->lastactivityat = now;
    if(empty)
    {
      v->lastpeerat = now;
    }
    return;
  }
  double elapsed = now - v->residentlast;
  if(elapsed < 1.0)
  {
    return;
  }
  v->residentlast = now;
  if(roommate)
  {
    v->lastroommateat = now;
  }

  if(!empty)
  {
    v->lastpeerat = now;
  }
  int minutes = BRAIN_LOCALMINUTES();
  BOOL insleep = SCHEDULE_INSLEEP(v->schedule, minutes);
  BOOL inwinddown = SCHEDULE_INWINDDOWN(v->schedule, minutes);
  int tier = v->schedule->tier;

  if(tier == SCHEDULE_TIER_SLEEPING)
  {
    if(!insleep)
    {
      BRAIN_RESIDENTWAKE(v, "the sleep window ended");
    }
    return;
  }

  if(tier == SCHEDULE_TIER_AWAKE || tier == SCHEDULE_TIER_DOZING)
  {
    if(inwinddown || insleep)
    {
      /* The evening turns: autonomy drops to silent
         (section 6.4's night modifier), and the walk
         home begins below, once the world is empty. */
      FLOOR_SETAUTONOMY(v->floor, "silent");
      BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_WINDDOWN,
                            inwinddown ? "the wind-down window opened"
                                       : "the night opened with him still up");
      tier = SCHEDULE_TIER_WINDDOWN;
    }
    else if(tier == SCHEDULE_TIER_AWAKE && !roommate &&
            now - v->lastroommateat >= (double)v->dozeafterseconds &&
            now - v->lastactivityat >= (double)v->dozeafterseconds)
    {
      /* Dozing happens where he is (section 9.1: waking
         in her chair) - he sits where he stands. The
         tier's own entry words: nobody present (with
         him, above) and idle - no text reached him for
         the same span. */
      BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_SIT);
      BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_DOZING,
                            "nobody with him, and quiet, for a while");
      tier = SCHEDULE_TIER_DOZING;
    }
  }

  if(tier == SCHEDULE_TIER_WINDDOWN)
  {
    if(!inwinddown && !insleep)
    {
      /* The night passed without sleep - visitors
         stayed past it. The day simply resumes. */
      FLOOR_SETAUTONOMY(v->floor, v->cloneautonomy);
      BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_AWAKE,
                            "the night passed without sleep");
      tier = SCHEDULE_TIER_AWAKE;
    }
    else if(empty && !v->generating)
    {
      if(!SCHEDULE_ATHOME(v->schedule) && !v->schedule->walking)
      {
        if(SCHEDULE_WALKTO(v->schedule, v->schedule->homex,
                           v->schedule->homez, SCHEDULE_WALK_REST))
        {
          E("brain: resident: the wind-down walks him home to his rest place");
        }
      }
      if(insleep && SCHEDULE_ATHOME(v->schedule) && !v->schedule->walking)
      {
        /* The night's door: seated at his rest place,
           silent from here - the shown-resting form of
           section 9.1's steward choice. */
        memset(v->sleeplines, 0, sizeof(v->sleeplines));
        BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_SIT);
        E("brain: resident: he sleeps - energy %.1f, sleepneed %.1f "
          "at the night's start", v->body->energy, v->body->sleepneed);
        BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_SLEEPING,
                              "the night opened, the world empty, at his rest place");
        tier = SCHEDULE_TIER_SLEEPING;
      }
    }
  }

  /* The walk itself: one intent a second, the estimate
     integrated from the intents sent - Axon integrates
     the same numbers authoritatively on its side and
     never reports his own state back, so the estimate
     is the brain's only word on where he stands. */
  if(v->schedule->walking)
  {
    double heading = 0.0;
    BOOL moving = FALSE;
    int kind = v->schedule->targetkind;
    BOOL arrived = SCHEDULE_WALKSTEP(v->schedule, elapsed, &heading, &moving);
    if(moving)
    {
      BRAIN_SENDINTENT(v, 0, 1, (float)heading, BUSPACKAGESTATE_WALK);
      WORLDMODEL_SELFMOVE(v->world, v->schedule->estx, 0.0, v->schedule->estz);
    }
    if(arrived)
    {
      BRAIN_SENDINTENT(v, 0, 0, (float)heading, BUSPACKAGESTATE_IDLE);
      WORLDMODEL_SELFMOVE(v->world, v->schedule->estx, 0.0, v->schedule->estz);
      E("brain: resident: arrived (walk %s) at (%.1f, %.1f)",
        kind == SCHEDULE_WALK_REST ? "home" : "drift",
        v->schedule->estx, v->schedule->estz);
    }
  }
}

/* Hybrid retrieval for one new turn (design v2 section
   5.3), run at the prompt-assembly moment: the query is
   the new text plus the current feeling. Fills
   v->recallblock with the rendered recalls (empty when
   nothing surfaces) and logs the count, the top score,
   the time it took, and one line per recalled memory with
   its five score components. Since section 5A the block
   is no longer rendered into the conversation prompt -
   retrieval's customer is the thinker - but the run,
   its log lines and its embedding metering are exactly
   as they were. */
static void BRAIN_RECALL(BRAIN *v, int index)
{
  v->recallblock[0] = '\0';
  if(!v->memoryready)
  {
    return;
  }
  uint32_t speaker = v->speaker[index];
  double started = BRAIN_NOW();

  /* The query's feeling: the strongest live feeling's
     main, or the mood's main when nothing is live. */
  char querymain[64] = "";
  char nuance[64] = "";
  int intensity = 0;
  if(EMOTION_STRONGEST(v->emotion, nuance, (int)sizeof(nuance), &intensity))
  {
    int nuanceindex = EMOTION_NUANCEFIND(nuance);
    if(nuanceindex >= 0)
    {
      snprintf(querymain, sizeof(querymain), "%s", EMOTION_NUANCEMAINNAME(nuanceindex));
    }
  }
  if(!querymain[0])
  {
    int moodintensity = 0;
    EMOTION_MOODSTRONGEST(v->emotion, querymain, (int)sizeof(querymain), &moodintensity);
  }
  int valence = EMOTION_VALENCE(v->emotion);

  int dimension = 0;
  const float *queryvector = NULL;
  if(BRAIN_EMBED(v, v->text[index], v->embedvector, &dimension, "the recall query embedding"))
  {
    queryvector = v->embedvector;
  }

  MEMORYRECALL recalls[20];
  int top = v->recalltop;
  if(top > 20)
  {
    top = 20;
  }
  int count = MEMORY_RECALL(v->memory, v->text[index], queryvector, dimension,
                            v->embedmodel, querymain, valence,
                            v->recallcandidates, top, v->recallweights, recalls);
  int ms = (int)((BRAIN_NOW() - started) * 1000.0);
  if(count < 0)
  {
    E("brain: recall for participant %u failed; continuing without memories", speaker);
    return;
  }
  E("brain: recall: %d %s surfaced for participant %u (top score %.2f, %d ms)",
    count, count == 1 ? "memory" : "memories", speaker,
    count > 0 ? recalls[0].score : 0.0, ms);
  if(count == 0)
  {
    return;
  }
  size_t used = 0;
  used += (size_t)snprintf(v->recallblock + used, sizeof(v->recallblock) - used,
                           "Things I remember that may matter now:\n");
  for(int i = 0; i < count; i++)
  {
    E("brain: recall: experience %lld score %.2f (vector %.2f, emotion %.2f, keyword %.2f, "
      "importance %.2f, recency %.2f)",
      recalls[i].id, recalls[i].score, recalls[i].vector, recalls[i].emotion,
      recalls[i].keyword, recalls[i].importance, recalls[i].recency);
    /* The excerpt: the visit's turns flattened to one
       line, so the rendering stays a compact block. */
    char excerpt[MEMORY_RECALLTEXT];
    snprintf(excerpt, sizeof(excerpt), "%s", recalls[i].text);
    for(char *p = excerpt; *p; p++)
    {
      if(*p == '\n' || *p == '\r')
      {
        *p = ' ';
      }
    }
    char date[16] = "";
    snprintf(date, sizeof(date), "%.10s", recalls[i].createdat);
    if(strcmp(recalls[i].lifeowner, "original") == 0)
    {
      /* V2 layer 8: an inherited memory is rendered as
         what it is - the given life, from the biography,
         with its certainty and its own date - never
         dressed as the clone's own (design v2 section
         4.7: the seam stays visible in the prompt too). */
      char eventdata[16] = "";
      snprintf(eventdata, sizeof(eventdata), "%.10s", recalls[i].eventtime);
      used += (size_t)snprintf(v->recallblock + used, sizeof(v->recallblock) - used,
                               "- (the life I was given, from the biography, %s, %s) %s\n",
                               recalls[i].certainty[0] ? recalls[i].certainty : "stated",
                               eventdata, excerpt);
    }
    else
    {
      used += (size_t)snprintf(v->recallblock + used, sizeof(v->recallblock) - used,
                               "- (my own life, %s, %s) %s\n",
                               recalls[i].origin, date, excerpt);
    }
    if(used >= sizeof(v->recallblock) - 1)
    {
      break;
    }
  }
}

/* The post-welcome setup of step 3, attempted from
   BRAIN_TICK until it lands: clone record, balance, memory
   (connect + canary + history load), metering. Any failure
   leaves memoryready false and the clone silent - no
   memory, no conversation - and the tick retries. */
/* V2 layer 6: fetch the world's published map geometry
   once, in the step-3 setup where the API client lives,
   and take it into the world model. A world without a
   published map is a fact about the world, not a failure:
   the model runs mapless and its rendering simply has no
   room names. A failed fetch is not retried in this
   layer - the map is static world data, and the setup's
   own retries are for the memory the clone cannot
   converse without. */
static void BRAIN_MAPFETCH(BRAIN *v)
{
  if(v->mapfetched || !v->api || v->worldid <= 0)
  {
    return;
  }
  v->mapfetched = TRUE;
  char *geometry = NULL;
  char hash[128] = "";
  char message[256];
  int result = YVONTAAPI_MAPGEOMETRY(v->api, v->worldid, v->maphash,
                                     &geometry, hash, (int)sizeof(hash),
                                     message, (int)sizeof(message));
  if(result == 1 && geometry)
  {
    snprintf(v->maphash, sizeof(v->maphash), "%.79s", hash);
    WORLDMODEL_MAPLOAD(v->world, v->worldid, geometry, v->maphash);
    free(geometry);
  }
  else if(result == 0)
  {
    E("brain: the world map is unchanged since the last fetch");
  }
  else
  {
    E("brain: no world map (%s); the world model runs without one", message);
  }
}

static void BRAIN_MEMORYCONNECT(BRAIN *v)
{
  if(!v->api)
  {
    v->api = YVONTAAPI_CREATE(v->apibaseurl, v->apikey, v->userid);
    if(!v->api)
    {
      E("brain: could not create the api client; step 3 setup postponed");
      return;
    }
  }

  if(!v->clonefetched)
  {
    YVONTAAPICLONE clone;
    char message[256];
    if(!YVONTAAPI_CLONEGET(v->api, &clone, message, (int)sizeof(message)))
    {
      E("brain: clone record fetch failed (%s); step 3 setup postponed", message);
      return;
    }
    v->clonefetched = TRUE;
    E("brain: clone record fetched: id %lld, name '%s', owner %lld, world %lld, "
      "consentcloud %s, status %s (voice fields are metadata only)",
      clone.id, clone.name, clone.ownerid, clone.worldid,
      clone.consentcloud, clone.status);
    /* Step 5: the resident flag scopes the day rhythm
       (design v1 section 9.1: the lifecycle is a resident
       clone's). Learned once, here, with the rest of the
       record; a non-resident clone never runs a tier. */
    v->resident = clone.resident;
    v->residentknown = TRUE;
    if(v->resident)
    {
      E("brain: this clone is resident: the day rhythm runs (v1 step 5)");
    }
    else
    {
      E("brain: this clone is not resident: no day rhythm runs");
    }
    if(clone.id != v->dbid)
    {
      E("brain: warning: the api clone id %lld differs from the welcome id %lld; "
        "the memory database follows the welcome id", clone.id, v->dbid);
    }
    long long balance = 0;
    if(YVONTAAPI_BALANCE(v->api, &balance, message, (int)sizeof(message)))
    {
      v->balance = balance;
      v->balanceknown = TRUE;
      E("brain: api balance %lld credits", balance);
    }
    else
    {
      E("brain: balance check failed (%s); the balance stays unknown until a recheck lands",
        message);
    }
  }

  /* V2 layer 6: the world's map, fetched once through
     this same API client, for the welcome's world. */
  BRAIN_MAPFETCH(v);

  MEMORY *memory = MEMORY_CREATE(v->memoryhost, v->memoryport, v->memoryuser,
                                 v->memorypassword, v->memorykey, v->dbid);
  if(!memory)
  {
    E("brain: memory is not available; not conversing (no memory, no conversation). Retrying.");
    return;
  }
  if(!MEMORY_CANARY(memory))
  {
    MEMORY_DESTROY(memory);
    E("brain: memory key check failed; not conversing (no memory, no conversation). Retrying.");
    return;
  }

  /* The metering sender gets its own handle: one handle,
     one thread. */
  MEMORY *sendermemory = MEMORY_CREATE(v->memoryhost, v->memoryport, v->memoryuser,
                                       v->memorypassword, v->memorykey, v->dbid);
  if(!sendermemory || !MEMORY_CANARY(sendermemory))
  {
    MEMORY_DESTROY(sendermemory);
    MEMORY_DESTROY(memory);
    E("brain: the metering memory connection failed; not conversing. Retrying.");
    return;
  }

  MEMORYTURN turns[BRAIN_HISTORYTURNS];
  int loaded = MEMORY_HISTORYLOAD(memory, turns, BRAIN_HISTORYTURNS);
  if(loaded < 0)
  {
    MEMORY_DESTROY(sendermemory);
    MEMORY_DESTROY(memory);
    E("brain: the stored history does not decrypt; not conversing. Retrying.");
    return;
  }
  v->historycount = 0;
  for(int i = 0; i < loaded; i++)
  {
    BRAIN_HISTORYADD(v, turns[i].role, turns[i].name, turns[i].text);
  }
  E("brain: history loaded: %d turn(s) from local memory", loaded);

  /* V2 layer 8: the timeline backfill - experiences the
     earlier layers wrote have no spine entries yet; the
     spine is an index over the records, so rebuilding
     it here, once, loses nothing (idempotent: entries
     that exist are left standing). */
  int backfilled = MEMORY_TIMELINEBACKFILL(memory);
  if(backfilled > 0)
  {
    E("brain: timeline backfilled: %d spine entries written for earlier experiences", backfilled);
  }

  v->metering = METERING_CREATE(sendermemory, v->api, v->dbid, v->balance, v->balanceknown);
  if(!v->metering)
  {
    MEMORY_DESTROY(sendermemory);
    MEMORY_DESTROY(memory);
    E("brain: metering could not start; not conversing. Retrying.");
    return;
  }

  /* V2 layer 4: the think loop, on its own memory handle
     like the metering sender (one handle, one thread). It
     starts only when the Cortex route is live: thoughts
     live nowhere but the encrypted store (decision 1), so
     without a model there is nothing to think with, and
     without the store nowhere private to put a thought. A
     failure here degrades thinking only - the conversation
     continues. */
  if(v->cortex)
  {
    MEMORY *thinkmemory = MEMORY_CREATE(v->memoryhost, v->memoryport, v->memoryuser,
                                        v->memorypassword, v->memorykey, v->dbid);
    if(!thinkmemory || !MEMORY_CANARY(thinkmemory))
    {
      MEMORY_DESTROY(thinkmemory);
      E("brain: the think memory connection failed; the think loop stays off, the conversation continues");
    }
    else
    {
      const char *thinkmodel = v->thinkmodel[0] ? v->thinkmodel : v->llmmodel;
      v->think = THINK_CREATE(v->cortexbaseurl, v->cortexapikey, thinkmodel,
                              v->embedmodel, v->llmroute, v->thinktickseconds,
                              v->thinkidleseconds, v->thinkbudgetperhour,
                              v->thinkmaxperconversation, v->thinkmaxtokens,
                              v->consolidationbudgetpernight, v->thinkdroomstart,
                              v->thinkdroomminutes, thinkmemory, v->metering,
                              v->dbid, v->name, v->worldid,
                              v->biographypath);
      if(v->think)
      {
        v->thinkmemory = thinkmemory;
        THINK_START(v->think);
      }
      else
      {
        MEMORY_DESTROY(thinkmemory);
      }
    }
  }
  else
  {
    E("brain: no cortex route; the think loop stays off");
  }

  v->memory = memory;
  v->sendermemory = sendermemory;
  v->memoryready = TRUE;
  /* Step 5: the resident state loads before the inner
     state, so the inner load settles the off-time
     through the right tick; the day plan is composed
     once both stand. */
  BRAIN_RESIDENTLOAD(v);
  BRAIN_INNERLOAD(v);
  if(v->resident)
  {
    BRAIN_PLANCOMPOSE(v, "the memory connect");
    if(!v->resumedsleep && v->schedule->tier == SCHEDULE_TIER_AWAKE)
    {
      /* A daytime start is a morning too (design v2
         section 10 opens the day with the drift): the
         proposal runs here, once, beside the plan. */
      BRAIN_DRIFT(v);
    }
    if(v->resumedsleep)
    {
      if(SCHEDULE_INSLEEP(v->schedule, BRAIN_LOCALMINUTES()))
      {
        /* A restart inside the night: he resumes
           sleeping where he lies - seated at his rest
           place, silent, the droom's pending work still
           the think loop's own persisted business. */
        SCHEDULE_SETTIER(v->schedule, SCHEDULE_TIER_SLEEPING, BRAIN_NOW());
        memset(v->sleeplines, 0, sizeof(v->sleeplines));
        BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_SIT);
        E("brain: resident: the restart found him asleep and the night "
          "is still open - he resumes sleeping at his rest place");
        BRAIN_INNERSAVE(v);
      }
      else
      {
        BRAIN_RESIDENTWAKE(v, "the night ended while the process was off");
      }
    }
    else if(v->schedule->tier != SCHEDULE_TIER_AWAKE)
    {
      /* Dozing and winding down are postures of a
         running evening; a restarted day starts awake
         wherever the store left him standing. */
      SCHEDULE_SETTIER(v->schedule, SCHEDULE_TIER_AWAKE, BRAIN_NOW());
      E("brain: resident: the remembered tier was %s; a restarted day "
        "starts awake", SCHEDULE_TIERNAME(v->resumedtier));
    }
  }
  E("brain: step 3 live: clone record, memory and metering on (%lld usage report(s) pending in the outbox)",
    MEMORY_OUTBOXCOUNT(memory));
}

/* Poll the metering thread's balance cache: log changes,
   and lift the wind-down when credits come back. The
   wind-down itself engages in BRAIN_REPLY, on the next
   turn, so an in-flight generation always finishes. */
static void BRAIN_BALANCESTEP(BRAIN *v)
{
  if(!v->metering)
  {
    return;
  }
  long long balance = 0;
  if(!METERING_BALANCE(v->metering, &balance))
  {
    return;
  }
  if(v->balanceknown && balance == v->balance)
  {
    return;
  }
  v->balance = balance;
  v->balanceknown = TRUE;
  E("brain: api balance is now %lld credits", balance);
  if(balance > 0 && v->gracesent)
  {
    v->gracesent = FALSE;
    v->quietlogged = FALSE;
    E("brain: the balance is positive again; the clone speaks again");
  }
}

/* The reply guard, on the conversation path only (the
   think and biography paths have their own sentence
   callbacks and are not filtered): a small model still
   narrates stage directions even with the first-person
   conversation block in the prompt - Gandhi's spoken
   answer to a visitor was once literally "(I sit up
   straight, my eyes locking onto Marlon Dimaunahan's,
   and I speak in a normal, conversational tone)". What
   is spoken must be words, so a sentence that is nothing
   but a stage direction never reaches Axon, the history
   or the memory:
     - a sentence entirely wrapped in ( ... ) is dropped;
     - a sentence entirely wrapped in * ... * is dropped;
     - a leading ( ... ) or * ... * segment at the very
       start of a sentence is dropped, the spoken text
       after it is kept;
     - brackets inside a spoken sentence are his own
       words and stay ("Truth (satyagraha) is what I
       live by." is untouched).
   An unmatched opener is no segment at all: the sentence
   is kept as it came. The cleaned sentence lands in out;
   an empty out means the sentence was only stage
   directions. Unmarked narration in plain sentences is
   not caught here - this guard only removes the marked
   form. */
static void BRAIN_STRIPSENTENCE(const char *sentence, char *out, size_t outsize)
{
  char work[BRAIN_SENTENCECAP];
  snprintf(work, sizeof(work), "%s", sentence);
  const char *start = work;
  for(;;)
  {
    while(*start == ' ' || *start == '\t' || *start == '\n' || *start == '\r')
    {
      start++;
    }
    size_t len = strlen(start);
    while(len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t' ||
                       start[len - 1] == '\n' || start[len - 1] == '\r'))
    {
      len--;
    }
    if(len == 0)
    {
      out[0] = '\0';
      return;
    }
    if(start[0] == '(')
    {
      int depth = 0;
      size_t close = 0;
      BOOL found = FALSE;
      for(size_t i = 0; i < len; i++)
      {
        if(start[i] == '(')
        {
          depth++;
        }
        else if(start[i] == ')')
        {
          depth--;
          if(depth == 0)
          {
            close = i;
            found = TRUE;
            break;
          }
        }
      }
      if(!found)
      {
        break;
      }
      if(close == len - 1)
      {
        out[0] = '\0';
        return;
      }
      start += close + 1;
      continue;
    }
    if(start[0] == '*')
    {
      size_t close = 0;
      BOOL found = FALSE;
      for(size_t i = 1; i < len; i++)
      {
        if(start[i] == '*')
        {
          close = i;
          found = TRUE;
          break;
        }
      }
      if(!found)
      {
        break;
      }
      if(close == len - 1)
      {
        out[0] = '\0';
        return;
      }
      start += close + 1;
      continue;
    }
    break;
  }
  size_t len = strlen(start);
  while(len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t' ||
                     start[len - 1] == '\n' || start[len - 1] == '\r'))
  {
    len--;
  }
  if(len >= outsize)
  {
    len = outsize - 1;
  }
  memcpy(out, start, len);
  out[len] = '\0';
}

/* One generated sentence, from the worker thread: run it
   past the reply guard, queue what is spoken for the
   main loop to send, and keep the full reply text for
   the history. A sentence the guard empties is counted
   in gendropped and goes nowhere - not to Axon, not to
   the history, not to the memory. Nothing here touches
   the Axon client - that stays on the main thread. */
static void BRAIN_ONSENTENCE(void *owner, const char *sentence)
{
  BRAIN *v = (BRAIN *)owner;
  char spoken[BRAIN_SENTENCECAP];
  BRAIN_STRIPSENTENCE(sentence, spoken, sizeof(spoken));
  pthread_mutex_lock(&v->genlock);
  if(spoken[0] == '\0')
  {
    v->gendropped++;
    pthread_mutex_unlock(&v->genlock);
    return;
  }
  if(v->genqueuecount < BRAIN_MAXQUEUESENTENCES)
  {
    int tail = (v->genqueuehead + v->genqueuecount) % BRAIN_MAXQUEUESENTENCES;
    snprintf(v->genqueue[tail], sizeof(v->genqueue[tail]), "%s", spoken);
    v->genqueuecount++;
  }
  size_t used = strlen(v->genreply);
  if(used > 0 && used + 1 < sizeof(v->genreply))
  {
    v->genreply[used++] = ' ';
    v->genreply[used] = '\0';
  }
  size_t room = sizeof(v->genreply) - used - 1;
  size_t add = strlen(spoken);
  if(add > room)
  {
    add = room;
  }
  memcpy(v->genreply + used, spoken, add);
  v->genreply[used + add] = '\0';
  pthread_mutex_unlock(&v->genlock);
}

static void *BRAIN_GENTHREAD(void *arg)
{
  BRAIN *v = (BRAIN *)arg;
  int status = CORTEX_CHAT(v->cortex, v->genmessages, v->genmessagecount,
                           BRAIN_ONSENTENCE, v);
  pthread_mutex_lock(&v->genlock);
  v->genstatus = status;
  /* Step 3: Ollama's token counts ride along for the
     metering of this reply (both 0 when the stream ended
     without its final object - nothing to meter then). */
  v->genprompttokens = v->cortex->prompttokens;
  v->genevaltokens = v->cortex->evaltokens;
  v->gendone = TRUE;
  pthread_mutex_unlock(&v->genlock);
  return NULL;
}

/* Section 5A: copy at most maxlines whole lines of a
   rendered block into out. The stage is a small room:
   a block the thinker maintains may be long, but only
   its first lines stand beside the persona in the
   conversation prompt. The block itself is untouched -
   this only bounds what is served. A maxlines of 0
   serves nothing. */
static void BRAIN_STAGELINES(const char *block, int maxlines,
                             char *out, size_t outsize)
{
  out[0] = '\0';
  if(!block || maxlines <= 0 || outsize < 2)
  {
    return;
  }
  int lines = 0;
  size_t used = 0;
  const char *p = block;
  while(*p && lines < maxlines)
  {
    const char *newline = strchr(p, '\n');
    size_t length = newline ? (size_t)(newline - p) + 1 : strlen(p);
    if(used + length >= outsize)
    {
      length = outsize - used - 1;
    }
    if(length == 0)
    {
      break;
    }
    memcpy(out + used, p, length);
    used += length;
    out[used] = '\0';
    if(!newline)
    {
      break;
    }
    lines++;
    p = newline + 1;
  }
  while(used > 0 && out[used - 1] == '\n')
  {
    out[--used] = '\0';
  }
}

/* Assemble the prompt for one turn into v->genmessages:
   the system message (persona + the clone's own name + who
   it is talking with), the session history, and the new
   text. A snapshot: the worker thread reads it while the
   main loop keeps living. Section 5A made the prompt the
   stage: the persona (the identity card's seed) with
   the cardfacts anchor facts directly under it, the
   invars, at most stagemaxlines lines of the self block,
   the world and goal renderings as before - and only the
   last stagemaxturns turns of the history, however much
   of it is loaded. Raw recalled experiences no longer
   stand here at all: retrieval (section 5) still runs at
   the turn's start and still logs and meters exactly as
   before, but its customer is the thinker now, not the
   conversation. */
static void BRAIN_BUILDREQUEST(BRAIN *v, int index)
{
  uint32_t speaker = v->speaker[index];
  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));

  /* Sources are copied to locals first: the message array
     lives in the same struct as the history and the speaker
     text, and the copies also freeze the snapshot. */
  char clonename[128];
  char persona[1024];
  char cardfacts[1024];
  char usertext[BRAIN_TEXTCAP];
  snprintf(clonename, sizeof(clonename), "%s", v->name);
  snprintf(persona, sizeof(persona), "%s", v->persona);
  snprintf(cardfacts, sizeof(cardfacts), "%s", v->cardfacts);
  snprintf(usertext, sizeof(usertext), "%s", v->text[index]);

  int count = 0;
  CORTEXMESSAGE *system = &v->genmessages[count++];
  snprintf(system->role, sizeof(system->role), "system");
  system->content[0] = '\0';
  size_t used = 0;
  if(persona[0])
  {
    used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                             "%s\n", persona);
  }

  /* Section 5A, the card's second half: the anchor facts
     of the cardfacts config key, standing directly under
     the persona under their own heading. They belong to
     the stage itself, not to the self block, so
     stagemaxlines never trims them; the thinker does not
     write them - Dirk (or the panel) does, in the config.
     Proven on Dirk's real Cortex, 2026-12-22: a card with
     a few true anchor facts stopped the model inventing
     the clone's own history (Brandon Cole told how Cole
     Air began - the cancelled flight, the blackboard,
     the sold seats - only once the facts stood here).
     The heading is Brains' own; a value that already
     opens with it is served as it stands. */
  if(cardfacts[0])
  {
    const char *prefix = "What I know about myself: ";
    size_t prefixlength = strlen(prefix);
    size_t room = used < sizeof(system->content)
                  ? sizeof(system->content) - used : 0;
    int written = 0;
    if(room > 1)
    {
      if(strncmp(cardfacts, prefix, prefixlength) == 0)
      {
        written = snprintf(system->content + used, room, "%s\n", cardfacts);
      }
      else
      {
        written = snprintf(system->content + used, room, "%s%s\n",
                           prefix, cardfacts);
      }
    }
    if(written < 0)
    {
      written = 0;
    }
    if((size_t)written >= room)
    {
      /* The facts did not fit whole in what is left of
         the system message: what landed stays (snprintf
         cut it cleanly at the buffer's end), the stage
         goes on without the tail, and the warning sounds
         once - the card is Dirk's to shorten, never a
         reason to stop talking. */
      used = sizeof(system->content) - 1;
      if(!v->cardfactswarned)
      {
        v->cardfactswarned = TRUE;
        E("brain: cardfacts is too long for the prompt; its tail was cut - shorten the cardfacts line in the config");
      }
    }
    else
    {
      used += (size_t)written;
    }
  }
  if(clonename[0])
  {
    used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                             "My name is %s.\n", clonename);
  }
  used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                           "I am in a real conversation with %s. I speak as myself, the way people talk together. I do not describe my surroundings or my feelings like a story; I am in this conversation, not narrating it.\nWhen the question is small, my answer is small and to the point, without filler. When a matter deserves more room, I take it, in my own way.\nI never write stage directions. Nothing I send stands between brackets or asterisks describing what I do; every word I send is a word I speak aloud.", speakername);

  /* V2 layer 2: the invars lines of design v2 section
     4.4 - the emotion/mood line and the body line, as
     situation. The LLM is told the weather, never ordered
     to perform it (section 3.5). */
  char emotionline[256];
  char bodyline[320];
  EMOTION_INVARS(v->emotion, emotionline, (int)sizeof(emotionline));
  BODY_INVARS(v->body, bodyline, (int)sizeof(bodyline));
  used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                           "\n%s\n%s", emotionline, bodyline);

  /* V2 layer 7: the self block of section 8, in section
     4.4's persona place - after the inner weather,
     before the world: who he is (his self-profile
     facts), what he is like (his salient traits), and
     the newest line of each volume of his story, the
     given life and the living one kept apart. The block
     was ferried from the think worker by BRAIN_THINKSTEP
     and is empty while the self has nothing to say.
     Section 5A: only the first stagemaxlines lines of
     it stand on the stage - the identity card stays a
     card, however much the self behind it has gathered. */
  if(v->selfblock[0])
  {
    char stageblock[BRAIN_SELFCAP];
    BRAIN_STAGELINES(v->selfblock, v->stagemaxlines,
                     stageblock, sizeof(stageblock));
    if(stageblock[0])
    {
      used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                               "\n%s", stageblock);
    }
  }

  /* V2 layer 6: the world rendering of section 7.1, in
     section 4.4's situation place - after the inner
     weather, before the goals: where he is, who and what
     is near, and the facts that matter about them (a
     distance, a voice, a temperature that would burn -
     the prediction stated as situation, the way the
     invars state the feeling). */
  char worldline[BRAIN_WORLDCAP];
  WORLDMODEL_RENDER(v->world, worldline, (int)sizeof(worldline));
  if(worldline[0])
  {
    used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                             "\n%s", worldline);
  }

  /* V2 layer 5: the goal slot of design v2 section 4.4 -
     the top active goals in the same situation-not-order
     shape as the invars lines, between the invars and the
     memories, so the clone's current aims quietly steer
     the conversation. The block was ferried from the
     think worker by BRAIN_THINKSTEP and is empty while
     no goal is active. */
  if(v->goalblock[0])
  {
    used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                             "\n%s", v->goalblock);
  }

  /* V2 layer 3 rendered this turn's recalled memories
     here until section 5A: the recall block is gone from
     the conversation prompt. BRAIN_RECALL still ran at
     this turn's start - it logs its scores and meters
     its embedding as it always did, and the thinker
     still works over the same store - but raw recalled
     experiences, the clone's own earlier utterances
     among them, are never served to the speaking self
     again. That hall of mirrors is what the fragment
     loops of 2026-12-22 fed on. */

  /* Section 5A: only the last stagemaxturns turns of the
     history stand on the stage. The full history still
     loaded at startup and still grows with every turn -
     nothing is forgotten - but the conversation only
     ever sees its newest turns, so a fragment an old
     turn left behind cannot echo into today's prompt. */
  int firstturn = v->historycount - v->stagemaxturns;
  if(firstturn < 0)
  {
    firstturn = 0;
  }
  for(int i = firstturn; i < v->historycount && count < CORTEX_MAXMESSAGES - 1; i++)
  {
    char role[16];
    char name[128];
    char text[BRAIN_TEXTCAP];
    snprintf(role, sizeof(role), "%s", v->historyrole[i]);
    snprintf(name, sizeof(name), "%s", v->historyname[i]);
    snprintf(text, sizeof(text), "%s", v->historytext[i]);
    CORTEXMESSAGE *message = &v->genmessages[count++];
    snprintf(message->role, sizeof(message->role), "%s", role);
    if(strcmp(role, "user") == 0 && name[0])
    {
      snprintf(message->content, sizeof(message->content), "%s: %s", name, text);
    }
    else
    {
      snprintf(message->content, sizeof(message->content), "%s", text);
    }
  }

  CORTEXMESSAGE *last = &v->genmessages[count++];
  snprintf(last->role, sizeof(last->role), "user");
  snprintf(last->content, sizeof(last->content), "%s: %s", speakername, usertext);
  v->genmessagecount = count;
}

/* ---- Step 4: the decide step ----------------------------
   Every outward act passes the floor module's gate
   (FLOOR_DECIDE): a reply to a human, and - new in this
   step - an answer to another clone (chatter). The gate
   gathers the checks the earlier steps made ad hoc, in
   their order, and the branches below key on its outcome
   alone. A WAIT leaves the turn unanswered for the tick
   to retry; a LISTEN remembers the turn without speaking;
   a SKIP keeps the step-3 shapes (the memory gate, the
   quiet wind-down); GRACE is the wind-down's one line. */

/* Whether a room is a living room, by the map's own word
   for it: the key "living", or a name that says so. The
   chatter rule of section 6.3 names the room kind, and
   the map is the only naming authority there is. */
static BOOL BRAIN_LIVINGROOM(const char *key, const char *name)
{
  if(key && strcmp(key, "living") == 0)
  {
    return TRUE;
  }
  if(!name)
  {
    return FALSE;
  }
  const char *word = "living";
  size_t wordlen = strlen(word);
  for(const char *p = name; *p; p++)
  {
    size_t i = 0;
    while(i < wordlen && p[i] &&
          tolower((unsigned char)p[i]) == word[i])
    {
      i++;
    }
    if(i == wordlen)
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* The facts of this moment for the gate: the brain's own
   state the floor module cannot see, plus the world
   model's word on where the clone and the speaker stand. */
static void BRAIN_FLOORFACTS(BRAIN *v, uint32_t speaker, FLOORFACTS *facts)
{
  memset(facts, 0, sizeof(*facts));
  facts->memoryblocked = v->memoryenabled && !v->memoryready;
  facts->canspeak = v->canspeak;
  facts->balanceknown = v->balanceknown;
  facts->balance = v->balance;
  facts->gracesent = v->gracesent;
  facts->cortexlive = v->cortex != NULL;
  facts->usefallback = v->usefallback;
  int selfroom = WORLDMODEL_SELFROOM(v->world);
  int peerroom = WORLDMODEL_PARTICIPANTROOM(v->world, speaker);
  facts->sameroom = selfroom > 0 && selfroom == peerroom;
  if(facts->sameroom)
  {
    facts->inlivingroom = BRAIN_LIVINGROOM(
      WORLDMODEL_ROOMKEY(v->world, selfroom),
      WORLDMODEL_ROOMNAME(v->world, selfroom));
  }
}

/* A turn the gate settled as not his to answer (LISTEN):
   heard and remembered, not answered (design section
   6.1). The turn enters the session history and the
   persisted history, and for a human speaker it joins
   their open visit and their person model - the clone
   was there for the exchange, and the visit is his
   experience of it. A clone's text is persisted (kind
   clone) but opens no visit: visits are the human
   encounters the layer-3 experience is made of. */
static void BRAIN_LISTENED(BRAIN *v, int index, const char *reason)
{
  uint32_t speaker = v->speaker[index];
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  BOOL isclone = peer >= 0 && strcmp(v->peertype[peer], "clone") == 0;
  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
  BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
  BRAIN_PERSISTUSER(v, index);
  if(!isclone)
  {
    if(peer >= 0)
    {
      v->peerconversed[peer] = TRUE;
      BRAIN_VISITADD(v, peer, speakername, v->text[index]);
    }
    BRAIN_TOUCHPERSON(v, speaker);
    v->innerdirty = TRUE;
  }
  E("brain: listened to participant %u without answering (%s)",
    speaker, reason);
}

/* Step 4: a promise in a delivered reply (design v2
   section 6.2). The scan is a form judgement, like the
   shouting test: the first-person promise phrases - "ik
   beloof" and "I promise", whole words, either order of
   the languages this clone speaks - in the clone's OWN
   delivered words. The containing sentence is the
   promise; it goes to the think loop, which records it
   as a promise goal through its own plan thought. The
   canned and fallback sentences are configuration, not
   the clone's words, and are never scanned; an aborted
   reply's undelivered remainder is not a promise either -
   only what was actually said binds him. */
static const char *BRAIN_FINDPHRASE(const char *text, const char *phrase)
{
  size_t phraselen = strlen(phrase);
  for(const char *p = text; *p; p++)
  {
    if(p != text)
    {
      unsigned char before = (unsigned char)p[-1];
      if((before >= 'a' && before <= 'z') || (before >= 'A' && before <= 'Z') ||
          (before >= '0' && before <= '9') || before >= 128)
      {
        continue;
      }
    }
    size_t i = 0;
    while(i < phraselen && p[i] &&
          tolower((unsigned char)p[i]) == phrase[i])
    {
      i++;
    }
    if(i == phraselen)
    {
      unsigned char after = (unsigned char)p[i];
      if(!((after >= 'a' && after <= 'z') || (after >= 'A' && after <= 'Z') ||
           (after >= '0' && after <= '9') || after >= 128))
      {
        return p;
      }
    }
  }
  return NULL;
}

static void BRAIN_PROMISECHECK(BRAIN *v)
{
  if(!v->think || !v->genreply[0])
  {
    return;
  }
  const char *hit = BRAIN_FINDPHRASE(v->genreply, "ik beloof");
  if(!hit)
  {
    hit = BRAIN_FINDPHRASE(v->genreply, "i promise");
  }
  if(!hit)
  {
    return;
  }
  /* The containing sentence: back to just after the
     previous sentence end, forward to this one's. */
  const char *start = hit;
  while(start > v->genreply)
  {
    char previous = start[-1];
    if(previous == '.' || previous == '!' || previous == '?')
    {
      break;
    }
    start--;
  }
  while(*start == ' ')
  {
    start++;
  }
  const char *end = hit;
  while(*end && *end != '.' && *end != '!' && *end != '?')
  {
    end++;
  }
  if(*end)
  {
    end++;
  }
  char sentence[512];
  size_t length = (size_t)(end - start);
  if(length > sizeof(sentence) - 1)
  {
    length = sizeof(sentence) - 1;
  }
  memcpy(sentence, start, length);
  sentence[length] = '\0';
  THINK_PROMISE(v->think, v->genusername, sentence);
  E("brain: the reply to participant %u held a promise of his own; "
    "handed to the think loop to stand as a promise goal", v->genspeaker);
}

/* Take one speaker's final text as a turn and answer it.
 * Client -> server chat carries no speaker header; Axon
   adds it when relaying. The decide gate judges the act
   first (step 4); an allowed act then takes one of three
   ways, by configuration: the step-1 canned sentence (no
   Cortex configured), the fallback sentence (a route
   step 2 does not build), or a real generation on the
   worker thread. While a generation is running a new turn
   waits: BRAIN_TICK calls back once the floor is free. */
static void BRAIN_REPLY(BRAIN *v, int index)
{
  uint32_t speaker = v->speaker[index];

  /* V2 layer 4: a final transcript is a conversation
     event - it takes the floor from any thought in
     flight. The thought is abandoned, never queued in
     front of this reply. */
  THINK_ABORT(v->think);

  if(v->generating)
  {
    return;
  }

  /* Step 4: the decide gate. A clone speaker makes the
     act chatter; anyone else is a reply. The speaker's
     kind comes from presence, as everywhere in this
     build - a participant nobody saw join is answered
     under the human rules, exactly as steps 1-3 did. */
  int speakerpeer = BRAIN_PEERFIND(v, speaker, FALSE);
  BOOL speakerisclone = speakerpeer >= 0 &&
    strcmp(v->peertype[speakerpeer], "clone") == 0;
  int act = speakerisclone ? FLOORACT_CHATTER : FLOORACT_REPLY;
  FLOORFACTS facts;
  BRAIN_FLOORFACTS(v, speaker, &facts);
  FLOOROUTCOME outcome;
  int verdict = FLOOR_DECIDE(v->floor, act, speaker, !speakerisclone,
                             v->text[index], &facts, BRAIN_NOW(), &outcome);

  if(verdict == FLOOR_WAIT)
  {
    /* Another human holds the floor: the turn stays
       unanswered and the tick asks the gate again when
       the floor frees. Logged once per turn. */
    if(!v->waitlogged[index])
    {
      v->waitlogged[index] = TRUE;
      E("brain: the reply to participant %u waits: another participant "
        "holds the floor", speaker);
    }
    return;
  }
  v->replied[index] = TRUE;
  v->waitlogged[index] = FALSE;
  /* The turn is taken - answered, graced, or listened
     to: its speaker's floor claim ends with it. */
  FLOOR_TURNCLOSE(v->floor, speaker);

  BOOL balancequiet = FALSE;
  if(verdict == FLOOR_SKIP)
  {
    /* The settled refusals keep their step-3 shapes and
       log lines: the memory gate's hard rule (design v2
       section 9.4 - with a memorykey configured but no
       working memory, the clone does not converse at
       all) and the welcome's speak permission end the
       turn here, before any appraisal, exactly as steps
       1-3 had them. The wind-down's quiet is different:
       step 3 appraised and remembered the turn before
       going quiet, so that verdict falls through to the
       appraisal below and closes at the balancequiet
       block - the same acts, in the same order. */
    if(strcmp(outcome.reason, "memory") == 0)
    {
      E("brain: not replying to participant %u: memory is not available (no memory, no conversation)",
        speaker);
      return;
    }
    if(strcmp(outcome.reason, "canspeak") == 0)
    {
      E("brain: final text from participant %u, but canspeak is false; not replying", speaker);
      return;
    }
    balancequiet = TRUE;
  }

  if(verdict == FLOOR_LISTEN)
  {
    BRAIN_LISTENED(v, index, outcome.reason);
    return;
  }

  /* ALLOW, or GRACE (the wind-down's one line, which the
     gate grants only on the generation route at a known
     zero balance): the turn is taken. */
  /* V2 layer 2 appraisal: a turn taken is a turn heard,
     whatever the answer path below turns out to be. Being
     spoken to raises attentiveness; a shouting-shaped
     text is conflict by form alone and also tenses the
     body. The speaker counts as conversed from here - the
     visit matters, which the leaving appraisal reads. A
     clone's turn appraises the same way but opens no
     visit (visits are the human encounters). */
  {
    char reason[96];
    snprintf(reason, sizeof(reason), "participant %u spoke to you", speaker);
    EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_ADDRESSED, reason);
    if(BRAIN_SHOUTING(v->text[index]))
    {
      snprintf(reason, sizeof(reason), "participant %u shouted (text in capitals)", speaker);
      EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_CONFLICT, reason);
      BODY_TENSIONADD(v->body, 6.0, reason);
    }
    int peer = BRAIN_PEERFIND(v, speaker, FALSE);
    if(peer >= 0 && !speakerisclone)
    {
      v->peerconversed[peer] = TRUE;
      /* V2 layer 3: the turn joins the speaker's open
         visit; at their departure the visit becomes one
         experience. */
      char speakername[128];
      BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
      BRAIN_VISITADD(v, peer, speakername, v->text[index]);
    }
    v->innerdirty = TRUE;
  }

  /* Face the speaker first (movement intent), as step 1. */
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  if(peer >= 0 && v->peerhasposition[peer])
  {
    float dx = v->peerx[peer] - v->ownx;
    float dz = v->peerz[peer] - v->ownz;
    if(dx != 0.0f || dz != 0.0f)
    {
      BRAIN_SENDINTENT(v, 0.0f, 0.0f, atan2f(dx, -dz), BUSPACKAGESTATE_IDLE);
      E("brain: movement intent sent (turn to face participant %u)", speaker);
    }
  }

  if(balancequiet)
  {
    /* The wind-down's quiet (design section 11.4): the
       graceful line already went out on an earlier turn;
       this turn is remembered - it stands in the history
       above - and nothing is sent. Logged once. */
    char speakername[128];
    BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
    BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
    BRAIN_PERSISTUSER(v, index);
    if(!v->quietlogged)
    {
      v->quietlogged = TRUE;
      E("brain: not replying to participant %u: the balance is zero and the clone is quiet",
        speaker);
    }
    BRAIN_TOUCHPERSON(v, speaker);
    return;
  }

  if(verdict == FLOOR_GRACE)
  {
    /* Insufficient credits (design section 11.4): a turn
       that starts on a known-zero balance never reaches
       the LLM. The in-flight turn - a generation already
       running - is never cut off; it finishes in
       BRAIN_GENPUMP. Here the one graceful line is
       delivered, and after that the clone stays present
       but quiet. The clone never asks a visitor for
       credits. */
    char speakername[128];
    BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
    BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
    BRAIN_PERSISTUSER(v, index);
    int textlen = (int)strlen(v->graceline);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->graceline, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_HISTORYADD(v, "assistant", "", v->graceline);
    BRAIN_PERSISTASSISTANT(v, v->graceline);
    BRAIN_VISITREPLY(v, speaker, v->graceline);
    v->gracesent = TRUE;
    FLOOR_NOTETURN(v->floor, act, speaker, !speakerisclone, BRAIN_NOW());
    E("brain: balance is zero; graceful line delivered to participant %u - "
      "the clone is now present but quiet", speaker);
    BRAIN_TOUCHPERSON(v, speaker);
    return;
  }

  if(outcome.route == FLOORROUTE_CANNED)
  {
    int textlen = (int)strlen(v->replytext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->replytext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_PERSISTUSER(v, index);
    BRAIN_PERSISTASSISTANT(v, v->replytext);
    BRAIN_VISITREPLY(v, speaker, v->replytext);
    BRAIN_TOUCHPERSON(v, speaker);
    FLOOR_NOTETURN(v->floor, act, speaker, !speakerisclone, BRAIN_NOW());
    E("brain: replied to participant %u (%d chars) + endstream", speaker, textlen);
    return;
  }

  if(outcome.route == FLOORROUTE_FALLBACK)
  {
    int textlen = (int)strlen(v->fallbacktext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_PERSISTUSER(v, index);
    BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
    BRAIN_VISITREPLY(v, speaker, v->fallbacktext);
    BRAIN_TOUCHPERSON(v, speaker);
    FLOOR_NOTETURN(v->floor, act, speaker, !speakerisclone, BRAIN_NOW());
    E("brain: replied to participant %u with the fallback text (llm route '%s' is not built in step 2)",
      speaker, v->llmroute);
    return;
  }

  /* The LLM path: snapshot the prompt, remember the turn,
     and generate on the worker thread. BRAIN_GENPUMP
     streams the sentences out and closes the turn. V2
     layer 3 first: hybrid retrieval at this same
     prompt-assembly moment - BRAIN_RECALL still runs
     (its scores are logged, its embedding metered), but
     since section 5A its block is no longer rendered
     into the conversation prompt; retrieval's customer
     is the thinker now. */
  BRAIN_RECALL(v, index);
  BRAIN_BUILDREQUEST(v, index);

  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
  BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
  BRAIN_PERSISTUSER(v, index);

  /* V2 layer 4: keep this turn's exchange for the think
     loop - the speaker slot's text can be overwritten by
     the next turn while this one generates. */
  snprintf(v->genusertext, sizeof(v->genusertext), "%s", v->text[index]);
  snprintf(v->genusername, sizeof(v->genusername), "%s", speakername);

  pthread_mutex_lock(&v->genlock);
  v->genqueuehead = 0;
  v->genqueuecount = 0;
  v->gendropped = 0;
  v->genreply[0] = '\0';
  v->gendone = FALSE;
  v->genstatus = CORTEX_FAILED;
  v->genprompttokens = 0;
  v->genevaltokens = 0;
  pthread_mutex_unlock(&v->genlock);
  /* Section 5A: every turn starts with a clean gate -
     no hold, no judgement, its one regeneration unspent. */
  v->genattempt = 0;
  v->genheld = FALSE;
  v->genholddecided = FALSE;
  v->genspeaker = speaker;
  v->genfinalat = BRAIN_NOW();
  v->genfirstat = 0;
  v->gensentences = 0;

  CORTEX_ABORT(v->cortex, FALSE);
  v->generating = TRUE;
  /* Step 4: the act has started - the partner follows it,
     and a chatter act charges the budget and the exchange
     here, at its start, whatever the generation below
     delivers (the metering follows what was delivered, as
     always; the budget counts the act of speaking). */
  FLOOR_NOTETURN(v->floor, act, speaker, !speakerisclone, BRAIN_NOW());
  if(pthread_create(&v->genthread, NULL, BRAIN_GENTHREAD, v) != 0)
  {
    v->generating = FALSE;
    E("brain: could not start the generation thread; answering with the fallback text");
    int textlen = (int)strlen(v->fallbacktext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_HISTORYADD(v, "assistant", "", v->fallbacktext);
    BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
    BRAIN_VISITREPLY(v, speaker, v->fallbacktext);
    BRAIN_TOUCHPERSON(v, speaker);
  }
}

/* ---- Section 5A: the speech gate --------------------
   The repeat check of section 5A.5, in its deterministic
   form. The pathology it answers is the fragment loop:
   Gandhi answering every question with the same two
   words, Bram's answers collapsing into "Five. Three."
   and "We walk." A full, fresh answer that happens to
   share vocabulary with an earlier one is not the
   disease, so the gate only judges fragment-scale
   replies, by two rules over the clone's last three
   replies of this session's history:

   (a) verbatim fragment: the reply, normalised, is
       exactly an earlier reply, and it is small - at
       most 6 content words (a content word is a word
       of 3 or more letters/digits after normalising);
   (b) fragment-built: every sentence of the reply
       holds at most 2 content words, the whole reply
       at most 12, and at least two thirds of its
       content words already stood in the last three
       replies - a reply assembled out of his own
       debris. (An ordinary short answer's sentences
       run longer than 2 content words; Bram's debris
       never did.)

   Normalising is lowercasing and folding everything
   that is not a letter or digit to a single space, so
   "...Dust." and "dust" are the same word here.

   The gate's streaming form: sentences normally go out
   as they are generated, as they always did - a live
   conversation keeps its pace and its barge-in. Only
   when a reply's FIRST sentence is itself fragment-
   scale and already stood as a sentence in a recent
   reply is the whole reply held unsent until the
   generation completes; then the finished text is
   judged by the two rules above. A held reply that
   fails is regenerated once, with the repeated text
   named as forbidden in the prompt; a regeneration
   that fails too is never spoken - the fallback
   sentence closes the turn instead, and it, not the
   repeat, is what the history and the memory keep. */

#define BRAIN_GATELOOKBACK 3   /* the last replies the gate judges against */
#define BRAIN_GATEWORDS 64     /* content words collected per text */

static void BRAIN_NORMALIZE(const char *text, char *out, size_t outsize)
{
  size_t used = 0;
  BOOL space = TRUE;
  for(const char *p = text; *p; p++)
  {
    unsigned char c = (unsigned char)*p;
    if((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
    {
      if(used + 1 < outsize)
      {
        out[used++] = (char)c;
      }
      space = FALSE;
    }
    else if(c >= 'A' && c <= 'Z')
    {
      if(used + 1 < outsize)
      {
        out[used++] = (char)(c - 'A' + 'a');
      }
      space = FALSE;
    }
    else if(!space)
    {
      if(used + 1 < outsize)
      {
        out[used++] = ' ';
      }
      space = TRUE;
    }
  }
  while(used > 0 && out[used - 1] == ' ')
  {
    used--;
  }
  out[used] = '\0';
}

/* The content words of a normalised text: the words of
   3 or more characters, in order, duplicates kept. */
static int BRAIN_CONTENTWORDS(const char *normalized,
                              char words[][32], int cap)
{
  int count = 0;
  const char *p = normalized;
  while(*p && count < cap)
  {
    while(*p == ' ')
    {
      p++;
    }
    if(!*p)
    {
      break;
    }
    const char *start = p;
    while(*p && *p != ' ')
    {
      p++;
    }
    size_t length = (size_t)(p - start);
    if(length >= 3)
    {
      if(length > 31)
      {
        length = 31;
      }
      memcpy(words[count], start, length);
      words[count][length] = '\0';
      count++;
    }
  }
  return count;
}

static BOOL BRAIN_WORDIN(const char word[32], char words[][32], int count)
{
  for(int i = 0; i < count; i++)
  {
    if(strcmp(word, words[i]) == 0)
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* The largest content-word count of any one sentence
   of a raw text - rule (b)'s "every sentence is a
   fragment" test. Sentences end at . ! or ?; words are
   letter/digit runs, as in BRAIN_NORMALIZE. */
static int BRAIN_SENTENCEPEAK(const char *raw)
{
  int peak = 0;
  int current = 0;
  int wordlength = 0;
  for(const char *p = raw;; p++)
  {
    unsigned char c = (unsigned char)*p;
    BOOL wordchar = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9');
    if(wordchar)
    {
      wordlength++;
    }
    else
    {
      if(wordlength >= 3)
      {
        current++;
      }
      wordlength = 0;
      if(c == '.' || c == '!' || c == '?' || c == '\0')
      {
        if(current > peak)
        {
          peak = current;
        }
        current = 0;
      }
      if(c == '\0')
      {
        break;
      }
    }
  }
  return peak;
}

/* The history slots of the clone's last replies, most
   recent first. Returns how many were found. */
static int BRAIN_LASTREPLIES(BRAIN *v, int slots[BRAIN_GATELOOKBACK])
{
  int found = 0;
  for(int i = v->historycount - 1; i >= 0 && found < BRAIN_GATELOOKBACK; i--)
  {
    if(strcmp(v->historyrole[i], "assistant") == 0)
    {
      slots[found++] = i;
    }
  }
  return found;
}

/* Is this finished reply a repeat, by the two rules in
   the section header? On a match the earlier reply it
   repeats is copied to matched. */
static BOOL BRAIN_REPEATCHECK(BRAIN *v, const char *reply,
                              char *matched, size_t matchedsize)
{
  char norm[BRAIN_REPLYCAP];
  BRAIN_NORMALIZE(reply, norm, sizeof(norm));
  if(!norm[0])
  {
    return FALSE;
  }
  int slots[BRAIN_GATELOOKBACK];
  int replies = BRAIN_LASTREPLIES(v, slots);
  if(replies == 0)
  {
    return FALSE;
  }
  char rwords[BRAIN_GATEWORDS][32];
  int rcount = BRAIN_CONTENTWORDS(norm, rwords, BRAIN_GATEWORDS);

  /* (a) a verbatim fragment of an earlier reply */
  if(rcount >= 1 && rcount <= 6)
  {
    for(int k = 0; k < replies; k++)
    {
      char hnorm[BRAIN_TEXTCAP];
      BRAIN_NORMALIZE(v->historytext[slots[k]], hnorm, sizeof(hnorm));
      if(strcmp(norm, hnorm) == 0)
      {
        snprintf(matched, matchedsize, "%s", v->historytext[slots[k]]);
        return TRUE;
      }
    }
  }

  /* (b) a reply built of fragments, its words mostly
     already spoken in the last replies */
  if(rcount >= 2 && rcount <= 12 &&
     BRAIN_SENTENCEPEAK(reply) <= 2)
  {
    char unionwords[BRAIN_GATEWORDS][32];
    int unioncount = 0;
    for(int k = 0; k < replies; k++)
    {
      char hnorm[BRAIN_TEXTCAP];
      BRAIN_NORMALIZE(v->historytext[slots[k]], hnorm, sizeof(hnorm));
      char hwords[BRAIN_GATEWORDS][32];
      int hcount = BRAIN_CONTENTWORDS(hnorm, hwords, BRAIN_GATEWORDS);
      for(int i = 0; i < hcount && unioncount < BRAIN_GATEWORDS; i++)
      {
        if(!BRAIN_WORDIN(hwords[i], unionwords, unioncount))
        {
          /* hwords entries are always NUL-terminated
             within their 32 bytes (BRAIN_CONTENTWORDS
             caps them at 31), so a flat copy is exact. */
          memcpy(unionwords[unioncount], hwords[i], 32);
          unioncount++;
        }
      }
    }
    int shared = 0;
    for(int i = 0; i < rcount; i++)
    {
      if(BRAIN_WORDIN(rwords[i], unionwords, unioncount))
      {
        shared++;
      }
    }
    if(shared >= 2 && shared * 3 >= rcount * 2)
    {
      snprintf(matched, matchedsize, "%s", v->historytext[slots[0]]);
      return TRUE;
    }
  }
  return FALSE;
}

/* The hold judgement on a reply's first sentence: the
   sentence is fragment-scale (at most 6 content words)
   and its normalised form already stood as a sentence
   in one of the last replies. Such a reply is held
   unsent until it is finished and judged whole. */
static BOOL BRAIN_FIRSTSUSPECT(BRAIN *v, const char *sentence)
{
  char snorm[BRAIN_SENTENCECAP];
  BRAIN_NORMALIZE(sentence, snorm, sizeof(snorm));
  if(!snorm[0])
  {
    return FALSE;
  }
  char swords[BRAIN_GATEWORDS][32];
  int scount = BRAIN_CONTENTWORDS(snorm, swords, BRAIN_GATEWORDS);
  if(scount < 1 || scount > 6)
  {
    return FALSE;
  }
  int slots[BRAIN_GATELOOKBACK];
  int replies = BRAIN_LASTREPLIES(v, slots);
  for(int k = 0; k < replies; k++)
  {
    /* Walk the earlier reply sentence by sentence. */
    const char *p = v->historytext[slots[k]];
    while(*p)
    {
      const char *end = p;
      while(*end && *end != '.' && *end != '!' && *end != '?')
      {
        end++;
      }
      char piece[BRAIN_SENTENCECAP];
      size_t length = (size_t)(end - p);
      if(length >= sizeof(piece))
      {
        length = sizeof(piece) - 1;
      }
      memcpy(piece, p, length);
      piece[length] = '\0';
      char pnorm[BRAIN_SENTENCECAP];
      BRAIN_NORMALIZE(piece, pnorm, sizeof(pnorm));
      if(pnorm[0] && strcmp(snorm, pnorm) == 0)
      {
        return TRUE;
      }
      p = *end ? end + 1 : end;
    }
  }
  return FALSE;
}

/* Send the generation queue's held sentences to Axon,
   in order. The first one out opens the clone's floor
   claim and starts the latency clock, exactly as the
   streaming drain always did. */
static void BRAIN_GENFLUSH(BRAIN *v)
{
  for(;;)
  {
    char sentence[BRAIN_SENTENCECAP];
    pthread_mutex_lock(&v->genlock);
    if(v->genqueuecount == 0)
    {
      pthread_mutex_unlock(&v->genlock);
      break;
    }
    snprintf(sentence, sizeof(sentence), "%s", v->genqueue[v->genqueuehead]);
    v->genqueuehead = (v->genqueuehead + 1) % BRAIN_MAXQUEUESENTENCES;
    v->genqueuecount--;
    pthread_mutex_unlock(&v->genlock);

    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, sentence, (uint32_t)strlen(sentence));
    if(v->genfirstat == 0)
    {
      v->genfirstat = BRAIN_NOW();
      /* Step 4: his utterance is on the floor from its
         first sentence - the other brains' gates see his
         speaking state through Axon, and his own floor
         module holds the same fact. */
      FLOOR_OWNSTART(v->floor, v->genfirstat);
    }
    v->gensentences++;
  }
}

/* The generation pump, run by BRAIN_TICK on the main loop:
   send the worker thread's queued sentences as chat
   packages, and when the generation has ended, close the
   turn - endstream on success, the fallback sentence when
   nothing could be generated, nothing at all after a
   barge-in (Axon already cut the clone's voice; the turn
   was interrupted, not finished). Latency is logged per
   reply at the design section 8 boundaries Brains owns:
   final text in, first sentence out, total. Section 5A's
   speech gate sits in this pump: a reply whose first
   sentence repeats a recent one is held unsent until it
   is finished, judged whole by BRAIN_REPEATCHECK, and -
   on a repeat - regenerated once or replaced by the
   fallback sentence, so the repeated text itself never
   reaches the listener, the history or the memory. */
static void BRAIN_GENPUMP(BRAIN *v)
{
  if(!v->generating)
  {
    return;
  }

  /* The hold judgement, made once, the moment the first
     sentence exists - or, for a generation faster than
     the pump's tick, on the completed queue before
     anything of it has been flushed. */
  pthread_mutex_lock(&v->genlock);
  BOOL done = v->gendone;
  if(!v->genholddecided && v->genqueuecount > 0)
  {
    char first[BRAIN_SENTENCECAP];
    snprintf(first, sizeof(first), "%s", v->genqueue[v->genqueuehead]);
    pthread_mutex_unlock(&v->genlock);
    v->genheld = BRAIN_FIRSTSUSPECT(v, first);
    v->genholddecided = TRUE;
    pthread_mutex_lock(&v->genlock);
    done = v->gendone;
  }
  BOOL held = v->genheld;
  pthread_mutex_unlock(&v->genlock);
  if(!done && held)
  {
    /* The gate holds the whole reply until it is
       finished; nothing of it is spoken yet. */
    return;
  }
  if(!done || !held)
  {
    BRAIN_GENFLUSH(v);
  }
  if(!done)
  {
    return;
  }

  pthread_join(v->genthread, NULL);
  v->generating = FALSE;
  v->gendone = FALSE;

  pthread_mutex_lock(&v->genlock);
  int status = v->genstatus;
  int dropped = v->gendropped;
  int heldcount = v->genqueuecount;
  pthread_mutex_unlock(&v->genlock);

  double now = BRAIN_NOW();
  int totalms = (int)((now - v->genfinalat) * 1000.0);

  FLOOR_OWNEND(v->floor);
  if(dropped > 0 && v->gensentences > 0)
  {
    /* Part of the reply was stage directions; what was
       spoken went out clean, and the history and memory
       hold only the spoken part. */
    E("brain: dropped %d stage-direction sentence(s) from the reply to participant %u",
      dropped, v->genspeaker);
  }
  if(status == CORTEX_ABORTED)
  {
    /* Sentences already sent were delivered, and delivered
       work is metered (design section 11.3); the partial
       reply itself stays out of the history, as step 2
       settled. A held reply was never sent at all: its
       sentences die with the queue, unmetered, exactly
       as an unsaid thought should. When the abort cut
       the stream before its final object there are no
       token counts, and BRAIN_METERREPLY logs that
       instead of guessing. A promise in the delivered
       part is not scanned: the reply was cut off, its
       sentences were never the completed act the promise
       scan judges. */
    if(v->gensentences > 0)
    {
      BRAIN_METERREPLY(v);
    }
    E("brain: generation for participant %u aborted after %d sentence(s), %d ms; no further sentences sent",
      v->genspeaker, v->gensentences, totalms);
    return;
  }

  if(held && status != CORTEX_OK)
  {
    /* A held reply whose generation failed midway: its
       queued sentences were never sent and never will
       be - the turn closes with the fallback sentence
       below, as a generation that produced nothing. */
    pthread_mutex_lock(&v->genlock);
    v->genqueuehead = 0;
    v->genqueuecount = 0;
    heldcount = 0;
    pthread_mutex_unlock(&v->genlock);
  }

  if(held && status == CORTEX_OK && heldcount > 0)
  {
    /* The gate judges the finished reply whole. */
    char matched[BRAIN_TEXTCAP];
    if(BRAIN_REPEATCHECK(v, v->genreply, matched, sizeof(matched)))
    {
      if(v->genattempt == 0)
      {
        /* Regenerate once, with the repeated text named
           as forbidden in the system message the worker
           thread will read. */
        E("brain: reply held: repeat of earlier reply (\"%s\"); "
          "regenerating once with the repeated text forbidden",
          matched);
        CORTEXMESSAGE *system = &v->genmessages[0];
        size_t used = strlen(system->content);
        if(used < sizeof(system->content) - 1)
        {
          snprintf(system->content + used, sizeof(system->content) - used,
                   "\nYou already said: \"%.*s\" Do not repeat it; "
                   "answer the question in your own words.",
                   160, matched);
        }
        pthread_mutex_lock(&v->genlock);
        v->genqueuehead = 0;
        v->genqueuecount = 0;
        v->gendropped = 0;
        v->genreply[0] = '\0';
        v->gendone = FALSE;
        v->genstatus = CORTEX_FAILED;
        v->genprompttokens = 0;
        v->genevaltokens = 0;
        pthread_mutex_unlock(&v->genlock);
        v->genattempt = 1;
        v->genheld = FALSE;
        v->genholddecided = FALSE;
        v->genfirstat = 0;
        v->gensentences = 0;
        v->genfinalat = BRAIN_NOW();
        CORTEX_ABORT(v->cortex, FALSE);
        v->generating = TRUE;
        if(pthread_create(&v->genthread, NULL, BRAIN_GENTHREAD, v) != 0)
        {
          v->generating = FALSE;
          E("brain: could not start the regeneration thread; answering with the fallback text");
          int textlen = (int)strlen(v->fallbacktext);
          BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
          BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
          BRAIN_HISTORYADD(v, "assistant", "", v->fallbacktext);
          BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
          BRAIN_VISITREPLY(v, v->genspeaker, v->fallbacktext);
          BRAIN_TOUCHPERSON(v, v->genspeaker);
        }
        return;
      }
      /* The regeneration repeated it too: the repeated
         text is never spoken and never stored - the
         fallback sentence closes the turn and is what
         the history and the memory keep. */
      E("brain: reply held: repeat of earlier reply (\"%s\"); "
        "the regeneration repeated it too - fallback text sent",
        matched);
      pthread_mutex_lock(&v->genlock);
      v->genqueuehead = 0;
      v->genqueuecount = 0;
      pthread_mutex_unlock(&v->genlock);
      int textlen = (int)strlen(v->fallbacktext);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
      BRAIN_HISTORYADD(v, "assistant", "", v->fallbacktext);
      BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
      BRAIN_VISITREPLY(v, v->genspeaker, v->fallbacktext);
      BRAIN_TOUCHPERSON(v, v->genspeaker);
      return;
    }
    /* The gate passes the held reply: speak it now, as
       it was queued. */
    BRAIN_GENFLUSH(v);
    if(dropped > 0)
    {
      E("brain: dropped %d stage-direction sentence(s) from the reply to participant %u",
        dropped, v->genspeaker);
    }
  }

  int firstms = v->genfirstat > 0 ? (int)((v->genfirstat - v->genfinalat) * 1000.0) : -1;

  if(status != CORTEX_OK || v->gensentences == 0)
  {
    if(v->gensentences == 0)
    {
      /* Nothing reached the listener: the one fallback
         sentence, then close. Never silence, never a loop.
         A failed LLM request is never metered. */
      int textlen = (int)strlen(v->fallbacktext);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
      BRAIN_HISTORYADD(v, "assistant", "", v->fallbacktext);
      BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
      BRAIN_VISITREPLY(v, v->genspeaker, v->fallbacktext);
      BRAIN_TOUCHPERSON(v, v->genspeaker);
      if(status == CORTEX_OK && dropped > 0)
      {
        /* The generation itself worked; the reply guard
           took every sentence out because the whole reply
           was stage directions. The fallback sentence is
           what the listener hears, as with a failed
           generation - never the narration itself. */
        E("brain: reply dropped: only stage directions (participant %u); fallback text sent (total %d ms)",
          v->genspeaker, totalms);
      }
      else
      {
        E("brain: llm reply to participant %u failed; fallback text sent (total %d ms)",
          v->genspeaker, totalms);
      }
    }
    else
    {
      /* Part of the answer is already spoken; close the
         turn honestly with endstream. What was delivered
         is persisted and metered. */
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
      BRAIN_HISTORYADD(v, "assistant", "", v->genreply);
      BRAIN_PERSISTASSISTANT(v, v->genreply);
      BRAIN_VISITREPLY(v, v->genspeaker, v->genreply);
      BRAIN_TOUCHPERSON(v, v->genspeaker);
      BRAIN_METERREPLY(v);
      /* Step 4: what was delivered was said - a promise
         in it binds him (design v2 section 6.2). */
      BRAIN_PROMISECHECK(v);
      /* V2 layer 4: the completed turn goes to the think
         loop - it classifies the exchange and reflects on
         it, off the reply path. */
      THINK_TURNCOMPLETED(v->think, v->genusername, v->genusertext);
      E("brain: llm reply to participant %u failed midway; endstream after %d sentence(s) "
        "(first sentence after %d ms, total %d ms)",
        v->genspeaker, v->gensentences, firstms, totalms);
    }
    return;
  }

  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
  BRAIN_HISTORYADD(v, "assistant", "", v->genreply);
  BRAIN_PERSISTASSISTANT(v, v->genreply);
  BRAIN_VISITREPLY(v, v->genspeaker, v->genreply);
  BRAIN_TOUCHPERSON(v, v->genspeaker);
  BRAIN_METERREPLY(v);
  /* Step 4: a promise in his own delivered words binds
     him - the think loop records it as a promise goal
     (design v2 section 6.2). */
  BRAIN_PROMISECHECK(v);
  /* V2 layer 4: the completed turn goes to the think
     loop - it classifies the exchange and reflects on
     it, off the reply path. */
  THINK_TURNCOMPLETED(v->think, v->genusername, v->genusertext);
  E("brain: replied to participant %u: first sentence after %d ms, total %d ms (%d sentence(s))",
    v->genspeaker, firstms, totalms, v->gensentences);
}

static void BRAIN_ONWELCOME(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    E("brain: welcome package did not parse");
    v->failed = TRUE;
    return;
  }

  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *id = cJSON_GetObjectItemCaseSensitive(json, "id");
  cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "type");
  cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "name");
  cJSON *worldid = cJSON_GetObjectItemCaseSensitive(json, "worldid");
  cJSON *canspeak = cJSON_GetObjectItemCaseSensitive(json, "canspeak");
  cJSON *canmove = cJSON_GetObjectItemCaseSensitive(json, "canmove");
  cJSON *spawn = cJSON_GetObjectItemCaseSensitive(json, "spawn");

  if(cJSON_IsNumber(participant)) v->participant = (uint32_t)participant->valuedouble;
  if(cJSON_IsNumber(id)) v->dbid = (long long)id->valuedouble;
  if(cJSON_IsString(type)) snprintf(v->type, sizeof(v->type), "%s", type->valuestring);
  if(cJSON_IsString(name)) snprintf(v->name, sizeof(v->name), "%s", name->valuestring);
  if(cJSON_IsNumber(worldid)) v->worldid = (long long)worldid->valuedouble;
  v->canspeak = cJSON_IsTrue(canspeak);
  v->canmove = cJSON_IsTrue(canmove);
  if(cJSON_IsObject(spawn))
  {
    cJSON *x = cJSON_GetObjectItemCaseSensitive(spawn, "x");
    cJSON *y = cJSON_GetObjectItemCaseSensitive(spawn, "y");
    cJSON *z = cJSON_GetObjectItemCaseSensitive(spawn, "z");
    cJSON *heading = cJSON_GetObjectItemCaseSensitive(spawn, "heading");
    if(cJSON_IsNumber(x)) v->spawnx = (float)x->valuedouble;
    if(cJSON_IsNumber(y)) v->spawny = (float)y->valuedouble;
    if(cJSON_IsNumber(z)) v->spawnz = (float)z->valuedouble;
    if(cJSON_IsNumber(heading)) v->spawnheading = (float)heading->valuedouble;
  }
  cJSON_Delete(json);

  v->ownx = v->spawnx;
  v->owny = v->spawny;
  v->ownz = v->spawnz;
  v->welcomed = TRUE;

  /* V2 layer 6: the clone's own entity takes his name,
     and his place from the welcome's spawn - Axon's
     nearby updates never include the receiver, so the
     welcome is the one channel that says where the clone
     stands (Brains is stationary; the brain's own
     ownx/owny/ownz above are seeded the same way). */
  WORLDMODEL_SETSELF(v->world, v->name);
  WORLDMODEL_SEEDSELF(v->world, v->spawnx, v->spawny, v->spawnz);

  /* Step 5: the spawn is the resident's rest place -
     home is where the world puts him when he arrives
     (design v1 section 9.1: his own spot in the home
     world), and his dead-reckoned place starts there. A
     remembered place from the store (BRAIN_RESIDENTLOAD)
     replaces the estimate when the memory connects. */
  SCHEDULE_SEEDHOME(v->schedule, (double)v->spawnx, (double)v->spawnz);

  E("brain: welcome - participant %u, id %lld, world %lld, spawn (%.1f, %.1f, %.1f), heading %.2f",
    v->participant, v->dbid, v->worldid, v->spawnx, v->spawny, v->spawnz, v->spawnheading);

  /* Step 4: the floor module learns who the clone is -
     his participant id for the floor table, his name for
     the addressing rules. */
  FLOOR_SETSELF(v->floor, v->participant, v->name);

  /* Present and stationary: one intent at spawn heading. Axon
     integrates zero input as standing still, so no resend is
     needed while nothing changes. */
  if(v->canmove)
  {
    BRAIN_SENDINTENT(v, 0.0f, 0.0f, v->spawnheading, BUSPACKAGESTATE_IDLE);
    E("brain: movement intent sent (idle at spawn)");
  }

  /* Step 4: the recording indicator (design section
     12.3): while this brain is present it hears and
     remembers, and the indicator says so - sent once,
     here, where presence begins. The built Axon accepts
     the package and ignores it ("recording is a
     client-side concern in this design") and never
     relays one, so today no client shows it; the signal
     is on the wire, truthful, and the build log states
     the gap. */
  {
    char json[96];
    int jsonlen = snprintf(json, sizeof(json),
                           "{\"participant\": %u, \"recording\": true}",
                           v->participant);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_RECORDING, json, (uint32_t)jsonlen);
    E("brain: recording indicator sent (this brain hears and remembers "
      "while present); the built axon accepts and ignores it, so no "
      "client sees it yet");
  }
}

static void BRAIN_ONERROR(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  int code = 0;
  char message[256] = "";
  cJSON *json = cJSON_Parse(buffer);
  if(json)
  {
    cJSON *jcode = cJSON_GetObjectItemCaseSensitive(json, "code");
    cJSON *jmessage = cJSON_GetObjectItemCaseSensitive(json, "message");
    if(cJSON_IsNumber(jcode)) code = jcode->valueint;
    if(cJSON_IsString(jmessage)) snprintf(message, sizeof(message), "%s", jmessage->valuestring);
    cJSON_Delete(json);
  }

  E("brain: axon error %d: %s", code, message);
  /* A refused hello is never retried in a loop (design
     section 5); step 1 has no mid-session recovery either, so
     any error ends this brain. */
  v->failed = TRUE;
}

static void BRAIN_ONPRESENCE(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    return;
  }
  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "type");
  cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "name");
  cJSON *joined = cJSON_GetObjectItemCaseSensitive(json, "joined");
  if(cJSON_IsNumber(participant))
  {
    uint32_t who = (uint32_t)participant->valuedouble;
    if(cJSON_IsTrue(joined))
    {
      int peer = BRAIN_PEERFIND(v, who, TRUE);
      if(peer >= 0 && cJSON_IsString(type))
      {
        snprintf(v->peertype[peer], sizeof(v->peertype[peer]), "%s", type->valuestring);
      }
      if(peer >= 0 && cJSON_IsString(name))
      {
        snprintf(v->peername[peer], sizeof(v->peername[peer]), "%s", name->valuestring);
      }
      /* V2 layer 6: the participant becomes an entity of
         the world model, with the kind and name the
         presence package carries. */
      WORLDMODEL_PARTICIPANTJOIN(v->world, who,
                                 cJSON_IsString(type) ? type->valuestring : NULL,
                                 cJSON_IsString(name) ? name->valuestring : NULL);
      /* Step 4: the floor module's peer table is fed
         from the same presence - the addressing rules
         know only the participants presence named. */
      FLOOR_NOTEJOIN(v->floor, who,
                     cJSON_IsString(type) ? type->valuestring : NULL,
                     cJSON_IsString(name) ? name->valuestring : NULL);
      E("brain: participant %u joined", who);
      /* V2 layer 2 appraisal (design v2 section 3.3):
         someone arriving raises interest - and joy when
         it is someone he already knows, the design's "or
         joy if a loved person" with the circle's weighting
         still to come. His own arrival is not an event. */
      if(peer >= 0 && who != v->participant)
      {
        v->peerpresent[peer] = TRUE;
        char peername[128];
        BRAIN_SPEAKERNAME(v, who, peername, (int)sizeof(peername));
        BOOL known = v->memoryready && MEMORY_PERSONKNOWN(v->memory, peername);
        char reason[288];
        snprintf(reason, sizeof(reason), "participant %u (%s) arrived%s",
                 who, peername, known ? " - someone he knows" : "");
        EMOTION_APPRAISE(v->emotion,
                         known ? EMOTION_EVENT_ARRIVEDKNOWN : EMOTION_EVENT_ARRIVED,
                         reason);
        v->innerdirty = TRUE;
      }
      /* Step 5: the tiers' wake-by-arrival (design v1
         section 9.1's table names the events): a visitor
         entering the world wakes a sleeping clone - a
         fellow clone's arrival does not (his own kind
         keeps the world's hours) - and a human's arrival
         ends a doze. Nothing else wakes him from sleep:
         no text reaches a sleeping clone at all. */
      if(peer >= 0 && who != v->participant && v->resident)
      {
        BOOL isclone = strcmp(v->peertype[peer], "clone") == 0;
        if(v->schedule->tier == SCHEDULE_TIER_SLEEPING && !isclone)
        {
          BRAIN_RESIDENTWAKE(v, "a visitor entered the world");
        }
        else if(v->schedule->tier == SCHEDULE_TIER_DOZING &&
                strcmp(v->peertype[peer], "user") == 0)
        {
          BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_IDLE);
          v->lastactivityat = BRAIN_NOW();
          BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_AWAKE,
                                "a visitor entered the world");
        }
      }
    }
    else
    {
      /* V2 layer 6: the entity leaves the model with the
         participant. */
      WORLDMODEL_PARTICIPANTLEFT(v->world, who);
      /* Step 4: and leaves the floor table - claims,
         partnership, exchange and cooldown go with him. */
      FLOOR_NOTELEFT(v->floor, who);
      E("brain: participant %u left", who);
      /* Someone leaving appraises only when the visit
         mattered - they actually conversed (section 3.3). */
      int peer = BRAIN_PEERFIND(v, who, FALSE);
      if(peer >= 0 && who != v->participant)
      {
        v->peerpresent[peer] = FALSE;
        if(v->peerconversed[peer])
        {
          char reason[96];
          snprintf(reason, sizeof(reason), "participant %u left after a conversation", who);
          EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_LEFTAFTERVISIT, reason);
          v->innerdirty = TRUE;
        }
        /* V2 layer 3: the visit is complete - it becomes
           one experience now, its snapshot taken after the
           leaving appraisal above (the encoding moment). */
        BRAIN_VISITSTORE(v, peer);
      }
    }
  }
  cJSON_Delete(json);
}

static void BRAIN_ONSPEAKING(BRAIN *v, BUSPACKAGE *bp)
{
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    return;
  }
  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *speaking = cJSON_GetObjectItemCaseSensitive(json, "speaking");
  if(cJSON_IsNumber(participant))
  {
    E("brain: participant %u %s", (uint32_t)participant->valuedouble,
      cJSON_IsTrue(speaking) ? "speaking" : "silent");
    /* V2 layer 6: speaking is one of the entity's
       properties in the world model. */
    WORLDMODEL_SPEAKING(v->world, (uint32_t)participant->valuedouble,
                        cJSON_IsTrue(speaking));
    /* Step 4: speaking state is the floor's first
       signal - this package is what the arbitration of
       section 6.3 runs on between the brains. */
    FLOOR_SPEAKING(v->floor, (uint32_t)participant->valuedouble,
                   cJSON_IsTrue(speaking), BRAIN_NOW());
  }
  cJSON_Delete(json);
}

static void BRAIN_ONCHAT(BRAIN *v, BUSPACKAGE *bp)
{
  uint32_t speaker = 0;
  const uint8_t *text = NULL;
  uint32_t textlen = 0;
  if(!BUSPACKAGE_SPEAKER(bp, &speaker, &text, &textlen))
  {
    return;
  }
  if(speaker == v->participant)
  {
    return;
  }

  /* Step 5: the sleeping and dozing tiers' doors
     (design v1 section 9.1's table: in sleep nothing
     reaches him; in dozing only his name spoken by a
     human does). A sleeping clone takes no text up at
     all - not stored, not appraised, no visit, no
     spend; the line is logged once per speaker per
     sleep, so the night is not a log flood. A dozing
     clone wakes to his name in a human's text and the
     text then runs its normal course; any other text
     is let go the same quiet way. The gates stand
     before the turn machinery, so nothing here can open
     a turn, a floor claim or a think job. */
  if(v->resident && v->schedule &&
      (v->schedule->tier == SCHEDULE_TIER_SLEEPING ||
       v->schedule->tier == SCHEDULE_TIER_DOZING))
  {
    char gatecopy[BRAIN_TEXTCAP];
    uint32_t gatelen = textlen;
    if(gatelen > sizeof(gatecopy) - 1)
    {
      gatelen = sizeof(gatecopy) - 1;
    }
    memcpy(gatecopy, text, gatelen);
    gatecopy[gatelen] = '\0';
    int peer = BRAIN_PEERFIND(v, speaker, FALSE);
    BOOL ishuman = peer >= 0 &&
                   strcmp(v->peertype[peer], "clone") != 0;
    if(v->schedule->tier == SCHEDULE_TIER_DOZING && ishuman &&
        FLOOR_NAMEMENTIONED(v->floor, gatecopy))
    {
      BRAIN_SENDINTENT(v, 0, 0, v->spawnheading, BUSPACKAGESTATE_IDLE);
      BRAIN_RESIDENTSETTIER(v, SCHEDULE_TIER_AWAKE,
                            "his name was spoken");
      E("brain: resident: he wakes from dozing - his name was spoken "
        "by participant %u", speaker);
      /* fall through: the text runs its normal course */
    }
    else
    {
      if(peer >= 0 && peer < BRAIN_MAXSPEAKERS && !v->sleeplines[peer])
      {
        v->sleeplines[peer] = TRUE;
        E("brain: text from participant %u not taken up (the clone is %s)",
          speaker, SCHEDULE_TIERNAME(v->schedule->tier));
      }
      return;
    }
  }

  /* Step 5: a text that reached him is the day's
     activity - the doze tier's idle clock reads it. */
  if(v->resident)
  {
    v->lastactivityat = BRAIN_NOW();
  }

  /* Step 4: another clone's text is no longer dropped
     here - it enters the same turn machinery as a human's
     and the decide gate judges it as chatter (bounded,
     budgeted, living room only), with the canned sentence
     below still recognised as a loop guard for a clone
     whose presence this brain never saw. Before step 4
     this function returned at exactly this point for a
     known clone: two brains would have talked forever. */

  char copy[BRAIN_TEXTCAP];
  uint32_t copylen = textlen;
  if(copylen > sizeof(copy) - 1)
  {
    copylen = sizeof(copy) - 1;
  }
  memcpy(copy, text, copylen);
  copy[copylen] = '\0';

  if(strcmp(copy, v->replytext) == 0)
  {
    E("brain: canned reply heard from participant %u; not answering (loop guard)", speaker);
    return;
  }

  int index = BRAIN_SPEAKERFIND(v, speaker, TRUE);
  if(index < 0)
  {
    E("brain: too many speakers; text from participant %u dropped", speaker);
    return;
  }

  if(v->replied[index])
  {
    /* A new chat after a completed reply always starts a
       new turn from this speaker. */
    v->replied[index] = FALSE;
    v->endstreamseen[index] = FALSE;
    v->waitlogged[index] = FALSE;
  }

  BOOL wasendstream = v->endstreamseen[index];
  snprintf(v->text[index], sizeof(v->text[index]), "%s", copy);
  v->hastext[index] = TRUE;
  v->lasttextat[index] = BRAIN_NOW();

  if(!wasendstream)
  {
    /* Step 4: a typed turn in progress is a floor claim
       until its endstream - the floor module's second
       signal, beside the speaking packages. The first
       chat of the turn opens it; later partials leave
       the opening time standing. */
    FLOOR_TURNOPEN(v->floor, speaker, v->lasttextat[index]);
  }

  if(wasendstream && !v->replied[index])
  {
    /* The first chat after the speaker's endstream is the
       STT final Axon owed us: answer it now. */
    BRAIN_REPLY(v, index);
    return;
  }

  E("brain: text from participant %u (%u chars)", speaker, textlen);
}

static void BRAIN_ONENDSTREAM(BRAIN *v, BUSPACKAGE *bp)
{
  if(bp->payloadlen == 0)
  {
    /* No speaker header: Axon's barge-in signal (a human
       started speaking over this clone's synthesised voice).
       Step 2 wires it: abort the running generation, so no
       further sentences are generated or sent. The human's
       own text follows the normal path and opens a new turn. */
    /* V2 layer 4: the human speaking takes the floor from
       a thought in flight too, not only from the reply. */
    THINK_ABORT(v->think);
    /* Step 4: his own floor claim ends with the cut -
       the human who barged in holds the floor now. */
    FLOOR_OWNEND(v->floor);
    if(v->generating && v->cortex)
    {
      CORTEX_ABORT(v->cortex, TRUE);
      /* V2 layer 2 appraisal: being cut off mid-speech is
         a sudden event - startle first, a flash of
         irritation, and the body tenses (section 3.3). */
      EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_INTERRUPTED,
                       "his reply was cut off mid-sentence (barge-in)");
      BODY_TENSIONADD(v->body, 8.0, "interrupted mid-sentence");
      v->innerdirty = TRUE;
      E("brain: endstream without speaker (barge-in signal); aborting generation for participant %u",
        v->genspeaker);
    }
    else
    {
      E("brain: endstream without speaker (barge-in signal); nothing to abort");
    }
    return;
  }

  BUSPACKAGESPEAKERHEADER header;
  memcpy(&header, bp->payload, sizeof(header));
  if(header.participant == v->participant)
  {
    return;
  }

  /* Step 4: the speaker's turn has ended - their floor
     claim closes with it, whatever the reply decides. */
  FLOOR_TURNCLOSE(v->floor, header.participant);

  int index = BRAIN_SPEAKERFIND(v, header.participant, TRUE);
  if(index < 0)
  {
    return;
  }
  if(!v->hastext[index])
  {
    /* End of an utterance whose text has not landed yet
       (its final is still coming): open the slot so the
       final is recognised when it arrives. */
    v->speaker[index] = header.participant;
    v->hastext[index] = TRUE;
    v->text[index][0] = '\0';
    v->replied[index] = FALSE;
  }
  v->endstreamseen[index] = TRUE;
  v->endstreamat[index] = BRAIN_NOW();
  E("brain: endstream from participant %u", header.participant);
}

/* The wire's movement state as the world model's word
   for it: sitting is sitting; idle, walking and running
   all stand on two feet (the consequence table's
   "standing"). */
static const char *BRAIN_STATETEXT(uint8_t state)
{
  switch(state)
  {
    case BUSPACKAGESTATE_SIT:
      return "sitting";
    case BUSPACKAGESTATE_WALK:
      return "walking";
    case BUSPACKAGESTATE_RUN:
      return "running";
    default:
      return "standing";
  }
}

static void BRAIN_ONMOVEMENT(BRAIN *v, BUSPACKAGE *bp)
{
  uint32_t count;
  memcpy(&count, bp->payload, sizeof(count));
  v->nearbycount = (int)count;

  for(uint32_t i = 0; i < count; i++)
  {
    BUSPACKAGEMOVESTATE state;
    memcpy(&state, bp->payload + sizeof(uint32_t) + i * sizeof(BUSPACKAGEMOVESTATE), sizeof(state));
    if(state.participant == v->participant)
    {
      v->ownx = state.px;
      v->owny = state.py;
      v->ownz = state.pz;
      /* V2 layer 6: the clone's own entity keeps his
         place, state and room in the world model. */
      WORLDMODEL_SELFUPDATE(v->world, state.px, state.py, state.pz,
                            BRAIN_STATETEXT(state.state), state.room);
    }
    else
    {
      int peer = BRAIN_PEERFIND(v, state.participant, TRUE);
      if(peer >= 0)
      {
        v->peerx[peer] = state.px;
        v->peerz[peer] = state.pz;
        v->peerhasposition[peer] = TRUE;
      }
      /* V2 layer 6: the same state lands in the world
         model as the participant entity's properties. A
         crossing into the hearing band after a far
         sighting is someone approaching: appraised here,
         once per crossing, with the design's arrival
         appraisal (section 3.3) - the presence appraisal
         covers the join itself, so nothing is appraised
         twice. */
      int events = WORLDMODEL_POSITION(v->world, state.participant,
                                       state.px, state.py, state.pz,
                                       state.heading, state.speed,
                                       BRAIN_STATETEXT(state.state), state.room,
                                       v->ownx, v->owny, v->ownz);
      if(events & WORLDMODEL_EVENT_APPROACHED)
      {
        char peername[128];
        BRAIN_SPEAKERNAME(v, state.participant, peername, (int)sizeof(peername));
        char reason[288];
        snprintf(reason, sizeof(reason), "participant %u (%s) came near",
                 state.participant, peername);
        EMOTION_APPRAISE(v->emotion, EMOTION_EVENT_ARRIVED, reason);
        v->innerdirty = TRUE;
      }
    }
  }
}

/* Step 4: a recording indicator arriving (design
   section 12.3). The built Axon never sends one - it
   accepts a client's and ignores it - so this path
   stands ready for the day a relay exists: the clone
   learns that a brain near him is hearing and
   remembering, and notes it. No behaviour follows from
   another's indicator in this step; his own indicator
   is the one he sends at the welcome. */
static void BRAIN_ONRECORDING(BRAIN *v, BUSPACKAGE *bp)
{
  (void)v; /* the note is the whole handling in this step */
  char buffer[BUSPACKAGE_MAXPAYLOAD + 1];
  memcpy(buffer, bp->payload, bp->payloadlen);
  buffer[bp->payloadlen] = '\0';

  cJSON *json = cJSON_Parse(buffer);
  if(!json)
  {
    return;
  }
  cJSON *participant = cJSON_GetObjectItemCaseSensitive(json, "participant");
  cJSON *recording = cJSON_GetObjectItemCaseSensitive(json, "recording");
  if(cJSON_IsNumber(participant))
  {
    E("brain: recording indicator from participant %u: %s "
      "(the built axon never relays one; noted, nothing follows from it here)",
      (uint32_t)participant->valuedouble,
      cJSON_IsTrue(recording) ? "remembering" : "not remembering");
  }
  cJSON_Delete(json);
}

static void BRAIN_ONPACKAGE(void *owner, BUSPACKAGE *bp)
{
  BRAIN *v = (BRAIN *)owner;

  if(!BUSPACKAGE_VALIDATE(bp))
  {
    E("brain: invalid package from axon dropped (type %u, payloadlen %u)", bp->type, bp->payloadlen);
    return;
  }

  switch(bp->type)
  {
    case BUSPACKAGEMT_WELCOME:
      BRAIN_ONWELCOME(v, bp);
      break;

    case BUSPACKAGEMT_ERROR:
      BRAIN_ONERROR(v, bp);
      break;

    case BUSPACKAGEMT_PRESENCE:
      BRAIN_ONPRESENCE(v, bp);
      break;

    case BUSPACKAGEMT_SPEAKING:
      BRAIN_ONSPEAKING(v, bp);
      break;

    case BUSPACKAGEMT_CHAT:
      BRAIN_ONCHAT(v, bp);
      break;

    case BUSPACKAGEMT_ENDSTREAM:
      BRAIN_ONENDSTREAM(v, bp);
      break;

    case BUSPACKAGEMT_MOVEMENT:
      BRAIN_ONMOVEMENT(v, bp);
      break;

    case BUSPACKAGEMT_PCM:
      /* Brains is text-only in the normal path (design
         section 12); Axon does not send clones PCM. Count
         and drop. */
      v->pcmignored++;
      if(v->pcmignored == 1)
      {
        E("brain: pcm package ignored (brains is text-only)");
      }
      break;

    case BUSPACKAGEMT_STATE:
      E("brain: state package received (built axon never sends one; ignored)");
      break;

    case BUSPACKAGEMT_RECORDING:
      BRAIN_ONRECORDING(v, bp);
      break;

    case BUSPACKAGEMT_PONG:
      break;

    default:
      E("brain: unexpected package type %u ignored", bp->type);
      break;
  }
}

static void BRAIN_ONESTABLISHED(void *owner)
{
  BRAIN *v = (BRAIN *)owner;

  /* The hello is the first package on the connection -
     nothing may precede it (design section 12). Credentials
     are copied at most 127 bytes per field, so the fixed
     fields stay NUL-padded; their values are never logged. */
  BUSPACKAGEHELLO hello;
  memset(&hello, 0, sizeof(hello));
  size_t keylen = strlen(v->apikey);
  if(keylen > 127)
  {
    keylen = 127;
  }
  memcpy(hello.apikey, v->apikey, keylen);
  size_t userlen = strlen(v->userid);
  if(userlen > 127)
  {
    userlen = 127;
  }
  memcpy(hello.userid, v->userid, userlen);

  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_HELLO, &hello, sizeof(hello));
  E("brain: connected to axon, hello sent");
}

static void BRAIN_ONDISCONNECT(void *owner)
{
  BRAIN *v = (BRAIN *)owner;
  if(v->stopped)
  {
    return;
  }
  E("brain: connection to axon lost");
  /* Step 1 has no reconnect yet: the clone leaves, like any
     departing participant, and the process stops so a
     supervisor can restart it (design section 10 lists
     reconnect with backoff; it is not part of this step). */
  v->failed = TRUE;
}

BRAIN *BRAIN_CREATE(CONFIG *config)
{
  BRAIN *v = malloc(sizeof(BRAIN));
  if(!v)
  {
    return NULL;
  }
  memset(v, 0, sizeof(BRAIN));
  snprintf(v->apikey, sizeof(v->apikey), "%s", config->apikey);
  snprintf(v->userid, sizeof(v->userid), "%s", config->userid);
  snprintf(v->replytext, sizeof(v->replytext), "%s", config->replytext);
  snprintf(v->cortexbaseurl, sizeof(v->cortexbaseurl), "%s", config->cortexbaseurl);
  snprintf(v->cortexapikey, sizeof(v->cortexapikey), "%s", config->cortexapikey);
  snprintf(v->llmmodel, sizeof(v->llmmodel), "%s", config->llmmodel);
  snprintf(v->persona, sizeof(v->persona), "%s", config->persona);
  snprintf(v->cardfacts, sizeof(v->cardfacts), "%s", config->cardfacts);
  snprintf(v->fallbacktext, sizeof(v->fallbacktext), "%s", config->fallbacktext);
  snprintf(v->llmroute, sizeof(v->llmroute), "%s", config->llmroute);
  snprintf(v->biographypath, sizeof(v->biographypath), "%s", config->biographypath);
  snprintf(v->apibaseurl, sizeof(v->apibaseurl), "%s", config->apibaseurl);
  snprintf(v->graceline, sizeof(v->graceline), "%s", config->graceline);
  snprintf(v->memoryhost, sizeof(v->memoryhost), "%s", config->memoryhost);
  v->memoryport = config->memoryport;
  snprintf(v->memoryuser, sizeof(v->memoryuser), "%s", config->memoryuser);
  snprintf(v->memorypassword, sizeof(v->memorypassword), "%s", config->memorypassword);
  snprintf(v->memorykey, sizeof(v->memorykey), "%s", config->memorykey);
  snprintf(v->embedmodel, sizeof(v->embedmodel), "%s", config->embedmodel);
  v->recallcandidates = config->recallcandidates;
  v->recalltop = config->recalltop;
  v->stagemaxturns = config->stagemaxturns;
  v->stagemaxlines = config->stagemaxlines;
  snprintf(v->thinkmodel, sizeof(v->thinkmodel), "%s", config->thinkmodel);
  v->thinktickseconds = config->thinktickseconds;
  v->thinkidleseconds = config->thinkidleseconds;
  v->thinkbudgetperhour = config->thinkbudgetperhour;
  v->thinkmaxperconversation = config->thinkmaxperconversation;
  v->thinkmaxtokens = config->thinkmaxtokens;
  v->consolidationbudgetpernight = config->consolidationbudgetpernight;
  v->thinkdroomstart = config->thinkdroomstart;
  v->thinkdroomminutes = config->thinkdroomminutes;
  /* The section 5.3 score weights, normalised to sum 1;
     a non-positive total falls back to the design's
     starting proportions. */
  {
    double weights[5] = {(double)config->weightvector, (double)config->weightemotion,
                         (double)config->weightkeyword, (double)config->weightimportance,
                         (double)config->weightrecency};
    double total = 0.0;
    for(int i = 0; i < 5; i++)
    {
      if(weights[i] < 0.0)
      {
        weights[i] = 0.0;
      }
      total += weights[i];
    }
    if(total <= 0.0)
    {
      weights[0] = 40.0;
      weights[1] = 25.0;
      weights[2] = 15.0;
      weights[3] = 10.0;
      weights[4] = 10.0;
      total = 100.0;
    }
    for(int i = 0; i < 5; i++)
    {
      v->recallweights[i] = weights[i] / total;
    }
  }
  E("brain: hybrid retrieval configured (embedmodel %s, candidates %d, top %d; v2 layer 3)",
    v->embedmodel, v->recallcandidates, v->recalltop);
  pthread_mutex_init(&v->genlock, NULL);

  /* V2 layer 2: the inner state starts at its baselines;
     a stored state replaces them when the memory connects
     (BRAIN_INNERLOAD). Without a memorykey they are the
     whole story - RAM only, like the step-2 history. */
  v->emotion = EMOTION_CREATE();
  v->body = BODY_CREATE();
  if(!v->emotion || !v->body)
  {
    EMOTION_DESTROY(v->emotion);
    BODY_DESTROY(v->body);
    pthread_mutex_destroy(&v->genlock);
    free(v);
    return NULL;
  }
  E("brain: inner state on (emotion and body at baseline; v2 layer 2)");

  /* V2 layer 6: the world model starts with only the
     clone's own entity in it; the map lands in the step-3
     setup (BRAIN_MAPFETCH) and the other entities land
     with the packages that carry them. */
  v->world = WORLDMODEL_CREATE();
  if(!v->world)
  {
    EMOTION_DESTROY(v->emotion);
    BODY_DESTROY(v->body);
    pthread_mutex_destroy(&v->genlock);
    free(v);
    return NULL;
  }
  E("brain: world model on (entities as property lists; v2 layer 6)");

  /* Step 4: arbitration and autonomy. The rules snapshot
     is the clone's configuration at the design's defaults
     (autonomy responsive unless configured otherwise):
     no channel carries a world's rules to Brains yet -
     the law book's data home is an open question
     (decision 53) - so the gate consults this snapshot
     and behaviour is the default until a channel lands.
     The clone's name joins at the welcome. */
  v->floor = FLOOR_CREATE("", config->cloneautonomy,
                          config->chatterbudgetperhour,
                          config->chattermaxexchange,
                          config->chattercooldownseconds,
                          config->turntimeoutseconds);
  if(!v->floor)
  {
    WORLDMODEL_DESTROY(v->world);
    EMOTION_DESTROY(v->emotion);
    BODY_DESTROY(v->body);
    pthread_mutex_destroy(&v->genlock);
    free(v);
    return NULL;
  }
  E("brain: arbitration on (autonomy %s, chatter budget %d turns/hour, "
    "exchange bound %d, cooldown %d s, turn timeout %d s; the rules "
    "snapshot is the configuration - no world-rules channel exists yet)",
    config->cloneautonomy, config->chatterbudgetperhour,
    config->chattermaxexchange, config->chattercooldownseconds,
    config->turntimeoutseconds);

  /* Step 5: resident life. The schedule module holds the
     day's numbers from the config - the wake/sleep times
     are consolidated decision 19's open question, so they
     live here as configuration with a human day as the
     default, never as decided constants. Whether the
     rhythm RUNS is the clone record's word (resident),
     learned in the step-3 setup; until then the tier
     stands awake. The clone row's schedule JSON (decision
     18) is not read: no decision shapes its keys yet, and
     this build does not invent them. */
  snprintf(v->cloneautonomy, sizeof(v->cloneautonomy), "%s",
           config->cloneautonomy);
  v->sleepstart = config->sleepstart;
  v->sleepminutes = config->sleepminutes;
  v->winddownminutes = config->winddownminutes;
  v->dozeafterseconds = config->dozeafterseconds;
  v->drivewishlevel = config->drivewishlevel;
  v->schedule = SCHEDULE_CREATE(config->sleepstart, config->sleepminutes,
                                config->winddownminutes,
                                config->dozeafterseconds,
                                config->drivewishlevel);
  if(!v->schedule)
  {
    FLOOR_DESTROY(v->floor);
    WORLDMODEL_DESTROY(v->world);
    EMOTION_DESTROY(v->emotion);
    BODY_DESTROY(v->body);
    pthread_mutex_destroy(&v->genlock);
    free(v);
    return NULL;
  }
  E("brain: resident life configured (sleep %02d:%02d for %d min, wind-down "
    "%d min, doze after %d s, drive wish level %d; it runs only for a "
    "resident clone - v1 step 5)",
    config->sleepstart / 60, config->sleepstart % 60, config->sleepminutes,
    config->winddownminutes, config->dozeafterseconds,
    config->drivewishlevel);

  /* Step 3 is on exactly when a memorykey is configured.
     Without one the brain runs as step 2 and says so,
     plainly, once. The setup itself waits for the welcome:
     the clone id names the memory database. */
  v->memoryenabled = v->memorykey[0] != '\0';
  if(!v->memoryenabled)
  {
    E("brain: persistent memory is off (no memorykey in the config); running as step 2");
  }

  /* The LLM route of step 2: Cortex only. No base URL keeps
     the step-1 canned behaviour; any other route name is
     logged once and answers the fallback text (the Grok
     client is for testing / GPU-less deployments and is a
     later step - the gate exists, the client does not). */
  if(v->cortexbaseurl[0] && strcmp(v->llmroute, "cortex") == 0)
  {
    v->cortex = CORTEX_CREATE(v->cortexbaseurl, v->cortexapikey, v->llmmodel);
    if(v->cortex)
    {
      E("brain: llm route cortex, model %s", v->llmmodel);
    }
    else
    {
      v->usefallback = TRUE;
      E("brain: cortex client could not be created; replies will use the fallback text");
    }
  }
  else if(v->cortexbaseurl[0])
  {
    v->usefallback = TRUE;
    E("brain: llmroute '%s' is not built in step 2 (only cortex); replies will use the fallback text",
      v->llmroute);
  }

  v->client = AXONCLIENT_CREATE(config->axonurl, v, BRAIN_ONPACKAGE, BRAIN_ONESTABLISHED, BRAIN_ONDISCONNECT);
  if(!v->client)
  {
    CORTEX_DESTROY(v->cortex);
    EMOTION_DESTROY(v->emotion);
    BODY_DESTROY(v->body);
    WORLDMODEL_DESTROY(v->world);
    FLOOR_DESTROY(v->floor);
    SCHEDULE_DESTROY(v->schedule);
    pthread_mutex_destroy(&v->genlock);
    free(v);
    return NULL;
  }
  return v;
}

void BRAIN_DESTROY(BRAIN *v)
{
  if(!v)
  {
    return;
  }
  if(v->generating)
  {
    /* A generation outliving the brain would write into
       freed memory: stop it first, always. */
    if(v->cortex)
    {
      CORTEX_ABORT(v->cortex, TRUE);
    }
    pthread_join(v->genthread, NULL);
    v->generating = FALSE;
  }
  if(v->client)
  {
    AXONCLIENT_DESTROY(v->client);
  }
  CORTEX_DESTROY(v->cortex);
  EMOTION_DESTROY(v->emotion);
  BODY_DESTROY(v->body);
  WORLDMODEL_DESTROY(v->world);
  FLOOR_DESTROY(v->floor);
  SCHEDULE_DESTROY(v->schedule);
  /* V2 layer 4 teardown: the think thread goes before the
     metering it reports through and the memory handle it
     reads and writes. */
  THINK_DESTROY(v->think);
  MEMORY_DESTROY(v->thinkmemory);
  /* Step 3 teardown, inside out: the metering thread goes
     first (it uses the api client and its memory handle),
     then the handles it used, then the main handle. */
  METERING_DESTROY(v->metering);
  MEMORY_DESTROY(v->sendermemory);
  MEMORY_DESTROY(v->memory);
  YVONTAAPI_DESTROY(v->api);
  memset(v->memorykey, 0, sizeof(v->memorykey));
  memset(v->memorypassword, 0, sizeof(v->memorypassword));
  pthread_mutex_destroy(&v->genlock);
  free(v);
}

void BRAIN_TICK(BRAIN *v)
{
  if(!v || !v->welcomed || v->failed)
  {
    return;
  }

  if(v->memoryenabled && !v->memoryready)
  {
    /* The step-3 setup gate: until the memory is up and
       the key has proven itself, no generation is pumped
       and no turn is answered (BRAIN_REPLY holds the same
       gate for the direct path). Attempts are throttled;
       the clone is present, and silent, meanwhile. */
    double now = BRAIN_NOW();
    if(now >= v->memoryretryat)
    {
      v->memoryretryat = now + 10.0;
      BRAIN_MEMORYCONNECT(v);
    }
    return;
  }

  if(v->memoryready)
  {
    BRAIN_BALANCESTEP(v);
  }

  BRAIN_INNERTICK(v);

  BRAIN_THINKSTEP(v);

  /* Step 5: the resident step - tiers, walks, the plan's
     freshness - on its own one-second clock, and only
     for a resident clone (the step itself checks). */
  BRAIN_RESIDENTSTEP(v);

  BRAIN_GENPUMP(v);

  double now = BRAIN_NOW();
  /* Step 4: the floor's own clock - the world-rule turn
     timeout, when the rules snapshot carries one. */
  FLOOR_TICK(v->floor, now);
  for(int i = 0; i < BRAIN_MAXSPEAKERS; i++)
  {
    if(!v->hastext[i] || v->replied[i] || v->text[i][0] == '\0')
    {
      continue;
    }
    if(v->endstreamseen[i])
    {
      if(now - v->endstreamat[i] >= BRAIN_FINALGRACE)
      {
        BRAIN_REPLY(v, i);
      }
    }
    else if(now - v->lasttextat[i] >= BRAIN_SETTLE)
    {
      BRAIN_REPLY(v, i);
    }
  }
}

void BRAIN_STOP(BRAIN *v)
{
  if(!v || v->stopped)
  {
    return;
  }
  v->stopped = TRUE;
  /* V2 layer 3: visits still open are stored before
     anything else - a conversation the process ends
     mid-way is still an experience (the departure is the
     process's, not the visitor's). */
  if(v->memoryready)
  {
    for(int i = 0; i < v->peercount; i++)
    {
      BRAIN_VISITSTORE(v, i);
    }
  }
  /* The inner state is saved before the bye: a restart
     must find the feelings as they were left (design v2
     section 3.2), and this line is the one the next
     start's load line is checked against. */
  if(v->memoryready)
  {
    BRAIN_INNERSAVE(v);
    v->innerdirty = FALSE;
    BRAIN_INNERSUMMARY(v, "saved");
  }
  if(v->generating)
  {
    /* Stop the generation before the bye: the clone leaves
       mid-sentence rather than finishing it. */
    if(v->cortex)
    {
      CORTEX_ABORT(v->cortex, TRUE);
    }
    pthread_join(v->genthread, NULL);
    v->generating = FALSE;
    v->gendone = FALSE;
  }
  if(v->welcomed && AXONCLIENT_CONNECTED(v->client))
  {
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_BYE, NULL, 0);
    E("brain: bye sent");
  }
}

BOOL BRAIN_FAILED(BRAIN *v)
{
  if(!v)
  {
    return TRUE;
  }
  return v->failed;
}
