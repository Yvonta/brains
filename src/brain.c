#include "brain.h"

#include <math.h>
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
  if(METERING_REPORT(v->metering, v->memory, v->llmroute, units,
                     requestid, (int)sizeof(requestid)))
  {
    E("brain: metered reply to participant %u: %lld llm units (requestid %s, via outbox)",
      v->genspeaker, units, requestid);
  }
}

/* The post-welcome setup of step 3, attempted from
   BRAIN_TICK until it lands: clone record, balance, memory
   (connect + canary + history load), metering. Any failure
   leaves memoryready false and the clone silent - no
   memory, no conversation - and the tick retries. */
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

  v->metering = METERING_CREATE(sendermemory, v->api, v->dbid, v->balance, v->balanceknown);
  if(!v->metering)
  {
    MEMORY_DESTROY(sendermemory);
    MEMORY_DESTROY(memory);
    E("brain: metering could not start; not conversing. Retrying.");
    return;
  }

  v->memory = memory;
  v->sendermemory = sendermemory;
  v->memoryready = TRUE;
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

/* One generated sentence, from the worker thread: queue it
   for the main loop to send, and keep the full reply text
   for the history. Nothing here touches the Axon client -
   that stays on the main thread. */
static void BRAIN_ONSENTENCE(void *owner, const char *sentence)
{
  BRAIN *v = (BRAIN *)owner;
  pthread_mutex_lock(&v->genlock);
  if(v->genqueuecount < BRAIN_MAXQUEUESENTENCES)
  {
    int tail = (v->genqueuehead + v->genqueuecount) % BRAIN_MAXQUEUESENTENCES;
    snprintf(v->genqueue[tail], sizeof(v->genqueue[tail]), "%s", sentence);
    v->genqueuecount++;
  }
  size_t used = strlen(v->genreply);
  if(used > 0 && used + 1 < sizeof(v->genreply))
  {
    v->genreply[used++] = ' ';
    v->genreply[used] = '\0';
  }
  size_t room = sizeof(v->genreply) - used - 1;
  size_t add = strlen(sentence);
  if(add > room)
  {
    add = room;
  }
  memcpy(v->genreply + used, sentence, add);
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

/* Assemble the prompt for one turn into v->genmessages:
   the system message (persona + the clone's own name + who
   it is talking with), the session history, and the new
   text. A snapshot: the worker thread reads it while the
   main loop keeps living. */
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
  char usertext[BRAIN_TEXTCAP];
  snprintf(clonename, sizeof(clonename), "%s", v->name);
  snprintf(persona, sizeof(persona), "%s", v->persona);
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
  if(clonename[0])
  {
    used += (size_t)snprintf(system->content + used, sizeof(system->content) - used,
                             "Your name is %s.\n", clonename);
  }
  snprintf(system->content + used, sizeof(system->content) - used,
           "You are talking with %s.", speakername);

  for(int i = 0; i < v->historycount && count < CORTEX_MAXMESSAGES - 1; i++)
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

/* Take one speaker's final text as a turn and answer it.
 * Client -> server chat carries no speaker header; Axon
   adds it when relaying. Three ways, by configuration:
   the step-1 canned sentence (no Cortex configured), the
   fallback sentence (a route step 2 does not build), or a
   real generation on the worker thread. While a generation
   is running a new turn waits: BRAIN_TICK calls back once
   the floor is free. */
static void BRAIN_REPLY(BRAIN *v, int index)
{
  uint32_t speaker = v->speaker[index];

  if(v->generating)
  {
    return;
  }
  v->replied[index] = TRUE;

  if(v->memoryenabled && !v->memoryready)
  {
    /* Step 3's hard rule (design v2 section 9.4): with a
       memorykey configured but no working memory, the
       clone does not converse at all. The setup retries
       from BRAIN_TICK meanwhile. */
    E("brain: not replying to participant %u: memory is not available (no memory, no conversation)",
      speaker);
    return;
  }

  if(!v->canspeak)
  {
    E("brain: final text from participant %u, but canspeak is false; not replying", speaker);
    return;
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

  if(!v->cortex && !v->usefallback)
  {
    int textlen = (int)strlen(v->replytext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->replytext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_PERSISTUSER(v, index);
    BRAIN_PERSISTASSISTANT(v, v->replytext);
    BRAIN_TOUCHPERSON(v, speaker);
    E("brain: replied to participant %u (%d chars) + endstream", speaker, textlen);
    return;
  }

  if(v->usefallback)
  {
    int textlen = (int)strlen(v->fallbacktext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_PERSISTUSER(v, index);
    BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
    BRAIN_TOUCHPERSON(v, speaker);
    E("brain: replied to participant %u with the fallback text (llm route '%s' is not built in step 2)",
      speaker, v->llmroute);
    return;
  }

  /* Insufficient credits (design section 11.4): a turn that
     starts on a known-zero balance never reaches the LLM.
     The in-flight turn - a generation already running - is
     never cut off; it finishes in BRAIN_GENPUMP. Here the
     one graceful line is delivered, and after that the
     clone stays present but quiet. The clone never asks a
     visitor for credits. */
  if(v->balanceknown && v->balance <= 0)
  {
    char speakername[128];
    BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
    BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
    BRAIN_PERSISTUSER(v, index);
    if(!v->gracesent)
    {
      int textlen = (int)strlen(v->graceline);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->graceline, (uint32_t)textlen);
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
      BRAIN_HISTORYADD(v, "assistant", "", v->graceline);
      BRAIN_PERSISTASSISTANT(v, v->graceline);
      v->gracesent = TRUE;
      E("brain: balance is zero; graceful line delivered to participant %u - "
        "the clone is now present but quiet", speaker);
    }
    else if(!v->quietlogged)
    {
      v->quietlogged = TRUE;
      E("brain: not replying to participant %u: the balance is zero and the clone is quiet",
        speaker);
    }
    BRAIN_TOUCHPERSON(v, speaker);
    return;
  }

  /* The LLM path: snapshot the prompt, remember the turn,
     and generate on the worker thread. BRAIN_GENPUMP
     streams the sentences out and closes the turn. */
  BRAIN_BUILDREQUEST(v, index);

  char speakername[128];
  BRAIN_SPEAKERNAME(v, speaker, speakername, (int)sizeof(speakername));
  BRAIN_HISTORYADD(v, "user", speakername, v->text[index]);
  BRAIN_PERSISTUSER(v, index);

  pthread_mutex_lock(&v->genlock);
  v->genqueuehead = 0;
  v->genqueuecount = 0;
  v->genreply[0] = '\0';
  v->gendone = FALSE;
  v->genstatus = CORTEX_FAILED;
  v->genprompttokens = 0;
  v->genevaltokens = 0;
  pthread_mutex_unlock(&v->genlock);
  v->genspeaker = speaker;
  v->genfinalat = BRAIN_NOW();
  v->genfirstat = 0;
  v->gensentences = 0;

  CORTEX_ABORT(v->cortex, FALSE);
  v->generating = TRUE;
  if(pthread_create(&v->genthread, NULL, BRAIN_GENTHREAD, v) != 0)
  {
    v->generating = FALSE;
    E("brain: could not start the generation thread; answering with the fallback text");
    int textlen = (int)strlen(v->fallbacktext);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_CHAT, v->fallbacktext, (uint32_t)textlen);
    BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
    BRAIN_HISTORYADD(v, "assistant", "", v->fallbacktext);
    BRAIN_PERSISTASSISTANT(v, v->fallbacktext);
    BRAIN_TOUCHPERSON(v, speaker);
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
   final text in, first sentence out, total. */
static void BRAIN_GENPUMP(BRAIN *v)
{
  if(!v->generating)
  {
    return;
  }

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
    }
    v->gensentences++;
  }

  pthread_mutex_lock(&v->genlock);
  BOOL done = v->gendone;
  int status = v->genstatus;
  pthread_mutex_unlock(&v->genlock);
  if(!done)
  {
    return;
  }

  pthread_join(v->genthread, NULL);
  v->generating = FALSE;
  v->gendone = FALSE;

  double now = BRAIN_NOW();
  int totalms = (int)((now - v->genfinalat) * 1000.0);
  int firstms = v->genfirstat > 0 ? (int)((v->genfirstat - v->genfinalat) * 1000.0) : -1;

  if(status == CORTEX_ABORTED)
  {
    /* Sentences already sent were delivered, and delivered
       work is metered (design section 11.3); the partial
       reply itself stays out of the history, as step 2
       settled. When the abort cut the stream before its
       final object there are no token counts, and
       BRAIN_METERREPLY logs that instead of guessing. */
    if(v->gensentences > 0)
    {
      BRAIN_METERREPLY(v);
    }
    E("brain: generation for participant %u aborted after %d sentence(s), %d ms; no further sentences sent",
      v->genspeaker, v->gensentences, totalms);
    return;
  }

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
      BRAIN_TOUCHPERSON(v, v->genspeaker);
      E("brain: llm reply to participant %u failed; fallback text sent (total %d ms)",
        v->genspeaker, totalms);
    }
    else
    {
      /* Part of the answer is already spoken; close the
         turn honestly with endstream. What was delivered
         is persisted and metered. */
      BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
      BRAIN_HISTORYADD(v, "assistant", "", v->genreply);
      BRAIN_PERSISTASSISTANT(v, v->genreply);
      BRAIN_TOUCHPERSON(v, v->genspeaker);
      BRAIN_METERREPLY(v);
      E("brain: llm reply to participant %u failed midway; endstream after %d sentence(s) "
        "(first sentence after %d ms, total %d ms)",
        v->genspeaker, v->gensentences, firstms, totalms);
    }
    return;
  }

  BRAIN_SENDPACKAGE(v, BUSPACKAGEMT_ENDSTREAM, NULL, 0);
  BRAIN_HISTORYADD(v, "assistant", "", v->genreply);
  BRAIN_PERSISTASSISTANT(v, v->genreply);
  BRAIN_TOUCHPERSON(v, v->genspeaker);
  BRAIN_METERREPLY(v);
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

  E("brain: welcome - participant %u, id %lld, world %lld, spawn (%.1f, %.1f, %.1f), heading %.2f",
    v->participant, v->dbid, v->worldid, v->spawnx, v->spawny, v->spawnz, v->spawnheading);

  /* Present and stationary: one intent at spawn heading. Axon
     integrates zero input as standing still, so no resend is
     needed while nothing changes. */
  if(v->canmove)
  {
    BRAIN_SENDINTENT(v, 0.0f, 0.0f, v->spawnheading, BUSPACKAGESTATE_IDLE);
    E("brain: movement intent sent (idle at spawn)");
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
      E("brain: participant %u joined", who);
    }
    else
    {
      E("brain: participant %u left", who);
    }
  }
  cJSON_Delete(json);
}

static void BRAIN_ONSPEAKING(BRAIN *v, BUSPACKAGE *bp)
{
  (void)v;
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

  /* Brains never answers another clone in step 1/2: two
     brains would talk to each other forever (clone-to-clone
     conversation is step 4, with budgets). Presence tells
     the type when it was seen; the canned sentence itself
     is also recognised, for a clone that was already present
     before this brain joined (no presence was seen). */
  int peer = BRAIN_PEERFIND(v, speaker, FALSE);
  if(peer >= 0 && strcmp(v->peertype[peer], "clone") == 0)
  {
    E("brain: text from clone participant %u ignored (step 1 answers humans)", speaker);
    return;
  }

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
  }

  BOOL wasendstream = v->endstreamseen[index];
  snprintf(v->text[index], sizeof(v->text[index]), "%s", copy);
  v->hastext[index] = TRUE;
  v->lasttextat[index] = BRAIN_NOW();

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
    if(v->generating && v->cortex)
    {
      CORTEX_ABORT(v->cortex, TRUE);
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
    }
    int peer = BRAIN_PEERFIND(v, state.participant, TRUE);
    if(peer >= 0)
    {
      v->peerx[peer] = state.px;
      v->peerz[peer] = state.pz;
      v->peerhasposition[peer] = TRUE;
    }
  }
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
  snprintf(v->fallbacktext, sizeof(v->fallbacktext), "%s", config->fallbacktext);
  snprintf(v->llmroute, sizeof(v->llmroute), "%s", config->llmroute);
  snprintf(v->apibaseurl, sizeof(v->apibaseurl), "%s", config->apibaseurl);
  snprintf(v->graceline, sizeof(v->graceline), "%s", config->graceline);
  snprintf(v->memoryhost, sizeof(v->memoryhost), "%s", config->memoryhost);
  v->memoryport = config->memoryport;
  snprintf(v->memoryuser, sizeof(v->memoryuser), "%s", config->memoryuser);
  snprintf(v->memorypassword, sizeof(v->memorypassword), "%s", config->memorypassword);
  snprintf(v->memorykey, sizeof(v->memorykey), "%s", config->memorykey);
  pthread_mutex_init(&v->genlock, NULL);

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

  BRAIN_GENPUMP(v);

  double now = BRAIN_NOW();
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
