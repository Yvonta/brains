#define _POSIX_C_SOURCE 200809L /* strtok_r, under -std=c11 */

#include "floor.h"

#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "log.h"

/* floor - arbitration and autonomy (v1 step 4). The
   header carries the design; this file is the mechanism:
   the floor table, the addressing judgement, and the
   decide gate. Everything here is main-thread state of
   the brain, like the world model - no locks, no store,
   no network. */

/* A word character for the addressing judgement: ASCII
   letters and digits, and any byte above ASCII (a name's
   accented letters are word characters, as in brain.c's
   shouting test). */
static BOOL FLOOR_WORDCHAR(unsigned char c)
{
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c >= 128;
}

/* Whether the word needle (one word, no spaces) stands in
   the text as a whole word, case-insensitively. */
static BOOL FLOOR_WORDSTANDS(const char *text, const char *word)
{
  if(!text || !word || !word[0])
  {
    return FALSE;
  }
  size_t wordlen = strlen(word);
  for(const char *p = text; *p; p++)
  {
    if(p != text && FLOOR_WORDCHAR((unsigned char)p[-1]))
    {
      continue;
    }
    size_t i = 0;
    while(i < wordlen && p[i] &&
          tolower((unsigned char)p[i]) == tolower((unsigned char)word[i]))
    {
      i++;
    }
    if(i == wordlen && !FLOOR_WORDCHAR((unsigned char)p[i]))
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* Whether a name is mentioned in a text: the full name as
   a phrase, or any single word of it of three letters or
   more standing alone - people address "Kloon Karel" as
   "Karel", and a group text that names "Bep" names Bep. */
static BOOL FLOOR_MENTIONS(const char *text, const char *name)
{
  if(!text || !name || !name[0])
  {
    return FALSE;
  }
  if(FLOOR_WORDSTANDS(text, name))
  {
    return TRUE;
  }
  char copy[FLOOR_NAMEMAX];
  snprintf(copy, sizeof(copy), "%s", name);
  char *save = NULL;
  for(char *word = strtok_r(copy, " \t", &save); word;
      word = strtok_r(NULL, " \t", &save))
  {
    if(strlen(word) >= 3 && FLOOR_WORDSTANDS(text, word))
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* The byte offset of the first whole-word stand of one
   word at or after `from`, or -1 (the scan runs over the
   whole text, so the word-boundary check sees the real
   preceding character at the seam too). */
static long FLOOR_WORDPOSFROM(const char *text, const char *word, long from)
{
  if(!text || !word || !word[0] || from < 0)
  {
    return -1;
  }
  size_t wordlen = strlen(word);
  for(const char *p = text + from; *p; p++)
  {
    if(p != text && FLOOR_WORDCHAR((unsigned char)p[-1]))
    {
      continue;
    }
    size_t i = 0;
    while(i < wordlen && p[i] &&
          tolower((unsigned char)p[i]) == tolower((unsigned char)word[i]))
    {
      i++;
    }
    if(i == wordlen && !FLOOR_WORDCHAR((unsigned char)p[i]))
    {
      return (long)(p - text);
    }
  }
  return -1;
}

/* Whether the mention at offset o (length len) is a
   vocative - the name spoken TO, set off from the
   sentence: at the start followed by a comma ("Karel,
   vertel"), after a greeting word ("Hallo Karel, ..."),
   or after a comma at the end or before another clause
   ("Waar is Henk heen, Karel?"). A name inside the
   sentence's grammar - the topic, the object - is not a
   vocative: "Waar is Henk heen" asks ABOUT Henk. */
static BOOL FLOOR_VOCATIVEAT(const char *text, long o, size_t len)
{
  char after = text[o + (long)len];
  BOOL start = o == 0;
  if(!start && o <= 6)
  {
    /* a lone greeting word before the name still opens
       the address: "Hallo Karel,", "Zeg Karel," */
    static const char *greetings[] = {"hallo", "hoi", "hey", "zeg", "dag"};
    for(size_t g = 0; g < sizeof(greetings) / sizeof(greetings[0]); g++)
    {
      size_t glen = strlen(greetings[g]);
      if((long)glen + 1 == o && text[glen] == ' ')
      {
        size_t i = 0;
        while(i < glen &&
              tolower((unsigned char)text[i]) == greetings[g][i])
        {
          i++;
        }
        if(i == glen)
        {
          start = TRUE;
        }
      }
    }
  }
  BOOL aftercomma = o >= 1 && text[o - 1] == ',';
  if(!aftercomma && o >= 2 && text[o - 1] == ' ' && text[o - 2] == ',')
  {
    aftercomma = TRUE;
  }
  if(after == ',' && (start || aftercomma))
  {
    return TRUE;
  }
  if((after == '\0' || after == '?' || after == '!' || after == '.') &&
      aftercomma)
  {
    return TRUE;
  }
  return FALSE;
}

/* The offset of a name's first vocative mention in the
   text, or -1: the full name as a phrase, or one of its
   words of three letters or more, standing in a vocative
   position (FLOOR_VOCATIVEAT). */
static long FLOOR_VOCATIVE(const char *text, const char *name)
{
  if(!text || !name || !name[0])
  {
    return -1;
  }
  long from = 0;
  while(TRUE)
  {
    long at = FLOOR_WORDPOSFROM(text, name, from);
    if(at < 0)
    {
      break;
    }
    if(FLOOR_VOCATIVEAT(text, at, strlen(name)))
    {
      return at;
    }
    from = at + 1;
  }
  char copy[FLOOR_NAMEMAX];
  snprintf(copy, sizeof(copy), "%s", name);
  char *save = NULL;
  for(char *word = strtok_r(copy, " \t", &save); word;
      word = strtok_r(NULL, " \t", &save))
  {
    if(strlen(word) < 3)
    {
      continue;
    }
    from = 0;
    while(TRUE)
    {
      long at = FLOOR_WORDPOSFROM(text, word, from);
      if(at < 0)
      {
        break;
      }
      if(FLOOR_VOCATIVEAT(text, at, strlen(word)))
      {
        return at;
      }
      from = at + 1;
    }
  }
  return -1;
}

static int FLOOR_PEERFIND(FLOOR *v, uint32_t participant, BOOL create)
{
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerid[i] == participant)
    {
      return i;
    }
  }
  if(!create || v->peercount >= FLOOR_MAXPEERS)
  {
    return -1;
  }
  int index = v->peercount++;
  v->peerid[index] = participant;
  v->peertype[index][0] = '\0';
  v->peername[index][0] = '\0';
  v->peerpresent[index] = FALSE;
  v->peerspeaking[index] = FALSE;
  v->speakingat[index] = 0.0;
  v->peerturnopen[index] = FALSE;
  v->turnopenedat[index] = 0.0;
  return index;
}

static BOOL FLOOR_PEERISHUMAN(FLOOR *v, uint32_t participant)
{
  int peer = FLOOR_PEERFIND(v, participant, FALSE);
  if(peer < 0)
  {
    return TRUE; /* unknown kind: the conservative side */
  }
  return strcmp(v->peertype[peer], "clone") != 0;
}

FLOOR *FLOOR_CREATE(const char *clonename, const char *autonomy,
                    int chatterbudgetperhour, int chattermaxexchange,
                    int chattercooldownseconds, int turntimeoutseconds)
{
  FLOOR *v = (FLOOR *)calloc(1, sizeof(FLOOR));
  if(!v)
  {
    return NULL;
  }
  snprintf(v->clonename, sizeof(v->clonename), "%s",
           clonename ? clonename : "");
  snprintf(v->autonomy, sizeof(v->autonomy), "%s",
           autonomy ? autonomy : "responsive");
  v->chatterbudgetperhour = chatterbudgetperhour;
  v->chattermaxexchange = chattermaxexchange;
  v->chattercooldownseconds = chattercooldownseconds;
  v->turntimeoutseconds = turntimeoutseconds;
  return v;
}

void FLOOR_DESTROY(FLOOR *v)
{
  free(v);
}

void FLOOR_SETSELF(FLOOR *v, uint32_t participant, const char *name)
{
  if(!v)
  {
    return;
  }
  v->self = participant;
  if(name && name[0])
  {
    snprintf(v->clonename, sizeof(v->clonename), "%s", name);
  }
}

void FLOOR_NOTEJOIN(FLOOR *v, uint32_t participant, const char *type,
                    const char *name)
{
  if(!v || participant == 0 || participant == v->self)
  {
    return;
  }
  int peer = FLOOR_PEERFIND(v, participant, TRUE);
  if(peer < 0)
  {
    return;
  }
  if(type)
  {
    snprintf(v->peertype[peer], sizeof(v->peertype[peer]), "%s", type);
  }
  if(name)
  {
    snprintf(v->peername[peer], sizeof(v->peername[peer]), "%s", name);
  }
  v->peerpresent[peer] = TRUE;
  /* The conversation partner returning under a new
     participant id (he left; presence names him the
     same): the partnership rebinds to the new id. */
  if(v->partner == 0 && v->partnername[0] && name &&
      strcmp(name, v->partnername) == 0)
  {
    v->partner = participant;
  }
}

void FLOOR_NOTELEFT(FLOOR *v, uint32_t participant)
{
  if(!v)
  {
    return;
  }
  int peer = FLOOR_PEERFIND(v, participant, FALSE);
  if(peer >= 0)
  {
    v->peerpresent[peer] = FALSE;
    v->peerspeaking[peer] = FALSE;
    v->peerturnopen[peer] = FALSE;
  }
  if(v->partner == participant)
  {
    v->partner = 0;
  }
  if(v->exchangepeer == participant)
  {
    v->exchangepeer = 0;
    v->exchangeturns = 0;
  }
  if(v->cooldownpeer == participant)
  {
    v->cooldownpeer = 0;
    v->cooldownuntil = 0.0;
  }
}

void FLOOR_SPEAKING(FLOOR *v, uint32_t participant, BOOL speaking,
                    double now)
{
  if(!v || participant == 0)
  {
    return;
  }
  if(participant == v->self)
  {
    v->selfspeaking = speaking;
    return;
  }
  int peer = FLOOR_PEERFIND(v, participant, TRUE);
  if(peer < 0)
  {
    return;
  }
  if(speaking && !v->peerspeaking[peer])
  {
    v->speakingat[peer] = now;
  }
  v->peerspeaking[peer] = speaking;
}

void FLOOR_TURNOPEN(FLOOR *v, uint32_t participant, double now)
{
  if(!v || participant == 0 || participant == v->self)
  {
    return;
  }
  int peer = FLOOR_PEERFIND(v, participant, TRUE);
  if(peer < 0)
  {
    return;
  }
  if(!v->peerturnopen[peer])
  {
    v->peerturnopen[peer] = TRUE;
    v->turnopenedat[peer] = now;
  }
}

void FLOOR_TURNCLOSE(FLOOR *v, uint32_t participant)
{
  if(!v)
  {
    return;
  }
  int peer = FLOOR_PEERFIND(v, participant, FALSE);
  if(peer >= 0)
  {
    v->peerturnopen[peer] = FALSE;
  }
}

void FLOOR_OWNSTART(FLOOR *v, double now)
{
  (void)now;
  if(!v)
  {
    return;
  }
  v->selfspeaking = TRUE;
}

void FLOOR_OWNEND(FLOOR *v)
{
  if(!v)
  {
    return;
  }
  v->selfspeaking = FALSE;
}

void FLOOR_TICK(FLOOR *v, double now)
{
  if(!v || v->turntimeoutseconds <= 0)
  {
    return;
  }
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerturnopen[i] &&
        now - v->turnopenedat[i] > (double)v->turntimeoutseconds)
    {
      v->peerturnopen[i] = FALSE;
      E("floor: participant %u held a turn open past the turn timeout "
        "(%d s, the world rule); the floor is free",
        v->peerid[i], v->turntimeoutseconds);
    }
  }
}

uint32_t FLOOR_HOLDER(FLOOR *v, BOOL *holderishuman)
{
  if(holderishuman)
  {
    *holderishuman = FALSE;
  }
  if(!v)
  {
    return 0;
  }
  uint32_t holder = 0;
  double latest = 0.0;
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i] && v->peerspeaking[i] &&
        (holder == 0 || v->speakingat[i] >= latest))
    {
      holder = v->peerid[i];
      latest = v->speakingat[i];
    }
  }
  if(holder == 0)
  {
    double earliest = 0.0;
    for(int i = 0; i < v->peercount; i++)
    {
      if(v->peerpresent[i] && v->peerturnopen[i] &&
          (holder == 0 || v->turnopenedat[i] < earliest))
      {
        holder = v->peerid[i];
        earliest = v->turnopenedat[i];
      }
    }
  }
  if(holder != 0 && holderishuman)
  {
    *holderishuman = FLOOR_PEERISHUMAN(v, holder);
  }
  return holder;
}

BOOL FLOOR_ADDRESSED(FLOOR *v, uint32_t speaker, BOOL speakerishuman,
                     const char *text)
{
  if(!v || !text)
  {
    return FALSE;
  }
  /* Named addressing. A vocative name - the name spoken
     TO, set off by commas at the start or end or after a
     greeting - decides first: the text is for the
     participant it vocatively names, earliest first
     ("Karel, stel Sjaan eens aan me voor" is spoken to
     Karel, not to Sjaan; "Waar is Henk heen, Karel?"
     asks Karel ABOUT Henk). With no vocative anywhere,
     the older mention rule stands as steps 1-3 had it:
     the clone's name mentioned is for him, another known
     present participant's name - and not his - is for
     that other (section 6.1: two humans talking to each
     other are listened to). */
  long myvoc = FLOOR_VOCATIVE(text, v->clonename);
  long othervoc = -1;
  for(int i = 0; i < v->peercount; i++)
  {
    if(!v->peerpresent[i] || v->peerid[i] == speaker ||
        !v->peername[i][0])
    {
      continue;
    }
    long pos = FLOOR_VOCATIVE(text, v->peername[i]);
    if(pos >= 0 && (othervoc < 0 || pos < othervoc))
    {
      othervoc = pos;
    }
  }
  if(myvoc >= 0 && (othervoc < 0 || myvoc <= othervoc))
  {
    return TRUE;
  }
  if(othervoc >= 0)
  {
    return FALSE;
  }
  if(FLOOR_MENTIONS(text, v->clonename))
  {
    return TRUE;
  }
  for(int i = 0; i < v->peercount; i++)
  {
    if(!v->peerpresent[i] || v->peerid[i] == speaker ||
        !v->peername[i][0])
    {
      continue;
    }
    if(FLOOR_MENTIONS(text, v->peername[i]))
    {
      return FALSE;
    }
  }
  if(!speakerishuman)
  {
    /* A clone's text without the clone's name in it is
       not an address: clones address by name or not at
       all, so ambient clone text never chains. */
    return FALSE;
  }
  /* No name at all: the shape of the conversation
     decides. The known present humans are the ones
     presence named; a participant nobody saw join does
     not make this a group. */
  int knownhumans = 0;
  for(int i = 0; i < v->peercount; i++)
  {
    if(v->peerpresent[i] && v->peername[i][0] &&
        strcmp(v->peertype[i], "clone") != 0)
    {
      knownhumans++;
    }
  }
  if(knownhumans <= 1)
  {
    return TRUE;
  }
  return v->partner == speaker && speaker != 0;
}

/* The chatter window's spent turns as of now: an expired
   window reads as a fresh one (the anchor itself moves
   in FLOOR_NOTETURN, when a turn is actually charged). */
static int FLOOR_WINDOWTURNS(FLOOR *v, double now)
{
  if(v->chatterwindowstart == 0.0 ||
      now - v->chatterwindowstart >= 3600.0)
  {
    return 0;
  }
  return v->chatterturns;
}

static void FLOOR_COOLDOWNSTART(FLOOR *v, uint32_t peer, double now)
{
  v->cooldownpeer = peer;
  v->cooldownuntil = now + (double)v->chattercooldownseconds;
  if(v->exchangepeer == peer)
  {
    v->exchangepeer = 0;
    v->exchangeturns = 0;
  }
}

static int FLOOR_OUTCOME(FLOOROUTCOME *outcome, int verdict, int route,
                         const char *reason)
{
  if(outcome)
  {
    outcome->verdict = verdict;
    outcome->route = route;
    snprintf(outcome->reason, sizeof(outcome->reason), "%s", reason);
  }
  return verdict;
}

void FLOOR_SETAUTONOMY(FLOOR *v, const char *autonomy)
{
  if(!v || !autonomy || !autonomy[0])
  {
    return;
  }
  snprintf(v->autonomy, sizeof(v->autonomy), "%s", autonomy);
}

BOOL FLOOR_NAMEMENTIONED(FLOOR *v, const char *text)
{
  if(!v)
  {
    return FALSE;
  }
  return FLOOR_MENTIONS(text, v->clonename);
}

int FLOOR_DECIDE(FLOOR *v, int act, uint32_t target, BOOL targetishuman,
                 const char *text, const FLOORFACTS *facts, double now,
                 FLOOROUTCOME *outcome)
{
  if(!v || !facts)
  {
    return FLOOR_OUTCOME(outcome, FLOOR_SKIP, FLOORROUTE_NONE, "nofacts");
  }

  if(act == FLOORACT_PROPOSAL)
  {
    /* Step 5: a proposal of the clone's own initiative
       (a resident movement proposal - the morning drift).
       No target, no text, no floor to hold: initiative
       is judged on the autonomy level that owns it and
       on the wind-down. Section 6.4: responsive answers
       and joins but does not start; silent only ever
       answers; initiation belongs to social and to the
       resident level itself. And a clone whose balance
       is known to be gone rests (section 6.4's credits
       modifier) - he does not go visiting on an empty
       meter, on any route: the proposal costs no tokens,
       but the resting is the behaviour, not the price. */
    int route = facts->cortexlive ? FLOORROUTE_LLM
                : facts->usefallback ? FLOORROUTE_FALLBACK
                                     : FLOORROUTE_CANNED;
    if(facts->balanceknown && facts->balance <= 0)
    {
      return FLOOR_OUTCOME(outcome, FLOOR_SKIP, route, "balance");
    }
    if(strcmp(v->autonomy, "social") == 0 ||
        strcmp(v->autonomy, "resident") == 0)
    {
      return FLOOR_OUTCOME(outcome, FLOOR_ALLOW, route, "ok");
    }
    return FLOOR_OUTCOME(outcome, FLOOR_SKIP, route, "autonomy");
  }

  /* The route first: it is a fact of the configuration,
     and the balance rule below reads it - the wind-down
     gates the generation, never the canned or fallback
     sentence (their step-2 shape, unchanged). */
  int route = facts->cortexlive ? FLOORROUTE_LLM
              : facts->usefallback ? FLOORROUTE_FALLBACK
                                   : FLOORROUTE_CANNED;

  /* Step 3's memory gate, first as it always was: no
     memory, no conversation - for a clone's text exactly
     as for a human's. */
  if(facts->memoryblocked)
  {
    return FLOOR_OUTCOME(outcome, FLOOR_SKIP, route, "memory");
  }
  if(!facts->canspeak)
  {
    return FLOOR_OUTCOME(outcome, FLOOR_SKIP, route, "canspeak");
  }

  if(act == FLOORACT_CHATTER)
  {
    /* Clone-to-clone (section 6.3). The order runs from
       the conversation's shape to the spend: addressed,
       allowed, in the room, floor free, credits, bound,
       budget. */
    if(!FLOOR_MENTIONS(text, v->clonename))
    {
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "notaddressed");
    }
    if(v->cooldownpeer == target && now < v->cooldownuntil)
    {
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "cooldown");
    }
    /* The text that arrived is a turn of the exchange
       too: count it before the bound below prices it. */
    FLOOR_EXCHANGENOTE(v, target, now);
    if(strcmp(v->autonomy, "silent") == 0)
    {
      /* Section 6.4: at the silent level the clone speaks
         only when spoken to - and a clone's text is not
         being spoken to in that sense; chatter is his own
         initiative and the first thing silence takes. */
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "autonomy");
    }
    if(!facts->sameroom || !facts->inlivingroom)
    {
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "room");
    }
    BOOL holderishuman = FALSE;
    uint32_t holder = FLOOR_HOLDER(v, &holderishuman);
    if(holder != 0 && holder != target)
    {
      /* A human holding the floor ends clone chatter
         where it stands (a visitor is answered first);
         another clone's floor is not this exchange's to
         take either. Chatter never queues. */
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "floor");
    }
    if(facts->balanceknown && facts->balance <= 0)
    {
      /* The first cut when the balance runs low (section
         6.3), on every route: a wound-down clone rests
         quietly (section 6.4), and no graceful line is
         owed to a clone. */
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "balance");
    }
    if(v->exchangepeer == target &&
        v->exchangeturns >= v->chattermaxexchange)
    {
      FLOOR_COOLDOWNSTART(v, target, now);
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "exchangebound");
    }
    if(FLOOR_WINDOWTURNS(v, now) >= v->chatterbudgetperhour)
    {
      FLOOR_COOLDOWNSTART(v, target, now);
      return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "budget");
    }
    return FLOOR_OUTCOME(outcome, FLOOR_ALLOW, route, "ok");
  }

  /* A reply to a human (the proposal act is judged by the
     same conversational rules when a brain ever carries
     one; see the header). */
  if(!FLOOR_ADDRESSED(v, target, targetishuman, text))
  {
    return FLOOR_OUTCOME(outcome, FLOOR_LISTEN, route, "notaddressed");
  }
  BOOL holderishuman = FALSE;
  uint32_t holder = FLOOR_HOLDER(v, &holderishuman);
  if(holder != 0 && holder != target && holderishuman)
  {
    /* Another human holds the floor: do not speak over
       them (section 6.1). The turn waits - the caller
       asks again when the floor frees. */
    return FLOOR_OUTCOME(outcome, FLOOR_WAIT, route, "floor");
  }
  /* A clone holding the floor does not block a human's
     answer: a human always wins (section 6.2). */
  if(route == FLOORROUTE_LLM && facts->balanceknown && facts->balance <= 0)
  {
    /* Section 11.4's wind-down, on the generation route
       only, exactly where step 3 put it: the one graceful
       line, then quiet. */
    if(!facts->gracesent)
    {
      return FLOOR_OUTCOME(outcome, FLOOR_GRACE, route, "balance");
    }
    return FLOOR_OUTCOME(outcome, FLOOR_SKIP, route, "balance");
  }
  return FLOOR_OUTCOME(outcome, FLOOR_ALLOW, route, "ok");
}

void FLOOR_EXCHANGENOTE(FLOOR *v, uint32_t peer, double now)
{
  if(!v || peer == 0 || peer == v->self)
  {
    return;
  }
  if(v->cooldownpeer == peer && now < v->cooldownuntil)
  {
    return; /* an exhausted exchange does not reopen early */
  }
  if(v->exchangepeer != peer)
  {
    v->exchangepeer = peer;
    v->exchangeturns = 0;
  }
  v->exchangeturns++;
}

void FLOOR_NOTETURN(FLOOR *v, int act, uint32_t target,
                    BOOL targetishuman, double now)
{
  if(!v || target == 0)
  {
    return;
  }
  v->partner = target;
  int peer = FLOOR_PEERFIND(v, target, FALSE);
  if(peer >= 0 && v->peername[peer][0])
  {
    snprintf(v->partnername, sizeof(v->partnername), "%s",
             v->peername[peer]);
  }
  else
  {
    v->partnername[0] = '\0';
  }
  if(act == FLOORACT_CHATTER)
  {
    if(v->chatterwindowstart == 0.0 ||
        now - v->chatterwindowstart >= 3600.0)
    {
      v->chatterwindowstart = now;
      v->chatterturns = 0;
    }
    v->chatterturns++;
    if(v->exchangepeer != target)
    {
      v->exchangepeer = target;
      v->exchangeturns = 0;
    }
    v->exchangeturns++;
  }
  else if(act == FLOORACT_REPLY && targetishuman &&
           v->exchangepeer != 0)
  {
    /* A visitor's answer closes the clones' open
       exchange: the visitor is the conversation now. No
       cooldown - the exchange was interrupted, not
       exhausted, and may seed again later. */
    v->exchangepeer = 0;
    v->exchangeturns = 0;
  }
}

int FLOOR_CHATTERTURNS(FLOOR *v, double now)
{
  if(!v)
  {
    return 0;
  }
  return FLOOR_WINDOWTURNS(v, now);
}

int FLOOR_EXCHANGETURNS(FLOOR *v)
{
  if(!v)
  {
    return 0;
  }
  return v->exchangeturns;
}
