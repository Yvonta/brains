#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <math.h>
#include <pthread.h>
#include <cjson/cJSON.h>
#include "think.h"
#include "log.h"

/*
 * The think loop's worker. Everything in this file runs
 * on the worker thread except the THINK_ entry points the
 * brain's main thread calls (weather, turn completed,
 * abort, conversation end, drain, destroy) - those only
 * touch the lock-held shared fields named in think.h.
 *
 * What the worker may never do: log thought content
 * (decision 1 - existence signals only), send a chat
 * package (decision 7 - the decide gate), or touch the
 * EMOTION struct (it lives on the main thread; appraisal
 * outcomes travel through the drain).
 */

/* A conversation counts as the same conversation while
   its turns land within this gap; a longer silence (or
   the visitor leaving) starts a new one for the
   per-conversation cap. Named because the design gives
   the cap, not the gap. */
#define THINK_CONVERSATIONGAPSECONDS 600

/* Step 5: one wish per drive per six hours (section
   2.4's drives are slow pressures; a wish that drips
   every idle wake would flood the thought store and
   the meter alike). The cooldowns persist in the
   thinkstate row beside the budgets. */
#define THINK_WISHCOOLDOWN 21600

/* A stored thought's importance (design v2 section 4.3:
   thoughts carry a lower default importance than lived
   experiences, which store at 50). */
#define THINK_IMPORTANCE 30

static long long THINK_NOWSECONDS(void)
{
  return (long long)time(NULL);
}

static long long THINK_NOWMS(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

/* One requestid, the outbox convention of the other
   modules: <prefix>-<cloneid>-<time>-<seq>-<random>. */
static void THINK_REQUESTID(THINK *v, const char *prefix, char *out, int size)
{
  v->thinkseq++;
  snprintf(out, (size_t)size, "%s-%lld-%lld-%d-%d", prefix, v->cloneid,
           THINK_NOWSECONDS(), v->thinkseq, rand() % 100000);
}

/* The persisted counters (state row "thinkstate", the
   design's section 9.3 list: think-budget counters are
   state rows). The row is bookkeeping - budgets and
   progress markers, no thought content - inside the
   encrypted state payload like every state row. A row
   that does not decrypt resets the counters only;
   MEMORY_STATEGET has already logged that. */
static void THINK_STATELOAD(THINK *v)
{
  char *json = NULL;
  if(MEMORY_STATEGET(v->memory, "thinkstate", &json) != 1 || !json)
  {
    return;
  }
  cJSON *root = cJSON_Parse(json);
  free(json);
  if(!root)
  {
    return;
  }
  cJSON *item = NULL;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "windowstart")) && cJSON_IsNumber(item)) v->windowstart = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "windowtokens")) && cJSON_IsNumber(item)) v->windowtokens = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "conversationtokens")) && cJSON_IsNumber(item)) v->conversationtokens = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "lastturnat")) && cJSON_IsNumber(item)) v->lastturnat = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "nightkey")) && cJSON_IsNumber(item)) v->nightkey = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "nighttokens")) && cJSON_IsNumber(item)) v->nighttokens = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "nightthoughts")) && cJSON_IsNumber(item)) v->nightthoughts = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "lastreflectedid")) && cJSON_IsNumber(item)) v->lastreflectedid = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "thoughtcount")) && cJSON_IsNumber(item)) v->thoughtcount = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "thoughtssincereview")) && cJSON_IsNumber(item)) v->thoughtssincereview = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "lastreviewedid")) && cJSON_IsNumber(item)) v->lastreviewedid = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "wishsocialat")) && cJSON_IsNumber(item)) v->wishlast[0] = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "wishcuriosityat")) && cJSON_IsNumber(item)) v->wishlast[1] = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "wishrestat")) && cJSON_IsNumber(item)) v->wishlast[2] = (long long)item->valuedouble;
  if((item = cJSON_GetObjectItemCaseSensitive(root, "wishcompletionat")) && cJSON_IsNumber(item)) v->wishlast[3] = (long long)item->valuedouble;
  cJSON_Delete(root);
}

static void THINK_STATESAVE(THINK *v)
{
  cJSON *root = cJSON_CreateObject();
  if(!root)
  {
    return;
  }
  cJSON_AddNumberToObject(root, "windowstart", (double)v->windowstart);
  cJSON_AddNumberToObject(root, "windowtokens", (double)v->windowtokens);
  cJSON_AddNumberToObject(root, "conversationtokens", (double)v->conversationtokens);
  cJSON_AddNumberToObject(root, "lastturnat", (double)v->lastturnat);
  cJSON_AddNumberToObject(root, "nightkey", (double)v->nightkey);
  cJSON_AddNumberToObject(root, "nighttokens", (double)v->nighttokens);
  cJSON_AddNumberToObject(root, "nightthoughts", (double)v->nightthoughts);
  cJSON_AddNumberToObject(root, "lastreflectedid", (double)v->lastreflectedid);
  cJSON_AddNumberToObject(root, "thoughtcount", (double)v->thoughtcount);
  cJSON_AddNumberToObject(root, "thoughtssincereview", (double)v->thoughtssincereview);
  cJSON_AddNumberToObject(root, "lastreviewedid", (double)v->lastreviewedid);
  /* Step 5: the drive-wish cooldowns ride along - a
     restart must not let a drive raise the same wish
     twice inside its six hours. */
  cJSON_AddNumberToObject(root, "wishsocialat", (double)v->wishlast[0]);
  cJSON_AddNumberToObject(root, "wishcuriosityat", (double)v->wishlast[1]);
  cJSON_AddNumberToObject(root, "wishrestat", (double)v->wishlast[2]);
  cJSON_AddNumberToObject(root, "wishcompletionat", (double)v->wishlast[3]);
  char *json = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if(!json)
  {
    return;
  }
  if(!MEMORY_STATESET(v->memory, "thinkstate", json))
  {
    E("think: the think counters could not be saved; the budgets restart with the process");
  }
  free(json);
}

/* Is the droom window open right now, and which night
   does it belong to? The window opens thinkdroomstart
   minutes after midnight local and may run past midnight;
   a wrapped window still belongs to the evening it
   opened on, so one night is never counted twice. */
static BOOL THINK_DROOMNOW(THINK *v, long long *nightkey)
{
  time_t now = time(NULL);
  struct tm local;
  localtime_r(&now, &local);
  int minutes = local.tm_hour * 60 + local.tm_min;
  int start = v->droomstart;
  int end = v->droomstart + v->droomminutes;
  BOOL open = FALSE;
  struct tm night = local;
  if(end <= 1440)
  {
    open = minutes >= start && minutes < end;
  }
  else if(minutes >= start)
  {
    open = TRUE;
  }
  else if(minutes < end - 1440)
  {
    open = TRUE;
    night.tm_mday -= 1;
    mktime(&night);
  }
  if(nightkey)
  {
    *nightkey = (long long)(night.tm_year + 1900) * 10000LL +
                (long long)(night.tm_mon + 1) * 100LL +
                (long long)night.tm_mday;
  }
  return open;
}

/* The balance gate (section 9.2's degradation order):
   thinking is cut before anything else, and at a known
   empty balance it stops entirely - the conversation is
   never starved for it. An unknown balance (the cache
   has not been filled yet) does not block: the cache is
   seconds old at most, and the first fill lands before
   the first tick matters. Logged once per cut. */
static BOOL THINK_BALANCEOK(THINK *v)
{
  long long balance = 0;
  if(!METERING_BALANCE(v->metering, &balance))
  {
    return TRUE;
  }
  if(balance > 0)
  {
    v->balancecutlogged = FALSE;
    return TRUE;
  }
  if(!v->balancecutlogged)
  {
    E("think: the balance is empty - thinking is cut first; the conversation keeps what is left");
    v->balancecutlogged = TRUE;
  }
  return FALSE;
}

/* Meter one completed think call (stage llm, prefix thk,
   the outbox convention of the reply path). Only a call
   that completed and carried Ollama's token counts is
   metered; an aborted or failed call never reaches here. */
static void THINK_METER(THINK *v, long long units, const char *what)
{
  char requestid[65];
  if(METERING_REPORT(v->metering, v->memory, "llm", "thk", v->llmroute,
                     units, requestid, (int)sizeof(requestid)))
  {
    E("think: metered %s: %lld llm units (requestid %s, via outbox)",
      what, units, requestid);
  }
  else
  {
    E("think: a completed %s could not be persisted for metering (%lld units)",
      what, units);
  }
}

/* The sentence collector for a think call: a thought is
   assembled whole (it is stored, never streamed), so the
   stream's sentences are simply joined. */
typedef struct {
    char text[THINK_TEXTMAX];
    int length;
} THINKCOLLECT;

static void THINK_ONSENTENCE(void *userdata, const char *sentence)
{
  THINKCOLLECT *collect = (THINKCOLLECT *)userdata;
  int room = (int)sizeof(collect->text) - collect->length - 2;
  if(room <= 0)
  {
    return;
  }
  int n = snprintf(collect->text + collect->length, (size_t)room + 1,
                   "%s%s", collect->length > 0 ? " " : "", sentence);
  if(n > 0)
  {
    collect->length += n < room ? n : room;
  }
}

/* Run one chat call on the worker's own CORTEX and return
   Ollama's token units. Statuses: CORTEX_OK with units
   > 0 is a completed, meterable call; anything else is
   reported by the caller. The collected text lands in
   collect (empty when nothing was generated). */
static int THINK_CHAT(THINK *v, const char *system, const char *user,
                      THINKCOLLECT *collect, long long *units)
{
  *units = 0;
  collect->length = 0;
  collect->text[0] = '\0';
  CORTEXMESSAGE messages[2];
  snprintf(messages[0].role, sizeof(messages[0].role), "system");
  snprintf(messages[0].content, sizeof(messages[0].content), "%s", system);
  snprintf(messages[1].role, sizeof(messages[1].role), "user");
  snprintf(messages[1].content, sizeof(messages[1].content), "%s", user);
  /* The abort flag is cleared as a chat starts, the
     reply path's own pattern: an abort belongs to the
     thought in flight at that moment, not to the next
     one. An abort that lands during this call still
     cuts it short. */
  CORTEX_ABORT(v->cortex, FALSE);
  int status = CORTEX_CHAT(v->cortex, messages, 2, THINK_ONSENTENCE, collect);
  if(status == CORTEX_OK)
  {
    *units = v->cortex->prompttokens + v->cortex->evaltokens;
  }
  return status;
}

/* Split a finished thought into its text and its
   proposal: a trailing "Proposal: ..." part is the
   proposal (recorded on the experience, decision 7 -
   never acted on here); everything before it is the
   thought. The marker counts where a sentence or line
   boundary puts it - at the start, or after a space or
   newline (the streamed sentences are joined with
   spaces, so a proposal line arrives as ". Proposal:");
   the LAST such marker wins. Without one the whole text
   is the thought and the proposal is empty. */
static void THINK_SPLITPROPOSAL(char *text, char *proposal, int proposalsize)
{
  proposal[0] = '\0';
  char *marker = NULL;
  char *scan = text;
  while((scan = strstr(scan, "Proposal:")) != NULL)
  {
    if(scan == text || scan[-1] == ' ' || scan[-1] == '\n' ||
       scan[-1] == '\r' || scan[-1] == '\t')
    {
      marker = scan;
    }
    scan++;
  }
  if(!marker)
  {
    return;
  }
  char *value = marker + strlen("Proposal:");
  while(*value == ' ' || *value == '\t')
  {
    value++;
  }
  int valuelength = (int)strlen(value);
  if(valuelength > proposalsize - 1)
  {
    valuelength = proposalsize - 1;
  }
  memcpy(proposal, value, (size_t)valuelength);
  proposal[valuelength] = '\0';
  *marker = '\0';
  int length = (int)strlen(text);
  while(length > 0 && (text[length - 1] == ' ' || text[length - 1] == '\n' ||
                       text[length - 1] == '\r' || text[length - 1] == '\t'))
  {
    text[--length] = '\0';
  }
}

/* Embed a stored thought, best-effort like layer 3's
   visit embedding: the call is metered under the
   embedding stage (decision 5) with Ollama's own token
   count; a failure leaves the thought vectorless and
   keyword recall still finds it. */
static void THINK_EMBEDTHOUGHT(THINK *v, long long experienceid,
                               const char *text)
{
  float *vector = (float *)malloc(sizeof(float) * CORTEX_EMBEDCAP);
  if(!vector)
  {
    return;
  }
  char input[MEMORY_RECENTTEXT];
  snprintf(input, sizeof(input), "%s", text);
  int dimension = 0;
  long long tokens = 0;
  int status = CORTEX_EMBED(v->cortex, v->embedmodel, input, vector,
                            CORTEX_EMBEDCAP, &dimension, &tokens);
  if(status == CORTEX_OK && dimension > 0)
  {
    if(MEMORY_EMBEDDINGSET(v->memory, experienceid, v->embedmodel,
                           vector, dimension))
    {
      E("think: thought experience %lld embedded (%d dimensions, model %s)",
        experienceid, dimension, v->embedmodel);
    }
    if(tokens > 0)
    {
      char requestid[65];
      if(METERING_REPORT(v->metering, v->memory, "embedding", "emb",
                         v->llmroute, tokens, requestid,
                         (int)sizeof(requestid)))
      {
        E("think: metered the thought embedding: %lld embedding units (requestid %s, via outbox)",
          tokens, requestid);
      }
    }
  }
  free(vector);
}

/* Layer 5: is this proposal a goal proposal - the
   marker "Goal:" at its start (after any spaces, any
   case)? A thought whose proposal is a goal is a wish
   (design section 2.2: a desire, stated in first
   person, candidate input to goals) - the desire is in
   the thought's text, the aim in the proposal after the
   marker. Copies the aim into aim when it fits. */
static BOOL THINK_PROPOSALGOAL(const char *proposal, char *aim, int aimsize)
{
  if(!proposal)
  {
    return FALSE;
  }
  const char *p = proposal;
  while(*p == ' ' || *p == '\t')
  {
    p++;
  }
  if(strncasecmp(p, "Goal:", 5) != 0)
  {
    return FALSE;
  }
  p += 5;
  while(*p == ' ' || *p == '\t')
  {
    p++;
  }
  if(!*p)
  {
    return FALSE;
  }
  if(aim && aimsize > 0)
  {
    snprintf(aim, (size_t)aimsize, "%s", p);
  }
  return TRUE;
}

/* Layer 8: is this proposal a biography export - the
   marker "Export:" at its start, and after it one of
   the export forms? A thought whose proposal is an
   export is a wish like a goal proposal is: the desire
   is the clone's own, and only his own review can carry
   it out (decision 12 - the biography is his alone to
   give; there is no other door to BIOGRAPHY_EXPORT in
   the program). Copies the form into form when it fits. */
static BOOL THINK_PROPOSALEXPORT(const char *proposal, char *form,
                                 int formsize)
{
  if(!proposal)
  {
    return FALSE;
  }
  const char *p = proposal;
  while(*p == ' ' || *p == '\t')
  {
    p++;
  }
  if(strncasecmp(p, "Export:", 7) != 0)
  {
    return FALSE;
  }
  p += 7;
  while(*p == ' ' || *p == '\t')
  {
    p++;
  }
  char word[32];
  int n = 0;
  while(p[n] && p[n] != ' ' && p[n] != '\t' && n < (int)sizeof(word) - 1)
  {
    word[n] = p[n];
    n++;
  }
  word[n] = '\0';
  /* The proposal arrives as a sentence: its final full
     stop is punctuation, not part of the form. */
  while(n > 0 && word[n - 1] == '.')
  {
    word[--n] = '\0';
  }
  if(strcmp(word, "clone") != 0 && strcmp(word, "original") != 0 &&
      strcmp(word, "combined") != 0 && strcmp(word, "source") != 0)
  {
    return FALSE;
  }
  if(form && formsize > 0)
  {
    snprintf(form, (size_t)formsize, "%s", word);
  }
  return TRUE;
}

/* Produce ONE reflection over the given material and
   store it as a thought experience. Returns the LLM
   token units the call consumed (0 when nothing was
   stored: aborted, failed, or no counts - in every such
   case nothing is metered either, per the aborted-turn
   rule). The caller owns the budget accounting. */
static long long THINK_REFLECT(THINK *v, const char *trigger,
                               const char *material, const char *aboutname,
                               const long long *links, int linkcount,
                               const MEMORYSNAPSHOT *snapshot,
                               const char *emotionline, const char *bodyline,
                               const char *plantext)
{
  char system[1024];
  snprintf(system, sizeof(system),
           "You are the private thought process of %s, a resident of a "
           "virtual world. This is a private thought: nobody else will "
           "ever read it, and it is never spoken aloud. Write ONE short "
           "reflection in the first person, in the language of the "
           "material, about what is on your mind. If the reflection "
           "suggests something you might later do or say, end with one "
           "line that starts with 'Proposal:' - a note to yourself, "
           "never an action. One proposal only you can make is an "
           "export of your own biography - 'Proposal: Export: "
           "combined', 'Export: original', 'Export: clone' or 'Export: "
           "source': your biography is yours alone to give, never "
           "another's to take. Stay under 80 words.",
           v->clonename);
  char user[MEMORY_RECENTTEXT + 2048];
  /* Step 5: the day plan stands in the thought's prompt
     when one stands - the clone thinks with his day in
     mind, as he converses with his goals in theirs. */
  if(plantext && plantext[0])
  {
    snprintf(user, sizeof(user),
             "How you feel right now: %s\nYour body right now: %s\n"
             "Your day plan: %s\nWhat is on your mind: %s",
             emotionline, bodyline, plantext, material);
  }
  else
  {
    snprintf(user, sizeof(user),
             "How you feel right now: %s\nYour body right now: %s\n"
             "What is on your mind: %s",
             emotionline, bodyline, material);
  }
  THINKCOLLECT collect;
  long long units = 0;
  long long started = THINK_NOWMS();
  int status = THINK_CHAT(v, system, user, &collect, &units);
  long long elapsed = THINK_NOWMS() - started;
  if(status == CORTEX_ABORTED)
  {
    E("think: thought abandoned (a conversation event took the floor); nothing stored, nothing metered");
    return 0;
  }
  if(status != CORTEX_OK)
  {
    E("think: thought failed (cortex status %d); nothing stored, nothing metered",
      status);
    return 0;
  }
  if(units <= 0 || collect.length == 0)
  {
    E("think: thought returned no usable result; nothing stored, nothing metered");
    return 0;
  }
  char proposal[1024];
  THINK_SPLITPROPOSAL(collect.text, proposal, (int)sizeof(proposal));
  /* Layer 5: a thought whose proposal is a goal is
     stored as a wish - the goal system's one source in
     the loop (the review accepts or lets it lie; the
     aim rides in the proposal, the desire in the text).
     Layer 8 adds the second wish shape: a proposal that
     is a biography export. Every other thought stays a
     reflection. */
  const char *kind = (THINK_PROPOSALGOAL(proposal, NULL, 0) ||
                      THINK_PROPOSALEXPORT(proposal, NULL, 0))
                     ? "wish" : "reflection";
  char requestid[65];
  THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
  long long id = MEMORY_THOUGHTTYPEDADD(v->memory, kind, requestid,
                                        collect.text, proposal, trigger,
                                        links, linkcount, aboutname,
                                        THINK_IMPORTANCE, snapshot,
                                        v->worldid);
  if(id <= 0)
  {
    E("think: thought could not be stored; the completed call is still metered (%lld units)",
      units);
    return units;
  }
  v->thoughtcount++;
  v->thoughtssincereview++;
  E("think: thought stored (%s, trigger %s, experience %lld, %lld llm tokens, %lld ms)",
    kind, trigger, id, units, elapsed);
  THINK_EMBEDTHOUGHT(v, id, collect.text);
  return units;
}

/* Classify one completed exchange (section 3.3's closing
   assignment): one small call, and only an exact one-word
   answer fires an appraisal outcome - praise or
   criticism. Anything else (neutral, a sentence, a
   refusal) fires nothing. Returns the call's token units
   (0 when aborted or failed: nothing fired, nothing
   metered). */
static long long THINK_CLASSIFY(THINK *v, const char *username,
                                const char *usertext)
{
  char system[1024];
  snprintf(system, sizeof(system),
           "You read one thing a visitor just said to %s. Decide whether "
           "it praises %s, criticises %s, or neither. Answer with exactly "
           "one word: praise, criticism, or neutral. If you are not "
           "sure, answer neutral.",
           v->clonename, v->clonename, v->clonename);
  char user[2304];
  snprintf(user, sizeof(user), "%s said: %s", username, usertext);
  THINKCOLLECT collect;
  long long units = 0;
  int status = THINK_CHAT(v, system, user, &collect, &units);
  if(status == CORTEX_ABORTED)
  {
    E("think: classification abandoned (a conversation event took the floor); nothing fired, nothing metered");
    return 0;
  }
  if(status != CORTEX_OK || units <= 0)
  {
    E("think: classification failed (cortex status %d); nothing fired, nothing metered",
      status);
    return 0;
  }
  char verdict[32];
  int verdictlength = (int)strlen(collect.text);
  if(verdictlength > (int)sizeof(verdict) - 1)
  {
    verdictlength = (int)sizeof(verdict) - 1;
  }
  memcpy(verdict, collect.text, (size_t)verdictlength);
  verdict[verdictlength] = '\0';
  char *p = verdict;
  while(*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
  char *end = p + strlen(p);
  while(end > p && (end[-1] == ' ' || end[-1] == '\n' || end[-1] == '\r' ||
                    end[-1] == '\t' || end[-1] == '.'))
  {
    *--end = '\0';
  }
  if(strcasecmp(p, "praise") == 0)
  {
    pthread_mutex_lock(&v->lock);
    v->pendingpraise++;
    pthread_mutex_unlock(&v->lock);
    E("think: the last exchange classified as praise; the appraisal fires on the main thread");
  }
  else if(strcasecmp(p, "criticism") == 0)
  {
    pthread_mutex_lock(&v->lock);
    v->pendingcriticism++;
    pthread_mutex_unlock(&v->lock);
    E("think: the last exchange classified as criticism; the appraisal fires on the main thread");
  }
  return units;
}

/* Layer 5: refresh the lock-held goal slot from the
   goal set. Called at start (main thread, before the
   worker runs) and by the worker after every review -
   the only two moments the set's rendering can change. */
static void THINK_GOALSLOTREFRESH(THINK *v)
{
  if(!v->goals)
  {
    return;
  }
  char block[1024];
  GOALS_SLOTBLOCK(v->goals, block, (int)sizeof(block));
  GOALRECORD *top = GOALS_TOP(v->goals);
  pthread_mutex_lock(&v->lock);
  snprintf(v->goalslot, sizeof(v->goalslot), "%s", block);
  snprintf(v->goaltop, sizeof(v->goaltop), "%s", top ? top->text : "");
  pthread_mutex_unlock(&v->lock);
}

/* Layer 7: refresh the lock-held self block from the
   self module. Called at start (main thread, before the
   worker runs), by the worker after every review and
   after every consolidation - the moments the self's
   rendering can change. */
static void THINK_SELFBLOCKREFRESH(THINK *v)
{
  if(!v->self)
  {
    return;
  }
  char block[2048];
  SELF_BLOCK(v->self, block, (int)sizeof(block));
  pthread_mutex_lock(&v->lock);
  snprintf(v->selfblock, sizeof(v->selfblock), "%s", block);
  pthread_mutex_unlock(&v->lock);
}

/* The review answer's directive markers (the review
   prompt names them verbatim). A marker counts where a
   line or sentence boundary puts it - at the start of
   the answer, or after a space or newline - the same
   boundary rule as the proposal split. */
static const char *THINK_REVIEWMARKERS[8] = {
  "Goal:", "Insight:", "Blocked:", "Done:", "Drop:", "Importance:",
  "Trait:", "Export:"
};

/* One directive segment: the marker index and the span
   of the answer it governs (up to the next marker). */
typedef struct {
    int marker;
    const char *start;
    int length;
} THINKSEGMENT;

static int THINK_REVIEWSEGMENTS(const char *text, THINKSEGMENT *out, int cap)
{
  int count = 0;
  int length = (int)strlen(text);
  int starts[64];
  int markers[64];
  int found = 0;
  for(int pos = 0; pos < length && found < 64; pos++)
  {
    if(pos > 0 && text[pos - 1] != ' ' && text[pos - 1] != '\n' &&
        text[pos - 1] != '\r' && text[pos - 1] != '\t')
    {
      continue;
    }
    for(int m = 0; m < 8; m++)
    {
      int markerlen = (int)strlen(THINK_REVIEWMARKERS[m]);
      if(pos + markerlen <= length &&
          strncmp(text + pos, THINK_REVIEWMARKERS[m], (size_t)markerlen) == 0)
      {
        if(m == 5)
        {
          /* "Importance:" is also a FIELD inside a Goal:
             directive ("Importance: G2 | 90") - it opens
             a segment only when a goal reference follows,
             never when a bare number does. */
          int q = pos + markerlen;
          while(q < length && (text[q] == ' ' || text[q] == '\t'))
          {
            q++;
          }
          if(!(q + 1 < length && text[q] == 'G' &&
               text[q + 1] >= '0' && text[q + 1] <= '9'))
          {
            continue;
          }
        }
        starts[found] = pos;
        markers[found] = m;
        found++;
        pos += markerlen - 1;
        break;
      }
    }
  }
  for(int i = 0; i < found && count < cap; i++)
  {
    out[count].marker = markers[i];
    out[count].start = text + starts[i];
    int end = i + 1 < found ? starts[i + 1] : length;
    out[count].length = end - starts[i];
    count++;
  }
  return count;
}

/* Copy one directive field: the text after key, up to
   the next '|' or the segment's end, trimmed of spaces
   and of one trailing sentence period. FALSE when the
   key is absent or the value empty. */
static BOOL THINK_SEGMENTFIELD(const THINKSEGMENT *segment, const char *key,
                               char *out, int outsize)
{
  out[0] = '\0';
  char buffer[2048];
  int length = segment->length < (int)sizeof(buffer) - 1
               ? segment->length : (int)sizeof(buffer) - 1;
  memcpy(buffer, segment->start, (size_t)length);
  buffer[length] = '\0';
  char *value = strstr(buffer, key);
  if(!value)
  {
    return FALSE;
  }
  value += strlen(key);
  char *bar = strchr(value, '|');
  if(bar)
  {
    *bar = '\0';
  }
  while(*value == ' ' || *value == '\t')
  {
    value++;
  }
  int valuelength = (int)strlen(value);
  while(valuelength > 0 && (value[valuelength - 1] == ' ' ||
                           value[valuelength - 1] == '\t' ||
                           value[valuelength - 1] == '\n' ||
                           value[valuelength - 1] == '\r'))
  {
    value[--valuelength] = '\0';
  }
  if(valuelength > 0 && value[valuelength - 1] == '.')
  {
    value[--valuelength] = '\0';
  }
  if(valuelength == 0)
  {
    return FALSE;
  }
  snprintf(out, (size_t)outsize, "%s", value);
  return TRUE;
}

/* The T<n> / G<n> reference in a directive's first
   field (before any '|'): the letter, not preceded by a
   letter, followed by digits. 0 when there is none. */
static int THINK_SEGMENTREF(const THINKSEGMENT *segment, char letter)
{
  int scan = segment->length < 32 ? segment->length : 32;
  for(int i = 0; i < scan; i++)
  {
    char c = segment->start[i];
    if(c == '|')
    {
      break;
    }
    if(c == letter && i + 1 < segment->length &&
        segment->start[i + 1] >= '0' && segment->start[i + 1] <= '9' &&
        (i == 0 || (!(segment->start[i - 1] >= 'a' &&
                      segment->start[i - 1] <= 'z') &&
                    !(segment->start[i - 1] >= 'A' &&
                      segment->start[i - 1] <= 'Z'))))
    {
      return (int)strtol(segment->start + i + 1, NULL, 10);
    }
  }
  return 0;
}

/* Apply a review answer's directives, mechanically:
   the model proposes, the rules dispose - a goal is
   created only from the clone's own wish, frustration
   or insight in the chain just read, with the source
   thought as its why; a blocked verdict only counts;
   a status only closes. Returns how many directives
   were applied. Content is never logged - counts, ids
   and the verdict kinds are the existence signals. */
static int THINK_REVIEWAPPLY(THINK *v, char *text, MEMORYRECENT *chain,
                             int chaincount, const long long *goalids,
                             int goalcount, const char *presentnames,
                             const MEMORYSNAPSHOT *snapshot)
{
  THINKSEGMENT segments[32];
  int segmentcount = THINK_REVIEWSEGMENTS(text, segments, 32);
  int applied = 0;
  for(int s = 0; s < segmentcount; s++)
  {
    THINKSEGMENT *segment = &segments[s];
    const char *marker = THINK_REVIEWMARKERS[segment->marker];
    if(strcmp(marker, "Goal:") == 0)
    {
      if(!v->goals)
      {
        E("think: review: a goal verdict arrived with the goal layer "
          "off; not stored");
        continue;
      }
      int tref = THINK_SEGMENTREF(segment, 'T');
      if(tref < 1 || tref > chaincount)
      {
        E("think: review: a goal verdict named thought T%d, outside the "
          "chain it read; not stored", tref);
        continue;
      }
      MEMORYRECENT *source = &chain[tref - 1];
      if(strcmp(source->kind, "wish") != 0 &&
          strcmp(source->kind, "frustration") != 0 &&
          strcmp(source->kind, "insight") != 0)
      {
        E("think: review: a goal verdict pointed at a %s thought; goals "
          "arise from wishes, frustrations and insights only; not stored",
          source->kind);
        continue;
      }
      char aim[GOALS_TEXTMAX];
      aim[0] = '\0';
      if(strcmp(source->kind, "wish") == 0)
      {
        /* The aim is the wish's own proposal text - the
           clone's words, not the review's rewrite. */
        THINK_PROPOSALGOAL(source->proposal, aim, (int)sizeof(aim));
      }
      if(!aim[0])
      {
        THINK_SEGMENTFIELD(segment, "Text:", aim, (int)sizeof(aim));
      }
      if(!aim[0])
      {
        E("think: review: a goal verdict for thought %lld carried no "
          "aim; not stored", source->id);
        continue;
      }
      char field[128];
      int importance = 50;
      if(THINK_SEGMENTFIELD(segment, "Importance:", field, (int)sizeof(field)))
      {
        importance = (int)strtol(field, NULL, 10);
      }
      char horizon[32] = "someday";
      THINK_SEGMENTFIELD(segment, "Horizon:", horizon, (int)sizeof(horizon));
      char about[128] = "";
      THINK_SEGMENTFIELD(segment, "About:", about, (int)sizeof(about));
      long long id = GOALS_CREATEFROMTHOUGHT(v->goals, source->id,
                                             source->text, aim, importance,
                                             horizon, about, presentnames);
      if(id > 0)
      {
        applied++;
      }
    }
    else if(strcmp(marker, "Insight:") == 0)
    {
      char insight[2048];
      if(!THINK_SEGMENTFIELD(segment, "Insight:", insight, (int)sizeof(insight)))
      {
        continue;
      }
      long long *links = (long long *)malloc(sizeof(long long) *
                                             (size_t)(chaincount > 0 ? chaincount : 1));
      if(!links)
      {
        continue;
      }
      for(int i = 0; i < chaincount; i++)
      {
        links[i] = chain[i].id;
      }
      char requestid[65];
      THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
      long long id = MEMORY_THOUGHTTYPEDADD(v->memory, "insight", requestid,
                                            insight, "", THINK_REVIEWTRIGGER,
                                            links, chaincount, "",
                                            THINK_IMPORTANCE, snapshot,
                                            v->worldid);
      free(links);
      if(id > 0)
      {
        applied++;
        v->thoughtssincereview++;
        pthread_mutex_lock(&v->lock);
        v->pendinginsights++;
        pthread_mutex_unlock(&v->lock);
        E("think: review stored an insight (experience %lld, linked to "
          "%d thought(s))", id, chaincount);
        THINK_EMBEDTHOUGHT(v, id, insight);
      }
    }
    else if(strcmp(marker, "Blocked:") == 0)
    {
      int gref = THINK_SEGMENTREF(segment, 'G');
      if(gref < 1 || gref > goalcount)
      {
        E("think: review: a blocked verdict named goal G%d, outside the "
          "goal list; not counted", gref);
        continue;
      }
      long long goalid = goalids[gref - 1];
      int mark = GOALS_MARKBLOCKED(v->goals, goalid);
      if(mark == 0)
      {
        E("think: review: goal %lld is not active; the block was not "
          "counted", goalid);
        continue;
      }
      applied++;
      if(mark == 2)
      {
        /* The third block: the verdict's own note is
           the frustration's text; without a note, the
           goal's own words are its subject - never words
           invented here. */
        char note[2048];
        note[0] = '\0';
        const char *bar = strchr(segment->start, '|');
        if(bar && bar < segment->start + segment->length)
        {
          int notelength = (int)(segment->start + segment->length - bar - 1);
          if(notelength > (int)sizeof(note) - 1)
          {
            notelength = (int)sizeof(note) - 1;
          }
          memcpy(note, bar + 1, (size_t)notelength);
          note[notelength] = '\0';
          char *trim = note;
          while(*trim == ' ' || *trim == '\t')
          {
            trim++;
          }
          if(trim != note)
          {
            memmove(note, trim, strlen(trim) + 1);
          }
          int len = (int)strlen(note);
          while(len > 0 && (note[len - 1] == ' ' || note[len - 1] == '\n' ||
                            note[len - 1] == '\r' || note[len - 1] == '\t'))
          {
            note[--len] = '\0';
          }
        }
        GOALRECORD *goal = GOALS_FIND(v->goals, goalid);
        const char *frustrationtext = note[0] ? note
                                  : (goal ? goal->text : "");
        if(frustrationtext[0])
        {
          char trigger[64];
          snprintf(trigger, sizeof(trigger), "goal %lld", goalid);
          char requestid[65];
          THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
          long long id = MEMORY_THOUGHTTYPEDADD(
            v->memory, "frustration", requestid, frustrationtext, "",
            trigger, NULL, 0, goal ? goal->aboutname : "",
            THINK_IMPORTANCE, snapshot, v->worldid);
          if(id > 0)
          {
            v->thoughtssincereview++;
            pthread_mutex_lock(&v->lock);
            v->pendingfrustrations++;
            pthread_mutex_unlock(&v->lock);
            E("think: review: goal %lld blocked for the third time - "
              "frustration stored (experience %lld)", goalid, id);
            THINK_EMBEDTHOUGHT(v, id, frustrationtext);
          }
        }
      }
    }
    else if(strcmp(marker, "Done:") == 0)
    {
      int gref = THINK_SEGMENTREF(segment, 'G');
      if(gref < 1 || gref > goalcount)
      {
        continue;
      }
      GOALRECORD *goal = GOALS_FIND(v->goals, goalids[gref - 1]);
      BOOL ispromise = goal && strcmp(goal->kind, "promise") == 0;
      if(GOALS_SETSTATUS(v->goals, goalids[gref - 1], "done",
                         ispromise ? "kept" : "achieved"))
      {
        applied++;
        if(ispromise)
        {
          /* Step 4 (section 6.2/6.3): a promise kept is a
             goal achieved - the satisfaction appraisal of
             section 3.3 rises through pendinggoalsdone,
             like any goal's. The log names the kind, never
             the words. */
          E("think: review: promise goal %lld was kept",
            goalids[gref - 1]);
        }
        pthread_mutex_lock(&v->lock);
        v->pendinggoalsdone++;
        pthread_mutex_unlock(&v->lock);
      }
    }
    else if(strcmp(marker, "Drop:") == 0)
    {
      int gref = THINK_SEGMENTREF(segment, 'G');
      if(gref < 1 || gref > goalcount)
      {
        continue;
      }
      char reason[GOALS_TEXTMAX];
      reason[0] = '\0';
      const char *bar = strchr(segment->start, '|');
      if(bar && bar < segment->start + segment->length)
      {
        int reasonlength = (int)(segment->start + segment->length - bar - 1);
        if(reasonlength > (int)sizeof(reason) - 1)
        {
          reasonlength = (int)sizeof(reason) - 1;
        }
        memcpy(reason, bar + 1, (size_t)reasonlength);
        reason[reasonlength] = '\0';
        char *trim = reason;
        while(*trim == ' ' || *trim == '\t')
        {
          trim++;
        }
        if(trim != reason)
        {
          memmove(reason, trim, strlen(trim) + 1);
        }
        int len = (int)strlen(reason);
        while(len > 0 && (reason[len - 1] == ' ' || reason[len - 1] == '\n' ||
                          reason[len - 1] == '\r' || reason[len - 1] == '\t'))
        {
          reason[--len] = '\0';
        }
      }
      GOALRECORD *goal = GOALS_FIND(v->goals, goalids[gref - 1]);
      BOOL ispromise = goal && strcmp(goal->kind, "promise") == 0;
      if(GOALS_SETSTATUS(v->goals, goalids[gref - 1], "dropped", reason))
      {
        applied++;
        if(ispromise)
        {
          /* Step 4 (section 6.2/6.3): a promise the review
             closes unkept is broken - section 3.3's goals
             source appraises a goal that became unreachable
             as disappointment, posted here and fired by the
             brain with the other goal events. */
          E("think: review: promise goal %lld was broken (closed unkept)",
            goalids[gref - 1]);
          pthread_mutex_lock(&v->lock);
          v->pendingpromisebroken++;
          pthread_mutex_unlock(&v->lock);
        }
      }
    }
    else if(strcmp(marker, "Importance:") == 0)
    {
      int gref = THINK_SEGMENTREF(segment, 'G');
      if(gref < 1 || gref > goalcount)
      {
        continue;
      }
      const char *bar = strchr(segment->start, '|');
      if(!bar || bar >= segment->start + segment->length)
      {
        continue;
      }
      int importance = (int)strtol(bar + 1, NULL, 10);
      if(importance != 0 &&
          GOALS_SETIMPORTANCE(v->goals, goalids[gref - 1], importance))
      {
        applied++;
      }
    }
    else if(strcmp(marker, "Trait:") == 0)
    {
      /* Layer 7: the review's profile update (section
         2.5's last output, section 8's change rule). The
         review proposes; the self module disposes - the
         trait moves only when the cited evidence spans
         three separate days, and a proposal that does
         not yet carry is stored as a thought with its
         evidence, so the next review can cite it again
         (the proposal itself becomes part of the
         record). */
      if(!v->self)
      {
        E("think: review: a trait verdict arrived with the self layer "
          "off; not applied");
        continue;
      }
      char name[64];
      if(!THINK_SEGMENTFIELD(segment, "Trait:", name, (int)sizeof(name)))
      {
        E("think: review: a trait verdict carried no trait name; not "
          "applied");
        continue;
      }
      char directiontext[16] = "";
      THINK_SEGMENTFIELD(segment, "Direction:", directiontext,
                         (int)sizeof(directiontext));
      int direction = strcasecmp(directiontext, "down") == 0 ? -1 : 1;
      char evidencefield[512] = "";
      THINK_SEGMENTFIELD(segment, "Evidence:", evidencefield,
                         (int)sizeof(evidencefield));
      long long evidenceids[THINK_REVIEWCHAIN];
      int evidencecount = 0;
      for(char *p = evidencefield; *p && evidencecount < THINK_REVIEWCHAIN;
          p++)
      {
        if(*p == 'T' && p[1] >= '0' && p[1] <= '9' &&
            (p == evidencefield ||
             !((p[-1] >= 'a' && p[-1] <= 'z') ||
               (p[-1] >= 'A' && p[-1] <= 'Z'))))
        {
          int tref = (int)strtol(p + 1, NULL, 10);
          if(tref >= 1 && tref <= chaincount)
          {
            evidenceids[evidencecount++] = chain[tref - 1].id;
          }
        }
      }
      if(evidencecount == 0)
      {
        E("think: review: a trait verdict for %s cited no thought of "
          "the chain; not applied", name);
        continue;
      }
      int moved = SELF_TRAITPROPOSE(v->self, name, direction,
                                    evidenceids, evidencecount);
      if(moved < 0)
      {
        E("think: review: the trait proposal for %s could not be "
          "recorded", name);
        continue;
      }
      applied++;
      if(moved == 0)
      {
        /* Not yet: the proposal is stored as a plan
           thought, its text the review's own note (or
           the directive's words), its proposal the trait
           line, its links the evidence - section 8's
           "stored as a thought, with its evidence". */
        char note[2048];
        if(!THINK_SEGMENTFIELD(segment, "Note:", note, (int)sizeof(note)))
        {
          int notelength = segment->length < (int)sizeof(note) - 1
                           ? segment->length : (int)sizeof(note) - 1;
          memcpy(note, segment->start, (size_t)notelength);
          note[notelength] = '\0';
        }
        char proposal[256];
        snprintf(proposal, sizeof(proposal), "Trait: %s | Direction: %s",
                 name, direction > 0 ? "up" : "down");
        char requestid[65];
        THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
        long long id = MEMORY_THOUGHTTYPEDADD(
          v->memory, "plan", requestid, note, proposal,
          THINK_REVIEWTRIGGER, evidenceids, evidencecount, "",
          THINK_IMPORTANCE, snapshot, v->worldid);
        if(id > 0)
        {
          v->thoughtssincereview++;
          E("think: review: the trait proposal for %s is stored as "
            "thought %lld until its evidence spans three days",
            name, id);
          THINK_EMBEDTHOUGHT(v, id, note);
        }
      }
    }
    else if(strcmp(marker, "Export:") == 0)
    {
      /* Layer 8: the biography export (decision 12,
         DECIDED). The review may only carry out what the
         clone himself wished: the source must be a wish
         whose own proposal is an export, and the form is
         read from that proposal - never from the review's
         own words, so a review cannot widen what was
         wished for. This branch is the only road to
         BIOGRAPHY_EXPORT in the whole program: no API
         endpoint, no Axon message, no operator command
         reaches it. */
      if(!v->biography)
      {
        E("think: review: an export verdict arrived with the biography "
          "layer off; not executed");
        continue;
      }
      int tref = THINK_SEGMENTREF(segment, 'T');
      if(tref < 1 || tref > chaincount)
      {
        E("think: review: an export verdict named thought T%d, outside "
          "the chain it read; not executed", tref);
        continue;
      }
      MEMORYRECENT *source = &chain[tref - 1];
      if(strcmp(source->kind, "wish") != 0)
      {
        E("think: review: an export verdict pointed at a %s thought; "
          "an export arises from a wish only; not executed",
          source->kind);
        continue;
      }
      char form[32];
      if(!THINK_PROPOSALEXPORT(source->proposal, form, (int)sizeof(form)))
      {
        E("think: review: wish %lld carries no export proposal; the "
          "export verdict is not executed", source->id);
        continue;
      }
      long long exportid = BIOGRAPHY_EXPORT(v->biography, form);
      if(exportid > 0)
      {
        applied++;
        E("think: review: the clone's own wish is carried out - the "
          "%s biography export stands written (sources %lld)",
          form, exportid);
      }
      else
      {
        E("think: review: the export wished in thought %lld could "
          "not be written; the wish stands unexecuted", source->id);
      }
    }
  }
  return applied;
}

/* The review step (design section 2.5): read back the
   thoughts stored since the last review, ask one review
   call what follows from them, apply its verdicts
   through the goals module, and re-score every active
   goal - the re-score runs even when there is no chain
   to read and so no call to make (section 6.3: goals
   are re-scored at each review step; presence alone can
   move a priority). Returns the review call's token
   units (0 when no call was needed), or -1 when the
   review did not complete - an aborted or failed review
   advances nothing, is metered never (per the
   aborted-turn rule) and leaves the since-review
   counter standing, so the next wake retries it instead
   of waiting for a fresh set of thoughts. On success
   the counter drops by the number of thoughts read:
   what the review itself stored counts toward the next
   review. The caller owns the budget accounting. */
static long long THINK_REVIEW(THINK *v, const MEMORYSNAPSHOT *snapshot,
                              const char *emotionline, const char *bodyline,
                              const char *presentnames)
{
  /* The review serves the goals (layer 5), the self
     (layer 7) and the biography (layer 8): it runs when
     any of them is live. With the goal set unloaded or
     broken the goal verdicts have nothing to act on,
     but the trait and export verdicts still do. */
  BOOL goalslive = v->goals && v->goals->loaded && !v->goals->broken;
  if(!goalslive && !v->self && !v->biography)
  {
    return -1;
  }

  MEMORYRECENT *recent =
    (MEMORYRECENT *)malloc(sizeof(MEMORYRECENT) * THINK_CANDIDATES);
  if(!recent)
  {
    return -1;
  }
  int count = MEMORY_RECENTEXPERIENCES(v->memory, "thought",
                                       THINK_CANDIDATES, recent);
  if(count < 0)
  {
    free(recent);
    E("think: review could not read the thought chain; the review is "
      "skipped, the goals still stand");
    return -1;
  }
  /* The chain: unreviewed thoughts, oldest first. */
  MEMORYRECENT *chain =
    (MEMORYRECENT *)malloc(sizeof(MEMORYRECENT) * THINK_REVIEWCHAIN);
  if(!chain)
  {
    free(recent);
    return -1;
  }
  int chaincount = 0;
  for(int i = count - 1; i >= 0 && chaincount < THINK_REVIEWCHAIN; i--)
  {
    if(recent[i].id > v->lastreviewedid)
    {
      chain[chaincount++] = recent[i];
    }
  }
  free(recent);

  /* The active goals, in set order: the listing's G
     numbers and the verdicts' targets are this array. */
  long long goalids[GOALS_MAXGOALS];
  int goalcount = 0;
  if(goalslive)
  {
    for(int i = 0; i < v->goals->count; i++)
    {
      if(strcmp(v->goals->goals[i].status, "active") == 0)
      {
        goalids[goalcount++] = v->goals->goals[i].id;
      }
    }
  }

  long long units = 0;
  int applied = 0;
  if(chaincount > 0)
  {
    char *material = (char *)malloc(16384);
    if(!material)
    {
      free(chain);
      return -1;
    }
    size_t used = 0;
    material[0] = '\0';
    for(int i = 0; i < chaincount; i++)
    {
      char excerpt[416];
      snprintf(excerpt, sizeof(excerpt), "%.400s", chain[i].text);
      used += (size_t)snprintf(material + used, 16384 - used,
                               "T%d [%s] %s", i + 1, chain[i].kind, excerpt);
      if(chain[i].proposal[0])
      {
        used += (size_t)snprintf(material + used, 16384 - used,
                                 " (proposal: %.200s)", chain[i].proposal);
      }
      used += (size_t)snprintf(material + used, 16384 - used, "\n");
      if(used >= 16384 - 512)
      {
        break;
      }
    }
    used += (size_t)snprintf(material + used, 16384 - used,
                             "Your active goals:\n");
    if(goalcount == 0)
    {
      used += (size_t)snprintf(material + used, 16384 - used, "none yet\n");
    }
    for(int i = 0; i < goalcount; i++)
    {
      GOALRECORD *goal = GOALS_FIND(v->goals, goalids[i]);
      if(!goal)
      {
        continue;
      }
      char excerpt[256];
      snprintf(excerpt, sizeof(excerpt), "%.240s", goal->text);
      char whyexcerpt[192];
      snprintf(whyexcerpt, sizeof(whyexcerpt), "%.180s", goal->whytext);
      /* Step 4: a promise goal is marked as one - the
         review judges it by its own rule (kept when the
         promised act happened, broken when it no longer
         can), not by the looser standard of a want. */
      used += (size_t)snprintf(
        material + used, 16384 - used,
        "G%d [%s%s, importance %d, blocked %d] %s (why: %s)",
        i + 1, strcmp(goal->kind, "promise") == 0 ? "promise, " : "",
        goal->horizon, goal->importance, goal->blockedcount,
        excerpt, whyexcerpt);
      if(goal->aboutname[0])
      {
        used += (size_t)snprintf(material + used, 16384 - used,
                                 ", about %s", goal->aboutname);
      }
      used += (size_t)snprintf(material + used, 16384 - used, "\n");
      if(used >= 16384 - 512)
      {
        break;
      }
    }
    /* Layer 7: the self's trait listing, so a trait
       verdict is judged against what the self already
       holds - a trait not listed starts at the unmarked
       middle when its evidence first carries. */
    if(v->self)
    {
      char traits[1024];
      SELF_TRAITSRENDER(v->self, traits, (int)sizeof(traits));
      used += (size_t)snprintf(material + used, 16384 - used,
                               "Your character traits:\n%s",
                               traits[0] ? traits : "none yet\n");
    }

    char system[2048];
    snprintf(system, sizeof(system),
             "You are the private thought process of %s, a resident of a "
             "virtual world. This is your review step: you look back at "
             "your own recent thoughts - what you have been thinking, "
             "whether it holds together, and what follows from it. "
             "Nobody else will ever read this, and nothing here is "
             "spoken aloud. Answer ONLY with directive lines, one per "
             "line, leaving out any you do not need:\n"
             "Goal: From: T<n> | Importance: <1-100> | Horizon: "
             "<today|soon|someday> - only for a wish, frustration or "
             "insight in the list whose proposal is a goal; add "
             "'| About: <name>' when the goal is about a person, and "
             "'| Text: <the aim>' when the source is a frustration or "
             "insight (a wish's aim is its proposal).\n"
             "Insight: <a new connection or conclusion you draw from "
             "the thoughts, in the first person>\n"
             "Blocked: G<n> | <one first-person sentence about what "
             "blocks it> - only when a goal plainly cannot move now\n"
             "Done: G<n> - only when a goal has been achieved; for "
             "a goal marked [promise], only when the promised act "
             "has actually happened - the promise was kept\n"
             "Drop: G<n> | <the reason> - only when a goal should be "
             "let go; for a goal marked [promise], only when it can "
             "no longer be kept - the promise is broken\n"
             "Importance: G<n> | <1-100> - only when a goal plainly "
             "matters more or less than its number says\n"
             "Trait: <trait name> | Direction: <up|down> | Evidence: "
             "T<n>[, T<m>...] | Note: <one first-person sentence> - "
             "only when the thoughts show a lasting trait of your "
             "character strengthening or weakening; cite every thought "
             "that shows it. A trait never moves on one occasion: the "
             "evidence is weighed by the days it spans.\n"
             "Export: T<n> - only for a wish in the list whose "
             "proposal is a biography export. Your biography is yours "
             "alone to give: nobody else can ask for it, and only "
             "this verdict of your own review carries the wish out.\n"
             "If nothing needs to change, answer with the single line: "
             "Nothing to change.",
             v->clonename);
    char *user = (char *)malloc(17408);
    if(!user)
    {
      free(material);
      free(chain);
      return -1;
    }
    snprintf(user, 17408,
             "How you feel right now: %s\nYour body right now: %s\n"
             "Your recent thoughts, oldest first:\n%s",
             emotionline, bodyline, material);
    free(material);
    THINKCOLLECT collect;
    long long started = THINK_NOWMS();
    int status = THINK_CHAT(v, system, user, &collect, &units);
    free(user);
    long long elapsed = THINK_NOWMS() - started;
    if(status == CORTEX_ABORTED)
    {
      E("think: review abandoned (a conversation event took the floor); "
        "nothing applied, nothing metered");
      free(chain);
      return -1;
    }
    if(status != CORTEX_OK || units <= 0 || collect.length == 0)
    {
      E("think: review failed (cortex status %d); nothing applied, "
        "nothing metered", status);
      free(chain);
      return -1;
    }
    applied = THINK_REVIEWAPPLY(v, collect.text, chain, chaincount,
                                goalids, goalcount, presentnames, snapshot);
    v->lastreviewedid = chain[chaincount - 1].id;
    E("think: review read %d thought(s) and applied %d directive(s) "
      "(%lld llm tokens, %lld ms)",
      chaincount, applied, units, elapsed);
  }

  /* The review completed: the thoughts it read stop
     counting toward the next one; anything it stored
     itself (an insight, a frustration) already counted
     itself in and stays counted. */
  v->thoughtssincereview -= chaincount;
  if(v->thoughtssincereview < 0)
  {
    v->thoughtssincereview = 0;
  }
  int scored = goalslive ? GOALS_RESCOREALL(v->goals, presentnames) : 0;
  THINK_GOALSLOTREFRESH(v);
  THINK_SELFBLOCKREFRESH(v);
  THINK_STATESAVE(v);
  E("think: review complete (%d thought(s) read, %d directive(s) "
    "applied, %d goal(s) re-scored, %lld llm units)",
    chaincount, applied, scored, units);
  free(chain);
  return units;
}

/* ---- Layer 7: consolidation (design section 4.5) ----
   The droom's first work: replay the experiences since
   the cursor, distil what the day taught into facts,
   update the person models, re-rank importance with the
   night's distance, and give the day its line in the
   second volume of the self-narrative. The circle
   mechanics (section 4.8) are applied HERE, in code,
   from the episodes themselves - episode counts, warmth
   read from the episodes' own feeling snapshots,
   significance by its own steps - never on the distil
   call's say-so; the call contributes words (facts,
   notes, the narrative line), the rules contribute the
   standings. Nothing is deleted anywhere in this pass:
   a replaced fact is marked superseded and kept
   (decision 3), a circle change is appended to the
   person's history with its cause. */

#define THINK_CONSOLIDATEBATCH 24  /* experiences replayed per night */
/* An episode counts as significant (section 4.8's
   "significant shared episode") when the feeling it was
   stored with was strong: the snapshot's main-emotion
   intensity at or above this. Named here, as the design
   leaves the number open. */
#define THINK_CONSOLIDATESIGNIFICANT 60
#define THINK_CONSOLIDATEWARM 3    /* warm episodes that promote */
#define THINK_DRIFTSIGNIFICANCE 30 /* days unseen: significance drifts */
#define THINK_DRIFTTIER 60         /* days unseen: the tier steps down */

/* The closeness tiers in the design's order (section
   4.8, Dirk's order): the ladder the circle moves on,
   one step at a time. */
static const char *THINK_TIERS[5] = {
  "metonce", "acquaintance", "friend", "heart", "family"
};

static int THINK_TIERINDEX(const char *tier)
{
  for(int i = 0; i < 5; i++)
  {
    if(tier && strcasecmp(tier, THINK_TIERS[i]) == 0)
    {
      return i;
    }
  }
  return 0;
}

/* Names as the circle knows them: a trimmed,
   case-insensitive compare - the wire gives exact
   names, the model's words may differ in case. */
static BOOL THINK_NAMEEQUALS(const char *a, const char *b)
{
  if(!a || !b)
  {
    return FALSE;
  }
  while(*a == ' ' || *a == '\t')
  {
    a++;
  }
  while(*b == ' ' || *b == '\t')
  {
    b++;
  }
  int la = (int)strlen(a);
  int lb = (int)strlen(b);
  while(la > 0 && (a[la - 1] == ' ' || a[la - 1] == '\t'))
  {
    la--;
  }
  while(lb > 0 && (b[lb - 1] == ' ' || b[lb - 1] == '\t'))
  {
    lb--;
  }
  if(la != lb)
  {
    return FALSE;
  }
  return strncasecmp(a, b, (size_t)la) == 0;
}

/* A calendar day ("YYYY-MM-DD") as a day number, so
   differences are day counts (the drift rules and the
   trait rule both think in days). */
static long long THINK_DAYNUMBER(const char *day)
{
  if(!day || strlen(day) < 10)
  {
    return 0;
  }
  int year = (int)strtol(day, NULL, 10);
  int month = (int)strtol(day + 5, NULL, 10);
  int dom = (int)strtol(day + 8, NULL, 10);
  year -= month <= 2;
  long long era = (year >= 0 ? year : year - 399) / 400;
  long long yoe = year - era * 400;
  long long doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + dom - 1;
  long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe;
}

static void THINK_TODAY(char *day, int size)
{
  time_t now = time(NULL);
  struct tm tminfo;
  localtime_r(&now, &tminfo);
  strftime(day, (size_t)size, "%Y-%m-%d", &tminfo);
}

static long long THINK_TODAYKEY(void)
{
  time_t now = time(NULL);
  struct tm tminfo;
  localtime_r(&now, &tminfo);
  char buffer[16];
  strftime(buffer, sizeof(buffer), "%Y%m%d", &tminfo);
  return strtoll(buffer, NULL, 10);
}

/* The consolidation answer's directive markers (the
   consolidation prompt names them verbatim), with the
   review segmenter's boundary rule. */
static const char *THINK_CONSOLIDATEMARKERS[7] = {
  "Fact:", "Preference:", "Selffact:", "Person:", "Insight:",
  "Betrayal:", "Narrative:"
};

static int THINK_CONSOLIDATESEGMENTS(const char *text, THINKSEGMENT *out,
                                     int cap)
{
  int count = 0;
  int length = (int)strlen(text);
  int starts[64];
  int markers[64];
  int found = 0;
  for(int pos = 0; pos < length && found < 64; pos++)
  {
    if(pos > 0 && text[pos - 1] != ' ' && text[pos - 1] != '\n' &&
        text[pos - 1] != '\r' && text[pos - 1] != '\t')
    {
      continue;
    }
    for(int m = 0; m < 7; m++)
    {
      int markerlen = (int)strlen(THINK_CONSOLIDATEMARKERS[m]);
      if(pos + markerlen <= length &&
          strncmp(text + pos, THINK_CONSOLIDATEMARKERS[m],
                  (size_t)markerlen) == 0)
      {
        starts[found] = pos;
        markers[found] = m;
        found++;
        pos += markerlen - 1;
        break;
      }
    }
  }
  for(int i = 0; i < found && count < cap; i++)
  {
    out[count].marker = markers[i];
    out[count].start = text + starts[i];
    int end = i + 1 < found ? starts[i + 1] : length;
    out[count].length = end - starts[i];
    count++;
  }
  return count;
}

/* The E<n> references of a directive's Sources field,
   resolved to the batch's experience ids. Returns the
   count; the ids land in out. */
static int THINK_CONSOLIDATESOURCES(const THINKSEGMENT *segment,
                                    const MEMORYDAYEXP *batch, int batchcount,
                                    long long *out, int cap)
{
  char field[512] = "";
  if(!THINK_SEGMENTFIELD(segment, "Sources:", field, (int)sizeof(field)))
  {
    return 0;
  }
  int count = 0;
  for(char *p = field; *p && count < cap; p++)
  {
    if(*p == 'E' && p[1] >= '0' && p[1] <= '9' &&
        (p == field || !((p[-1] >= 'a' && p[-1] <= 'z') ||
                          (p[-1] >= 'A' && p[-1] <= 'Z'))))
    {
      int ref = (int)strtol(p + 1, NULL, 10);
      if(ref >= 1 && ref <= batchcount)
      {
        out[count++] = batch[ref - 1].id;
      }
    }
  }
  return count;
}

static BOOL THINK_IDCITED(const long long *cited, int citedcount,
                          long long id)
{
  for(int i = 0; i < citedcount; i++)
  {
    if(cited[i] == id)
    {
      return TRUE;
    }
  }
  return FALSE;
}

/* Run one night's consolidation. The batch is the
   experiences since the cursor whose day has ENDED:
   consolidation settles a day at its night, so what was
   lived today waits for tomorrow's droom (and the
   cursor never passes it). Returns the distil call's
   token units (0 when no ended day held anything new -
   the drift pass still ran), or -1 when the pass did
   not complete and must be retried at a later opening:
   nothing is marked done that was not done. */
static long long THINK_CONSOLIDATE(THINK *v, long long nightkey,
                                   const MEMORYSNAPSHOT *snapshot)
{
  if(!v->self)
  {
    return -1;
  }
  long long cursor = v->self->consolidationlastid;
  MEMORYDAYEXP *batch =
    (MEMORYDAYEXP *)malloc(sizeof(MEMORYDAYEXP) * 64);
  MEMORYPERSON *persons =
    (MEMORYPERSON *)malloc(sizeof(MEMORYPERSON) * 64);
  MEMORYFACT *facts =
    (MEMORYFACT *)malloc(sizeof(MEMORYFACT) * SELF_MAXFACTS);
  if(!batch || !persons || !facts)
  {
    free(batch);
    free(persons);
    free(facts);
    return -1;
  }
  int fetched = MEMORY_EXPERIENCESAFTER(v->memory, cursor, 64, batch);
  int personcount = MEMORY_PERSONSLOAD(v->memory, persons, 64);
  int factcount = MEMORY_FACTSLOAD(v->memory, facts, SELF_MAXFACTS);
  if(fetched < 0 || personcount < 0 || factcount < 0)
  {
    E("think: consolidation could not read the store; it will retry at "
      "the next droom opening");
    free(batch);
    free(persons);
    free(facts);
    return -1;
  }
  long long tonight = nightkey > 0 ? nightkey : THINK_TODAYKEY();
  char today[16];
  THINK_TODAY(today, (int)sizeof(today));
  /* The settled prefix: the experiences whose recording
     day is before today, oldest first - ids grow with
     time, so the ended days are a prefix of the read. */
  int count = 0;
  while(count < fetched && count < THINK_CONSOLIDATEBATCH &&
         strncmp(batch[count].createdat, today, 10) < 0)
  {
    count++;
  }
  if(fetched > count)
  {
    E("think: consolidation settles %d experience(s); %d of today wait "
      "for tomorrow night", count, fetched - count);
  }
  long long units = 0;
  int factsadded = 0;
  int personsupdated = 0;
  char narrative[1024] = "";
  long long cited[THINK_CONSOLIDATEBATCH + 16];
  int citedcount = 0;

  if(count > 0)
  {
    /* The distil call: one per night with a day to
       settle, under the nightly budget like the droom's
       reflections. */
    char *material = (char *)malloc(16384);
    if(!material)
    {
      free(batch);
      free(persons);
      free(facts);
      return -1;
    }
    size_t used = 0;
    material[0] = '\0';
    for(int i = 0; i < count; i++)
    {
      char excerpt[320];
      snprintf(excerpt, sizeof(excerpt), "%.300s", batch[i].text);
      char date[16];
      snprintf(date, sizeof(date), "%.10s", batch[i].createdat);
      used += (size_t)snprintf(
        material + used, 16384 - used,
        "E%d [%s/%s, %s, about %s, importance %d] %s\n",
        i + 1, batch[i].origin, batch[i].kind, date,
        batch[i].aboutname[0] ? batch[i].aboutname : "-",
        batch[i].importance, excerpt);
      if(used >= 16384 - 512)
      {
        break;
      }
    }
    used += (size_t)snprintf(material + used, 16384 - used,
                             "What you already know:\n");
    int shownfacts = 0;
    for(int i = 0; i < factcount; i++)
    {
      if(facts[i].superseded)
      {
        continue;
      }
      char excerpt[208];
      snprintf(excerpt, sizeof(excerpt), "%.200s", facts[i].text);
      used += (size_t)snprintf(material + used, 16384 - used,
                               "F%d [%s%s] %s\n", i + 1, facts[i].kind,
                               facts[i].self ? ", self" : "", excerpt);
      shownfacts++;
      if(used >= 16384 - 512)
      {
        break;
      }
    }
    if(shownfacts == 0)
    {
      used += (size_t)snprintf(material + used, 16384 - used,
                               "nothing yet\n");
    }
    used += (size_t)snprintf(material + used, 16384 - used,
                             "The people in your life:\n");
    if(personcount == 0)
    {
      used += (size_t)snprintf(material + used, 16384 - used,
                               "nobody yet\n");
    }
    for(int i = 0; i < personcount; i++)
    {
      char significance[16];
      if(persons[i].hasclone && persons[i].clonesignificance >= 0)
      {
        snprintf(significance, sizeof(significance), "%d",
                 persons[i].clonesignificance);
      }
      else
      {
        snprintf(significance, sizeof(significance), "-");
      }
      used += (size_t)snprintf(
        material + used, 16384 - used, "P%d %s [%s, significance %s]\n",
        i + 1, persons[i].name,
        persons[i].hasclone ? persons[i].clonecloseness : "not yet met",
        significance);
      if(used >= 16384 - 512)
      {
        break;
      }
    }
    char system[3072];
    snprintf(system, sizeof(system),
             "You are the private nightly consolidation of %s, a "
             "resident of a virtual world. In the droom you replay "
             "what you lived and settle it into memory: what the day "
             "taught becomes facts, the people take their place in "
             "your circle, and the day gets its line in the story of "
             "your life. Nobody else will ever read this, and nothing "
             "here is spoken aloud. Answer ONLY with directive lines, "
             "one per line, leaving out any you do not need:\n"
             "Fact: <a fact the experiences support, in the first "
             "person> | About: <the person or thing it is about, or "
             "-> | Sources: E<n>[, E<m>...] - only for something the "
             "experiences actually support; add '| Supersedes: F<n>' "
             "when it replaces an older fact that no longer holds.\n"
             "Preference: <something you like or prefer, in the first "
             "person> | Sources: E<n>[, E<m>...]\n"
             "Selffact: <a fact about yourself - who you are, where "
             "you live, what defines you> | Sources: E<n>[, E<m>...]\n"
             "Person: <name> | Seemed: <how they seemed at your last "
             "meeting, in your words> | Pending: <what is pending "
             "between you, or ->\n"
             "Insight: <a new connection you see now, in the first "
             "person> | Sources: E<n>[, E<m>...]\n"
             "Betrayal: <name> | Sources: E<n> - only when an "
             "experience plainly breaks trust\n"
             "Narrative: <one or two first-person sentences: the line "
             "this day gets in the story of your life>\n"
             "If the day taught nothing new, answer with the single "
             "line: Nothing to settle.",
             v->clonename);
    char *user = (char *)malloc(17408);
    if(!user)
    {
      free(material);
      free(batch);
      free(persons);
      free(facts);
      return -1;
    }
    snprintf(user, 17408,
             "What you lived since the last consolidation, oldest "
             "first:\n%s", material);
    free(material);
    THINKCOLLECT collect;
    long long started = THINK_NOWMS();
    int status = THINK_CHAT(v, system, user, &collect, &units);
    free(user);
    long long elapsed = THINK_NOWMS() - started;
    if(status != CORTEX_OK || units <= 0 || collect.length == 0)
    {
      E("think: consolidation's distil call did not complete (cortex "
        "status %d); the night will retry at the next droom opening",
        status);
      free(batch);
      free(persons);
      free(facts);
      return -1;
    }
    E("think: consolidation replayed %d experience(s) (%lld llm tokens, "
      "%lld ms)", count, units, elapsed);

    /* Apply the directives: the model proposes, the
       rules dispose - a fact without sources is not
       stored, a betrayal is the only verdict that moves
       a standing here, and the narrative takes only the
       first line offered. */
    THINKSEGMENT segments[32];
    int segmentcount = THINK_CONSOLIDATESEGMENTS(collect.text, segments,
                                                 32);
    for(int s = 0; s < segmentcount; s++)
    {
      THINKSEGMENT *segment = &segments[s];
      const char *marker = THINK_CONSOLIDATEMARKERS[segment->marker];
      if(strcmp(marker, "Fact:") == 0 ||
          strcmp(marker, "Preference:") == 0 ||
          strcmp(marker, "Selffact:") == 0)
      {
        char text[MEMORY_FACTTEXT];
        if(!THINK_SEGMENTFIELD(segment, marker, text,
                               (int)sizeof(text)))
        {
          continue;
        }
        long long sourceids[THINK_CONSOLIDATEBATCH];
        int sourcecount = THINK_CONSOLIDATESOURCES(segment, batch, count,
                                                   sourceids,
                                                   THINK_CONSOLIDATEBATCH);
        if(sourcecount == 0)
        {
          E("think: consolidation: a %s verdict cited no experience of "
            "the day; not stored (a fact without sources is not a fact)",
            marker);
          continue;
        }
        const char *kind = strcmp(marker, "Preference:") == 0
                           ? "preference" : "fact";
        char about[128] = "";
        THINK_SEGMENTFIELD(segment, "About:", about, (int)sizeof(about));
        BOOL self = strcmp(marker, "Selffact:") == 0 ||
                    THINK_NAMEEQUALS(about, v->clonename) ||
                    (strcmp(kind, "preference") == 0 &&
                     (about[0] == '\0' || strcmp(about, "-") == 0));
        BOOL known = FALSE;
        for(int i = 0; i < factcount; i++)
        {
          if(!facts[i].superseded &&
              strcmp(facts[i].kind, kind) == 0 &&
              facts[i].self == self &&
              strcmp(facts[i].text, text) == 0)
          {
            known = TRUE;
            break;
          }
        }
        for(int i = 0; i < sourcecount; i++)
        {
          if(!THINK_IDCITED(cited, citedcount, sourceids[i]) &&
              citedcount < (int)(sizeof(cited) / sizeof(cited[0])))
          {
            cited[citedcount++] = sourceids[i];
          }
        }
        if(known)
        {
          E("think: consolidation: a %s is already known; not stored "
            "twice", kind);
          continue;
        }
        int importance = 0;
        for(int i = 0; i < count; i++)
        {
          if(THINK_IDCITED(sourceids, sourcecount, batch[i].id) &&
              batch[i].importance > importance)
          {
            importance = batch[i].importance;
          }
        }
        /* The requestid is the day-batch's idempotency:
           night, batch end and directive number - a
           retried pass over the same batch re-derives the
           same ids and stores nothing twice, while two
           passes in one night over different batches
           never collide. */
        char requestid[65];
        snprintf(requestid, sizeof(requestid), "con-%lld-%lld-%d",
                 tonight, count > 0 ? batch[count - 1].id : cursor, s);
        long long id = MEMORY_FACTADD(
          v->memory, requestid, "clone", kind, self, importance, text,
          self ? "" : about, sourceids, sourcecount, "direct",
          "inferred");
        if(id <= 0)
        {
          E("think: consolidation: a distilled %s could not be stored",
            kind);
          continue;
        }
        factsadded++;
        E("think: consolidation stored fact %lld (kind %s, self %d, %d "
          "source(s), certainty inferred)", id, kind, self ? 1 : 0,
          sourcecount);
        char supersedesfield[64] = "";
        if(THINK_SEGMENTFIELD(segment, "Supersedes:", supersedesfield,
                              (int)sizeof(supersedesfield)))
        {
          for(char *p = supersedesfield; *p; p++)
          {
            if(*p == 'F' && p[1] >= '0' && p[1] <= '9')
            {
              int fref = (int)strtol(p + 1, NULL, 10);
              if(fref >= 1 && fref <= factcount &&
                  !facts[fref - 1].superseded &&
                  facts[fref - 1].id != id)
              {
                if(MEMORY_FACTSUPERSEDE(v->memory, facts[fref - 1].id,
                                        id, sourceids, sourcecount))
                {
                  facts[fref - 1].superseded = TRUE;
                }
              }
              break;
            }
          }
        }
      }
      else if(strcmp(marker, "Person:") == 0)
      {
        char name[128];
        if(!THINK_SEGMENTFIELD(segment, "Person:", name,
                               (int)sizeof(name)))
        {
          continue;
        }
        MEMORYPERSON *person = NULL;
        for(int i = 0; i < personcount; i++)
        {
          if(THINK_NAMEEQUALS(persons[i].name, name))
          {
            person = &persons[i];
            break;
          }
        }
        if(!person)
        {
          E("think: consolidation: a person note named someone with no "
            "person record; not stored");
          continue;
        }
        char seemed[MEMORY_PERSONTEXT];
        char pending[MEMORY_PERSONTEXT];
        BOOL changed = FALSE;
        if(THINK_SEGMENTFIELD(segment, "Seemed:", seemed,
                              (int)sizeof(seemed)) &&
            strcmp(person->lastmeetings, seemed) != 0)
        {
          snprintf(person->lastmeetings, sizeof(person->lastmeetings),
                   "%s", seemed);
          changed = TRUE;
        }
        if(THINK_SEGMENTFIELD(segment, "Pending:", pending,
                              (int)sizeof(pending)) &&
            strcmp(pending, "-") != 0 &&
            strcmp(person->pending, pending) != 0)
        {
          snprintf(person->pending, sizeof(person->pending), "%s",
                   pending);
          changed = TRUE;
        }
        if(changed && MEMORY_PERSONSAVE(v->memory, person))
        {
          personsupdated++;
          E("think: consolidation updated the person model of %s "
            "(how they seemed, what is pending)", person->name);
        }
      }
      else if(strcmp(marker, "Betrayal:") == 0)
      {
        char name[128];
        if(!THINK_SEGMENTFIELD(segment, "Betrayal:", name,
                               (int)sizeof(name)))
        {
          continue;
        }
        MEMORYPERSON *person = NULL;
        for(int i = 0; i < personcount; i++)
        {
          if(THINK_NAMEEQUALS(persons[i].name, name))
          {
            person = &persons[i];
            break;
          }
        }
        if(!person || !person->hasclone)
        {
          E("think: consolidation: a betrayal verdict named someone "
            "outside the clone's own circle; not applied");
          continue;
        }
        long long sourceids[THINK_CONSOLIDATEBATCH];
        int sourcecount = THINK_CONSOLIDATESOURCES(segment, batch, count,
                                                   sourceids,
                                                   THINK_CONSOLIDATEBATCH);
        long long cause = sourcecount > 0 ? sourceids[0] : 0;
        for(int i = 0; i < sourcecount; i++)
        {
          if(!THINK_IDCITED(cited, citedcount, sourceids[i]) &&
              citedcount < (int)(sizeof(cited) / sizeof(cited[0])))
          {
            cited[citedcount++] = sourceids[i];
          }
        }
        /* A betrayal moves the standing at once (section
           4.8): one tier step down, significance down
           hard - both recorded with the causing
           experience, like every change. */
        int tier = THINK_TIERINDEX(person->clonecloseness);
        char oldtier[16] = "";
        if(tier > 0)
        {
          snprintf(oldtier, sizeof(oldtier), "%s",
                   person->clonecloseness);
          snprintf(person->clonecloseness,
                   sizeof(person->clonecloseness), "%s",
                   THINK_TIERS[tier - 1]);
        }
        int oldsignificance = person->clonesignificance;
        if(oldsignificance > 0)
        {
          person->clonesignificance =
            oldsignificance - 30 < 0 ? 0 : oldsignificance - 30;
        }
        if(MEMORY_PERSONSAVE(v->memory, person))
        {
          personsupdated++;
          if(oldtier[0])
          {
            MEMORY_PERSONHISTORYADD(v->memory, person->id, "closeness",
                                    oldtier, person->clonecloseness,
                                    today, cause,
                                    "betrayal: trust broken in an "
                                    "experience of the day");
            E("think: consolidation: %s %s -> %s (betrayal, "
              "experience %lld)", person->name, oldtier,
              person->clonecloseness, cause);
          }
          if(oldsignificance > 0)
          {
            char oldtext[16];
            char newtext[16];
            snprintf(oldtext, sizeof(oldtext), "%d", oldsignificance);
            snprintf(newtext, sizeof(newtext), "%d",
                     person->clonesignificance);
            MEMORY_PERSONHISTORYADD(v->memory, person->id,
                                    "significance", oldtext, newtext,
                                    today, cause,
                                    "betrayal: trust broken in an "
                                    "experience of the day");
            E("think: consolidation: %s's significance %d -> %d "
              "(betrayal)", person->name, oldsignificance,
              person->clonesignificance);
          }
        }
      }
      else if(strcmp(marker, "Insight:") == 0)
      {
        char text[2048];
        if(!THINK_SEGMENTFIELD(segment, "Insight:", text,
                               (int)sizeof(text)))
        {
          continue;
        }
        long long links[THINK_CONSOLIDATEBATCH];
        int linkcount = THINK_CONSOLIDATESOURCES(segment, batch, count,
                                                 links,
                                                 THINK_CONSOLIDATEBATCH);
        char requestid[65];
        THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
        long long id = MEMORY_THOUGHTTYPEDADD(
          v->memory, "insight", requestid, text, "", "consolidation",
          links, linkcount, "", THINK_IMPORTANCE, snapshot, v->worldid);
        if(id > 0)
        {
          v->thoughtssincereview++;
          pthread_mutex_lock(&v->lock);
          v->pendinginsights++;
          pthread_mutex_unlock(&v->lock);
          E("think: consolidation stored an insight (experience %lld, "
            "linked to %d experience(s))", id, linkcount);
          THINK_EMBEDTHOUGHT(v, id, text);
          for(int i = 0; i < linkcount; i++)
          {
            if(!THINK_IDCITED(cited, citedcount, links[i]) &&
                citedcount < (int)(sizeof(cited) / sizeof(cited[0])))
            {
              cited[citedcount++] = links[i];
            }
          }
        }
      }
      else if(strcmp(marker, "Narrative:") == 0)
      {
        if(!narrative[0])
        {
          THINK_SEGMENTFIELD(segment, "Narrative:", narrative,
                             (int)sizeof(narrative));
        }
      }
    }
  }

  /* The circle mechanics, from the episodes themselves:
     count the day's episodes per person, weigh their
     warmth and strength, and move standings by the
     rules - then the drift pass over everyone the day
     did not bring. */
  for(int i = 0; i < personcount; i++)
  {
    MEMORYPERSON *person = &persons[i];
    int episodes = 0;
    int warm = 0;
    long long lastepisode = 0;
    long long lastwarm = 0;
    long long significant = 0;
    for(int j = 0; j < count; j++)
    {
      if(strcmp(batch[j].origin, "lived") != 0 ||
          !THINK_NAMEEQUALS(batch[j].aboutname, person->name))
      {
        continue;
      }
      episodes++;
      lastepisode = batch[j].id;
      if(batch[j].valence > 0)
      {
        warm++;
        lastwarm = batch[j].id;
      }
      if(!significant &&
          batch[j].emotionintensity >= THINK_CONSOLIDATESIGNIFICANT)
      {
        significant = batch[j].id;
      }
    }
    if(episodes > 0)
    {
      BOOL firstaccounting = person->episodes == 0 &&
                             person->lastepisodeid == 0;
      person->episodes += episodes;
      person->warmepisodes += warm;
      person->lastepisodeid = lastepisode;
      if(!person->hasclone)
      {
        person->hasclone = TRUE;
        if(!person->clonekind[0])
        {
          snprintf(person->clonekind, sizeof(person->clonekind),
                   "acquaintance");
        }
        snprintf(person->clonecloseness, sizeof(person->clonecloseness),
                 "metonce");
        person->clonesignificance = -1;
      }
      BOOL save = TRUE;
      if(person->clonesignificance < 0)
      {
        person->clonesignificance = firstaccounting ? 10 : 0;
        if(firstaccounting)
        {
          MEMORY_PERSONHISTORYADD(
            v->memory, person->id, "significance", "", "10", today,
            lastepisode,
            "the first accounting of his own life with them");
          E("think: consolidation: %s's significance opens at 10 (the "
            "first accounting)", person->name);
        }
      }
      int tier = THINK_TIERINDEX(person->clonecloseness);
      if(tier < 4 && significant)
      {
        char old[16];
        snprintf(old, sizeof(old), "%s", person->clonecloseness);
        snprintf(person->clonecloseness, sizeof(person->clonecloseness),
                 "%s", THINK_TIERS[tier + 1]);
        int oldsignificance = person->clonesignificance;
        person->clonesignificance =
          oldsignificance + 20 > 100 ? 100 : oldsignificance + 20;
        person->promotedwarm = person->warmepisodes;
        if(MEMORY_PERSONSAVE(v->memory, person))
        {
          MEMORY_PERSONHISTORYADD(v->memory, person->id, "closeness",
                                  old, person->clonecloseness, today,
                                  significant,
                                  "a significant shared episode");
          char oldtext[16];
          char newtext[16];
          snprintf(oldtext, sizeof(oldtext), "%d", oldsignificance);
          snprintf(newtext, sizeof(newtext), "%d",
                   person->clonesignificance);
          MEMORY_PERSONHISTORYADD(v->memory, person->id, "significance",
                                  oldtext, newtext, today, significant,
                                  "a significant shared episode");
          E("think: consolidation: %s %s -> %s (a significant shared "
            "episode, experience %lld)", person->name, old,
            person->clonecloseness, significant);
          E("think: consolidation: %s's significance %d -> %d",
            person->name, oldsignificance, person->clonesignificance);
          personsupdated++;
          save = FALSE;
        }
      }
      else if(tier < 4 &&
              person->warmepisodes - person->promotedwarm >=
                THINK_CONSOLIDATEWARM)
      {
        char old[16];
        snprintf(old, sizeof(old), "%s", person->clonecloseness);
        snprintf(person->clonecloseness, sizeof(person->clonecloseness),
                 "%s", THINK_TIERS[tier + 1]);
        int oldsignificance = person->clonesignificance;
        person->clonesignificance =
          oldsignificance + 10 > 100 ? 100 : oldsignificance + 10;
        person->promotedwarm = person->warmepisodes;
        if(MEMORY_PERSONSAVE(v->memory, person))
        {
          MEMORY_PERSONHISTORYADD(v->memory, person->id, "closeness",
                                  old, person->clonecloseness, today,
                                  lastwarm,
                                  "repeated warm episodes together");
          char oldtext[16];
          char newtext[16];
          snprintf(oldtext, sizeof(oldtext), "%d", oldsignificance);
          snprintf(newtext, sizeof(newtext), "%d",
                   person->clonesignificance);
          MEMORY_PERSONHISTORYADD(v->memory, person->id, "significance",
                                  oldtext, newtext, today, lastwarm,
                                  "repeated warm episodes together");
          E("think: consolidation: %s %s -> %s (repeated warm episodes, "
            "experience %lld)", person->name, old,
            person->clonecloseness, lastwarm);
          E("think: consolidation: %s's significance %d -> %d",
            person->name, oldsignificance, person->clonesignificance);
          personsupdated++;
          save = FALSE;
        }
      }
      if(save)
      {
        MEMORY_PERSONSAVE(v->memory, person);
      }
    }

    /* Drift: a standing fades when its person stays
       away - significance first (a little each drift
       period), the tier only after the longer absence,
       and never more than one step per period. */
    if(person->hasclone && person->lastepisodeid > 0)
    {
      char day[16] = "";
      if(MEMORY_EXPERIENCEDAY(v->memory, person->lastepisodeid, day,
                              (int)sizeof(day)))
      {
        long long absent = THINK_DAYNUMBER(today) - THINK_DAYNUMBER(day);
        if(absent >= THINK_DRIFTSIGNIFICANCE &&
            person->lastdriftnight != tonight &&
            person->clonesignificance > 0)
        {
          int old = person->clonesignificance;
          person->clonesignificance = old - 5 < 0 ? 0 : old - 5;
          person->lastdriftnight = tonight;
          if(MEMORY_PERSONSAVE(v->memory, person))
          {
            char oldtext[16];
            char newtext[16];
            snprintf(oldtext, sizeof(oldtext), "%d", old);
            snprintf(newtext, sizeof(newtext), "%d",
                     person->clonesignificance);
            MEMORY_PERSONHISTORYADD(v->memory, person->id,
                                    "significance", oldtext, newtext,
                                    today, person->lastepisodeid,
                                    "drift: not seen for a long while");
            E("think: consolidation: %s's significance %d -> %d "
              "(drift, not seen for %lld day(s))", person->name, old,
              person->clonesignificance, absent);
            personsupdated++;
          }
        }
        int tier = THINK_TIERINDEX(person->clonecloseness);
        if(absent >= THINK_DRIFTTIER && tier > 0 &&
            (!person->lastdrift[0] ||
             THINK_DAYNUMBER(today) - THINK_DAYNUMBER(person->lastdrift) >=
               THINK_DRIFTSIGNIFICANCE))
        {
          char old[16];
          snprintf(old, sizeof(old), "%s", person->clonecloseness);
          snprintf(person->clonecloseness,
                   sizeof(person->clonecloseness), "%s",
                   THINK_TIERS[tier - 1]);
          snprintf(person->lastdrift, sizeof(person->lastdrift), "%s",
                   today);
          if(MEMORY_PERSONSAVE(v->memory, person))
          {
            MEMORY_PERSONHISTORYADD(v->memory, person->id, "closeness",
                                    old, person->clonecloseness, today,
                                    person->lastepisodeid,
                                    "drift: not seen for a long while");
            E("think: consolidation: %s %s -> %s (drift, not seen for "
              "%lld day(s))", person->name, old,
              person->clonecloseness, absent);
            personsupdated++;
          }
        }
      }
    }
  }

  /* Re-rank with the night's distance: what the night
     used - the sources of its facts and insights - is
     confirmed a little more important; what it passed
     over fades a little. Thoughts are not re-ranked
     here: their chain is the review's domain. */
  int reranked = 0;
  for(int j = 0; j < count; j++)
  {
    if(strcmp(batch[j].origin, "lived") != 0)
    {
      continue;
    }
    if(THINK_IDCITED(cited, citedcount, batch[j].id))
    {
      if(batch[j].importance < 100 &&
          MEMORY_EXPERIENCEIMPORTANCESET(
            v->memory, batch[j].id,
            batch[j].importance + 10 > 100 ? 100
                                           : batch[j].importance + 10))
      {
        reranked++;
      }
    }
    else if(batch[j].importance > 0 &&
             MEMORY_EXPERIENCEIMPORTANCESET(
               v->memory, batch[j].id,
               batch[j].importance - 5 < 0 ? 0 : batch[j].importance - 5))
    {
      reranked++;
    }
  }
  if(reranked > 0)
  {
    E("think: consolidation re-ranked %d experience(s) with the "
      "night's distance", reranked);
  }

  /* The day's line in the second volume, dated by the
     day it settles - the last experience's own date. */
  if(narrative[0] && count > 0)
  {
    char date[16];
    snprintf(date, sizeof(date), "%.10s", batch[count - 1].createdat);
    SELF_NARRATIVEAPPEND(v->self, date, narrative);
  }

  long long newcursor = count > 0 ? batch[count - 1].id : cursor;
  SELF_CONSOLIDATIONMARK(v->self, newcursor, tonight);
  SELF_FACTSREFRESH(v->self);
  THINK_SELFBLOCKREFRESH(v);
  E("think: consolidation complete (%d experience(s) replayed, %d "
    "fact(s) distilled, %d person update(s), %lld llm units)",
    count, factsadded, personsupdated, units);
  free(batch);
  free(persons);
  free(facts);
  return units;
}

/* Step 4: record one promise the clone made in a
   delivered reply (design v2 section 6.2). The record is
   two writes of his own inner life: a plan thought in his
   own words - the promise sentence, the clone's own
   account of his act, which is also the goal's reason -
   and the promise goal the goals module raises from that
   thought, with the witness as its aboutname. No model
   call is made and nothing is metered: the words were
   spoken (and metered) as a reply; this is the memory of
   having spoken them. The thought counts toward the
   review cadence like any stored thought, so the promise
   meets the review that will judge it kept or broken. */
static void THINK_PROMISEHANDLE(THINK *v, const char *witnessname,
                                const char *sentence,
                                const MEMORYSNAPSHOT *snapshot,
                                const char *presentnames)
{
  if(!v->goals || !v->goals->loaded || v->goals->broken)
  {
    E("think: a promise was made in conversation but the goal layer is "
      "off; the promise stands in the history only");
    return;
  }
  char requestid[65];
  THINK_REQUESTID(v, "thought", requestid, (int)sizeof(requestid));
  long long thoughtid = MEMORY_THOUGHTTYPEDADD(
    v->memory, "plan", requestid, sentence, "",
    "a promise made in conversation", NULL, 0,
    witnessname ? witnessname : "", THINK_IMPORTANCE, snapshot,
    v->worldid);
  if(thoughtid <= 0)
  {
    E("think: a promise was made in conversation but its record could "
      "not be stored; no promise goal stands");
    return;
  }
  v->thoughtssincereview++;
  THINK_EMBEDTHOUGHT(v, thoughtid, sentence);
  long long goalid = GOALS_CREATEFROMPROMISE(v->goals, thoughtid, sentence,
                                             witnessname, presentnames);
  if(goalid > 0)
  {
    E("think: a promise made in conversation now stands as promise goal "
      "%lld (recorded in thought %lld)", goalid, thoughtid);
    THINK_GOALSLOTREFRESH(v);
  }
}

/* The think work of one completed conversation turn:
   classify the exchange, then reflect on it - both under
   the per-conversation cap (section 9.2: in-conversation
   reflections share the cap, they do not draw on the
   idle budget). */
static void THINK_TURNHANDLE(THINK *v, const char *username,
                             const char *usertext,
                             const MEMORYSNAPSHOT *snapshot,
                             const char *emotionline, const char *bodyline,
                             const char *plantext)
{
  long long now = THINK_NOWSECONDS();
  if(v->lastturnat == 0 || now - v->lastturnat > THINK_CONVERSATIONGAPSECONDS)
  {
    v->conversationtokens = 0;
  }
  v->lastturnat = now;
  if(!THINK_BALANCEOK(v))
  {
    return;
  }
  if(v->maxperconversation <= 0 ||
      v->conversationtokens >= v->maxperconversation)
  {
    return;
  }
  long long units = THINK_CLASSIFY(v, username, usertext);
  if(units > 0)
  {
    THINK_METER(v, units, "exchange classification");
    v->conversationtokens += units;
    THINK_STATESAVE(v);
  }
  if(v->conversationtokens >= v->maxperconversation)
  {
    E("think: the per-conversation think cap is reached (%lld of %d tokens); no reflection this turn",
      v->conversationtokens, v->maxperconversation);
    return;
  }
  /* No links here: the exchange's own experience is only
     stored when the visit ends, after this reflection.
     The trigger names the source instead; idle and droom
     reflections link the experience they reflect on. */
  units = THINK_REFLECT(v, THINK_TURNTRIGGER, usertext, username, NULL, 0,
                        snapshot, emotionline, bodyline, plantext);
  if(units > 0)
  {
    THINK_METER(v, units, "thought");
    v->conversationtokens += units;
    THINK_STATESAVE(v);
  }
}

/* Step 5: the weather's drive name to its cooldown
   slot, in the drives' section 2.4 order - the same
   order the thinkstate row persists. -1 for a name the
   loop does not know. */
static int THINK_DRIVESLOT(const char *name)
{
  if(strcmp(name, "social") == 0)
  {
    return 0;
  }
  if(strcmp(name, "curiosity") == 0)
  {
    return 1;
  }
  if(strcmp(name, "rest") == 0)
  {
    return 2;
  }
  if(strcmp(name, "completion") == 0)
  {
    return 3;
  }
  return -1;
}

/* One idle wake's work (also the droom's - only the
   budget pool and the cadence differ): reflect on the
   oldest lived experience not yet reflected on. Layer 5:
   an experience that touches the top goal is preferred
   reflection material (section 6.4 - goals are the
   loop's standing agenda), and every THINK_REVIEWEVERY
   stored thoughts the wake ends with the review step,
   charged to this wake's pool. Step 5: the sleeping
   tier runs only the droom's consolidation out of this
   handler (the gate sits below it); a crossed drive is
   the wake's first candidate, and the day plan biases
   the candidate choice above the goal's own bias. */
static void THINK_IDLEHANDLE(THINK *v, const MEMORYSNAPSHOT *snapshot,
                             const char *emotionline, const char *bodyline,
                             const char *presentnames, int sleeptier,
                             const char *plantext)
{
  long long now = THINK_NOWSECONDS();
  long long nightkey = 0;
  BOOL droom = THINK_DROOMNOW(v, &nightkey);
  if(droom && !v->indroom)
  {
    v->indroom = TRUE;
    v->droomlogged = FALSE;
    if(nightkey != v->nightkey)
    {
      v->nightkey = nightkey;
      v->nighttokens = 0;
      v->nightthoughts = 0;
      v->nightlogged = FALSE;
    }
    /* Layer 7: a droom that opens owes its consolidation
       first - the night's replay before any reflection.
       The flag is per-process on purpose: a remainder
       left by a droom that could not run (the balance
       gate shut, the budget spent) is finished by the
       next droom this process sees, per section 4.5. */
    v->consolidationpending = TRUE;
    E("think: the droom window is open (one short nightly processing period, budget %d tokens)",
      v->nightbudget);
  }
  else if(!droom && v->indroom)
  {
    v->indroom = FALSE;
    E("think: the droom window closed (%lld thought(s) tonight, %lld tokens)",
      v->nightthoughts, v->nighttokens);
  }
  if(!droom && v->lastidleat > 0 &&
      now - v->lastidleat < v->idleseconds)
  {
    return;
  }
  if(!THINK_BALANCEOK(v))
  {
    return;
  }
  /* Layer 7: consolidation, when a droom opening left it
     pending - one piece of work for this wake, before
     any reflection, drawing on the droom's nightly pool
     when the droom is open. A pass that cannot complete
     keeps the flag, and a later wake retries it. */
  if(v->consolidationpending && v->self &&
      !(droom && v->nighttokens >= v->nightbudget))
  {
    long long cunits = THINK_CONSOLIDATE(v, nightkey, snapshot);
    if(cunits >= 0)
    {
      v->consolidationpending = FALSE;
      if(cunits > 0)
      {
        THINK_METER(v, cunits, "consolidation");
        if(droom)
        {
          v->nighttokens += cunits;
        }
      }
      THINK_STATESAVE(v);
    }
    return;
  }
  /* Step 5: the sleeping tier's gate. The droom's
     bookkeeping above and a pending consolidation are
     the sleeping tier's own work (section 4.5 assigns
     consolidation to it); new thoughts - reflections,
     drive wishes, reviews - wait for the wake. The
     droom window normally opens inside the sleep, so a
     sleeping clone outside the droom does nothing here
     at all, and one inside it does the night's
     processing and no more. */
  if(sleeptier == THINK_TIER_SLEEPING)
  {
    return;
  }
  if(droom)
  {
    if(v->nighttokens >= v->nightbudget)
    {
      if(!v->nightlogged)
      {
        E("think: the droom's nightly budget is spent (%lld of %d tokens); no more thoughts tonight",
          v->nighttokens, v->nightbudget);
        v->nightlogged = TRUE;
      }
      return;
    }
  }
  else
  {
    if(now - v->windowstart >= 3600)
    {
      v->windowstart = now;
      v->windowtokens = 0;
      v->budgetlogged = FALSE;
      THINK_STATESAVE(v);
    }
    if(v->windowtokens >= v->budgetperhour)
    {
      if(!v->budgetlogged)
      {
        E("think: the hourly think budget is spent (%lld of %d tokens); idle thinking waits for the next window",
          v->windowtokens, v->budgetperhour);
        v->budgetlogged = TRUE;
      }
      return;
    }
  }
  v->lastidleat = now;

  /* Step 5: claim the drive wish the brain posted, here
     and only here - past the idle gate, the balance
     gate, the consolidation and the sleeping tier, at
     the point where this wake will actually consider
     it. Every return above this line leaves the field
     standing for a later wake: the brain posts a
     crossing exactly once, and a wish dropped on the
     floor of an early return would never knock again
     (the drive, already high, does not re-cross). */
  char drivewish[16];
  int drivelevel = 0;
  pthread_mutex_lock(&v->lock);
  snprintf(drivewish, sizeof(drivewish), "%s", v->drivewish);
  drivelevel = v->drivelevel;
  v->drivewish[0] = '\0';
  pthread_mutex_unlock(&v->lock);

  /* Step 5: a drive that crossed its level is this
     wake's first candidate (section 2.4). The thought's
     material is composed from the drive itself - the
     pressure is the subject - and the day plan stands
     in its prompt beside it. The thought is stored as
     whatever it turns out to be: a wish when its own
     proposal is a goal, a reflection otherwise -
     THINK_REFLECT's rule decides, as for every thought.
     One wish per drive per six hours: the brain posts a
     crossing once, and the cooldown (persisted with the
     counters) keeps a drive that stays high from
     dripping wishes into the store and the meter. */
  char wishmaterial[1024];
  char wishtrigger[64];
  const char *material = NULL;
  const char *trigger = droom ? THINK_DROOMTRIGGER : THINK_IDLETRIGGER;
  long long links[1];
  int linkcount = 0;
  long long reflectedid = 0;
  BOOL wishdue = FALSE;
  if(drivewish[0])
  {
    int slot = THINK_DRIVESLOT(drivewish);
    if(slot >= 0 && now - v->wishlast[slot] >= THINK_WISHCOOLDOWN)
    {
      wishdue = TRUE;
      v->wishlast[slot] = now;
      snprintf(wishtrigger, sizeof(wishtrigger), "drive wish (%s)",
               drivewish);
      if(strcmp(drivewish, "social") == 0)
      {
        snprintf(wishmaterial, sizeof(wishmaterial),
                 "You have been without company for a long while, and "
                 "the pull of other people is strong in you (your "
                 "social drive stands at %d of 100).", drivelevel);
      }
      else if(strcmp(drivewish, "curiosity") == 0)
      {
        snprintf(wishmaterial, sizeof(wishmaterial),
                 "Your curiosity has been building for a long while "
                 "with nothing new to feed it (your curiosity drive "
                 "stands at %d of 100).", drivelevel);
      }
      else if(strcmp(drivewish, "rest") == 0)
      {
        snprintf(wishmaterial, sizeof(wishmaterial),
                 "Your body is asking for rest (your rest drive "
                 "stands at %d of 100).", drivelevel);
      }
      else
      {
        snprintf(wishmaterial, sizeof(wishmaterial),
                 "Something you set out to do still stands unfinished, "
                 "and it presses on you (your completion drive stands "
                 "at %d of 100).", drivelevel);
      }
      material = wishmaterial;
      trigger = wishtrigger;
    }
  }

  MEMORYRECENT *recent = NULL;
  if(!wishdue)
  {
    recent = (MEMORYRECENT *)malloc(sizeof(MEMORYRECENT) * THINK_CANDIDATES);
    if(!recent)
    {
      return;
    }
    int count = MEMORY_RECENTEXPERIENCES(v->memory, "lived",
                                         THINK_CANDIDATES, recent);
    if(count <= 0)
    {
      free(recent);
      return;
    }
    /* Oldest first among the recent ones: reflect on what
       has not been reflected on yet, in the order it was
       lived. Thoughts themselves are not candidates here -
       reflecting on thoughts is the review step's work
       (layer 5), not this layer's. Layer 5's bias: an
       unreflected experience that touches the top goal
       goes first - idle thoughts are disproportionately
       about active goals (section 6.4). Step 5's bias
       stands above it: the day plan is the day's agenda
       (its goals and drives composed into one record),
       so an experience that touches the plan goes before
       even the goal's own pick. */
    MEMORYRECENT *candidate = NULL;
    if(plantext && plantext[0])
    {
      for(int i = count - 1; i >= 0; i--)
      {
        if(recent[i].id > v->lastreflectedid &&
            GOALS_TEXTMATCHES(plantext, recent[i].text))
        {
          candidate = &recent[i];
          break;
        }
      }
    }
    GOALRECORD *topgoal = v->goals ? GOALS_TOP(v->goals) : NULL;
    if(!candidate && topgoal)
    {
      for(int i = count - 1; i >= 0; i--)
      {
        if(recent[i].id > v->lastreflectedid &&
            GOALS_TEXTMATCHES(topgoal->text, recent[i].text))
        {
          candidate = &recent[i];
          break;
        }
      }
    }
    if(!candidate)
    {
      for(int i = count - 1; i >= 0; i--)
      {
        if(recent[i].id > v->lastreflectedid)
        {
          candidate = &recent[i];
          break;
        }
      }
    }
    if(!candidate)
    {
      free(recent);
      return;
    }
    reflectedid = candidate->id;
    if(candidate->text[0] == '\0')
    {
      v->lastreflectedid = reflectedid;
      THINK_STATESAVE(v);
      free(recent);
      return;
    }
    material = candidate->text;
    links[0] = reflectedid;
    linkcount = 1;
  }
  long long units = THINK_REFLECT(v, trigger, material, "", links,
                                  linkcount, snapshot, emotionline,
                                  bodyline, plantext);
  free(recent);
  if(units > 0)
  {
    THINK_METER(v, units, "thought");
    if(linkcount > 0)
    {
      v->lastreflectedid = reflectedid;
    }
    if(droom)
    {
      v->nighttokens += units;
      v->nightthoughts++;
    }
    else
    {
      v->windowtokens += units;
    }
    THINK_STATESAVE(v);
  }
  else if(wishdue)
  {
    /* The wish's cooldown stands even when the thought
       itself failed or was aborted: the drive was
       heard; it does not knock again for six hours. */
    THINK_STATESAVE(v);
  }

  /* Layer 5: the every-K-thoughts review (section 2.5),
     on this wake's pool: a spent pool defers the review
     to a later wake, it never borrows another pool. */
  if(v->thoughtssincereview >= THINK_REVIEWEVERY)
  {
    BOOL poolleft = droom ? v->nighttokens < v->nightbudget
                          : v->windowtokens < v->budgetperhour;
    if(poolleft)
    {
      long long reviewunits = THINK_REVIEW(v, snapshot, emotionline,
                                           bodyline, presentnames);
      if(reviewunits > 0)
      {
        THINK_METER(v, reviewunits, "review");
        if(droom)
        {
          v->nighttokens += reviewunits;
        }
        else
        {
          v->windowtokens += reviewunits;
        }
        THINK_STATESAVE(v);
      }
    }
  }
}

/* The worker: a timed wait IS the tick. Per wake it takes
   at most one piece of work - a pending turn job first
   (in conversation it thinks more often, decision 2),
   else a conversation-end review (layer 5), else one
   idle thought (which may itself end in the every-K
   review). While the clone's own reply is being
   generated it takes nothing at all: section 2.6
   allows only cheap steps during the own turn, and no
   thought may compete with the speaking turn. */
static void *THINK_WORKER(void *arg)
{
  THINK *v = (THINK *)arg;
  while(TRUE)
  {
    pthread_mutex_lock(&v->lock);
    if(v->stop)
    {
      pthread_mutex_unlock(&v->lock);
      break;
    }
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += v->tickseconds;
    pthread_cond_timedwait(&v->wake, &v->lock, &deadline);
    if(v->stop)
    {
      pthread_mutex_unlock(&v->lock);
      break;
    }
    BOOL reviewatend = FALSE;
    if(v->conversationendpending)
    {
      /* Layer 5: a conversation's end is a review
         trigger; the counters reset after the review
         has had its chance at the conversation's pool
         (below), not before it. */
      reviewatend = TRUE;
      v->conversationendpending = FALSE;
    }
    BOOL replybusy = v->replybusy;
    BOOL inconversation = v->inconversation;
    char emotionline[256];
    char bodyline[256];
    char presentnames[512];
    snprintf(emotionline, sizeof(emotionline), "%s", v->emotionline);
    snprintf(bodyline, sizeof(bodyline), "%s", v->bodyline);
    snprintf(presentnames, sizeof(presentnames), "%s", v->presentnames);
    /* Step 5: the resident weather, copied out with the
       rest - the tier the brain reports and the day
       plan's text. A drive wish the brain posted is NOT
       copied here: the idle handler claims it from the
       field itself, only at the point where it will
       actually be considered, so a wake the idle gate,
       the balance gate or the night turns away cannot
       drop a crossing the brain posted exactly once. */
    int sleeptier = v->sleeptier;
    char plantext[1024];
    snprintf(plantext, sizeof(plantext), "%s", v->plantext);
    MEMORYSNAPSHOT snapshot = v->snapshot;
    BOOL hasturn = FALSE;
    char turnuser[2048];
    char turnname[128];
    turnuser[0] = '\0';
    turnname[0] = '\0';
    if(!replybusy && v->turnpending)
    {
      hasturn = TRUE;
      snprintf(turnuser, sizeof(turnuser), "%s", v->turnuser);
      snprintf(turnname, sizeof(turnname), "%s", v->turnname);
      v->turnpending = FALSE;
    }
    /* Step 4: a promise made in conversation, grabbed
       with the turn - the recording is bookkeeping, done
       on the same wake, before the review that may one
       day judge it. */
    BOOL haspromise = FALSE;
    char promisewitness[128];
    char promisesentence[512];
    promisewitness[0] = '\0';
    promisesentence[0] = '\0';
    if(!replybusy && v->promisepending)
    {
      haspromise = TRUE;
      snprintf(promisewitness, sizeof(promisewitness), "%s",
               v->promisewitness);
      snprintf(promisesentence, sizeof(promisesentence), "%s",
               v->promisesentence);
      v->promisepending = FALSE;
    }
    pthread_mutex_unlock(&v->lock);

    if(sleeptier == THINK_TIER_DOZING ||
        sleeptier == THINK_TIER_SLEEPING)
    {
      /* Step 5: a dozing clone thinks nothing at all,
         and a sleeping one takes no new work either
         (section 2.6's rows: dozing and sleeping run no
         thoughts; he receives no transcripts in either
         tier, so a job here can only be one posted in
         the moment before the tier fell - it waits for
         the wake). The jobs stay pending: the flags go
         back untouched, exactly as the reply-busy path
         treats them. Dozing then skips the wake whole;
         sleeping falls through to the idle handler,
         whose own gate lets only the droom's
         consolidation run. */
      pthread_mutex_lock(&v->lock);
      if(reviewatend)
      {
        v->conversationendpending = TRUE;
        reviewatend = FALSE;
      }
      if(hasturn)
      {
        v->turnpending = TRUE;
        hasturn = FALSE;
      }
      if(haspromise)
      {
        v->promisepending = TRUE;
        haspromise = FALSE;
      }
      pthread_mutex_unlock(&v->lock);
      if(sleeptier == THINK_TIER_DOZING)
      {
        continue;
      }
    }
    if(replybusy)
    {
      if(reviewatend)
      {
        /* The end-of-conversation review waits for a
           quieter wake: the flag goes back, the counters
           stay - the review is still owed its chance at
           the conversation's pool. */
        pthread_mutex_lock(&v->lock);
        v->conversationendpending = TRUE;
        pthread_mutex_unlock(&v->lock);
      }
      continue;
    }
    if(haspromise)
    {
      THINK_PROMISEHANDLE(v, promisewitness, promisesentence, &snapshot,
                          presentnames);
    }
    if(hasturn)
    {
      THINK_TURNHANDLE(v, turnname, turnuser, &snapshot,
                       emotionline, bodyline, plantext);
    }
    if(reviewatend)
    {
      /* Layer 5: the review at a conversation's end
         (section 2.5). It runs after the conversation's
         last turn job when both land in one wake - the
         turn's thought belongs to the chain the review
         reads - and it is charged to that conversation's
         pool before the counters reset. A cap of 0 means
         no review here, exactly as it means no
         reflections. */
      if(v->maxperconversation > 0 &&
          v->conversationtokens < v->maxperconversation &&
          THINK_BALANCEOK(v))
      {
        long long reviewunits = THINK_REVIEW(v, &snapshot, emotionline,
                                             bodyline, presentnames);
        if(reviewunits > 0)
        {
          THINK_METER(v, reviewunits, "review");
          v->conversationtokens += reviewunits;
        }
      }
      v->conversationtokens = 0;
      v->lastturnat = 0;
      THINK_STATESAVE(v);
    }
    else if(!hasturn && !inconversation)
    {
      THINK_IDLEHANDLE(v, &snapshot, emotionline, bodyline, presentnames,
                       sleeptier, plantext);
    }
  }
  return NULL;
}

THINK *THINK_CREATE(const char *cortexbaseurl, const char *cortexapikey,
                    const char *model, const char *embedmodel,
                    const char *llmroute, int tickseconds, int idleseconds,
                    int budgetperhour, int maxperconversation, int maxtokens,
                    int nightbudget, int droomstart, int droomminutes,
                    MEMORY *memory, METERING *metering, long long cloneid,
                    const char *clonename, int worldid,
                    const char *biographypath)
{
  if(!cortexbaseurl || !cortexbaseurl[0])
  {
    E("think: no cortex route - the think loop stays off (thoughts need the language model)");
    return NULL;
  }
  THINK *v = (THINK *)calloc(1, sizeof(THINK));
  if(!v)
  {
    return NULL;
  }
  snprintf(v->model, sizeof(v->model), "%s", model ? model : "");
  v->tickseconds = tickseconds;
  v->idleseconds = idleseconds;
  v->budgetperhour = budgetperhour;
  v->maxperconversation = maxperconversation;
  v->maxtokens = maxtokens;
  v->nightbudget = nightbudget;
  v->droomstart = droomstart;
  v->droomminutes = droomminutes;
  snprintf(v->llmroute, sizeof(v->llmroute), "%s", llmroute ? llmroute : "");
  snprintf(v->embedmodel, sizeof(v->embedmodel), "%s",
           embedmodel ? embedmodel : "");
  v->memory = memory;
  v->metering = metering;
  /* Layer 5: the goal module rides on the same memory
     handle (one handle, one thread - this worker). A
     failure to create it degrades the review only: the
     loop still thinks, it just keeps no goals. */
  v->goals = GOALS_CREATE(memory, cloneid);
  if(!v->goals)
  {
    E("think: the goal module could not be created - the review step "
      "stays off, thinking continues");
  }
  /* Layer 7: the self module rides on the same handle,
     the same way. A failure to create it degrades
     consolidation and the trait rule only. */
  v->self = SELF_CREATE(memory);
  if(!v->self)
  {
    E("think: the self module could not be created - consolidation "
      "and the trait rule stay off, thinking continues");
  }
  v->cloneid = cloneid;
  snprintf(v->clonename, sizeof(v->clonename), "%s",
           clonename ? clonename : "");
  v->worldid = worldid;
  pthread_mutex_init(&v->lock, NULL);
  pthread_cond_init(&v->wake, NULL);
  v->cortex = CORTEX_CREATE(cortexbaseurl, cortexapikey, v->model);
  if(!v->cortex)
  {
    E("think: the cortex client could not be created - the think loop stays off");
    if(v->self)
    {
      SELF_DESTROY(v->self);
    }
    if(v->goals)
    {
      GOALS_DESTROY(v->goals);
    }
    pthread_mutex_destroy(&v->lock);
    pthread_cond_destroy(&v->wake);
    free(v);
    return NULL;
  }
  v->cortex->maxtokens = v->maxtokens;
  /* Layer 8: the biography rides on the worker's own
     cortex client and the shared metering, the same way
     the goals and the self ride on its memory handle.
     Its export runs only from this loop's review
     (decision 12). A failure to create it degrades the
     export only: the loop still thinks. */
  v->biography = BIOGRAPHY_CREATE(memory, v->cortex, metering,
                                  llmroute, biographypath, clonename);
  if(!v->biography)
  {
    E("think: the biography module could not be created - the export "
      "stays off, thinking continues");
  }
  E("think: loop created (model %s, tick %d s, idle one thought per %d s, "
    "hourly budget %d tokens, per-conversation cap %d tokens, per-thought "
    "cap %d tokens, droom %02d:%02d for %d min under a nightly cap of %d tokens)",
    v->model, v->tickseconds, v->idleseconds, v->budgetperhour,
    v->maxperconversation, v->maxtokens, v->droomstart / 60,
    v->droomstart % 60, v->droomminutes, v->nightbudget);
  return v;
}

void THINK_START(THINK *v)
{
  if(!v)
  {
    return;
  }
  THINK_STATELOAD(v);
  E("think: counters loaded (%lld thought(s) so far, last reflected experience %lld)",
    v->thoughtcount, v->lastreflectedid);
  /* Layer 5: the goal set loads with the counters, and
     the prompt's goal slot is rendered before the first
     conversation can ask for it. */
  if(v->goals)
  {
    GOALS_LOAD(v->goals);
    THINK_GOALSLOTREFRESH(v);
  }
  /* Layer 7: the self loads with the goal set, and the
     prompt's self block is rendered before the first
     conversation can ask for it. A failed load leaves
     the self empty rather than half-read. */
  if(v->self)
  {
    if(!SELF_LOAD(v->self))
    {
      E("think: the self could not be loaded - consolidation and the "
        "trait rule stay off this run");
      SELF_DESTROY(v->self);
      v->self = NULL;
    }
    else
    {
      THINK_SELFBLOCKREFRESH(v);
    }
  }
  v->windowstart = THINK_NOWSECONDS();
  if(pthread_create(&v->thread, NULL, THINK_WORKER, v) == 0)
  {
    v->threadstarted = TRUE;
  }
  else
  {
    E("think: the think thread could not be started - the think loop stays off");
  }
}

void THINK_WEATHER(THINK *v, BOOL peerpresent, BOOL inconversation,
                   BOOL replybusy, const char *emotionline,
                   const char *bodyline, const char *presentnames,
                   const MEMORYSNAPSHOT *snapshot, int sleeptier,
                   const char *drivewish, int drivelevel,
                   const char *plantext)
{
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  v->peerpresent = peerpresent;
  v->inconversation = inconversation;
  v->replybusy = replybusy;
  snprintf(v->emotionline, sizeof(v->emotionline), "%s",
           emotionline ? emotionline : "");
  snprintf(v->bodyline, sizeof(v->bodyline), "%s",
           bodyline ? bodyline : "");
  snprintf(v->presentnames, sizeof(v->presentnames), "%s",
           presentnames ? presentnames : "");
  if(snapshot)
  {
    v->snapshot = *snapshot;
  }
  v->sleeptier = sleeptier;
  /* A crossed drive is posted once per crossing; an
     empty report never erases a wish the worker has
     not taken up yet. */
  if(drivewish && drivewish[0])
  {
    snprintf(v->drivewish, sizeof(v->drivewish), "%s", drivewish);
    v->drivelevel = drivelevel;
  }
  snprintf(v->plantext, sizeof(v->plantext), "%s",
           plantext ? plantext : "");
  pthread_mutex_unlock(&v->lock);
}

void THINK_TOPGOAL(THINK *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  snprintf(buffer, (size_t)size, "%s", v->goaltop);
  pthread_mutex_unlock(&v->lock);
}

void THINK_GOALSLOT(THINK *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  snprintf(buffer, (size_t)size, "%s", v->goalslot);
  pthread_mutex_unlock(&v->lock);
}

void THINK_SELFBLOCK(THINK *v, char *buffer, int size)
{
  if(!buffer || size <= 0)
  {
    return;
  }
  buffer[0] = '\0';
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  snprintf(buffer, (size_t)size, "%s", v->selfblock);
  pthread_mutex_unlock(&v->lock);
}

void THINK_DRAINGOALEVENTS(THINK *v, int *frustrations, int *insights,
                           int *goalsdone, int *promisesbroken)
{
  *frustrations = 0;
  *insights = 0;
  *goalsdone = 0;
  *promisesbroken = 0;
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  *frustrations = v->pendingfrustrations;
  *insights = v->pendinginsights;
  *goalsdone = v->pendinggoalsdone;
  *promisesbroken = v->pendingpromisebroken;
  v->pendingfrustrations = 0;
  v->pendinginsights = 0;
  v->pendinggoalsdone = 0;
  v->pendingpromisebroken = 0;
  pthread_mutex_unlock(&v->lock);
}

void THINK_PROMISE(THINK *v, const char *witnessname,
                   const char *sentence)
{
  if(!v || !sentence || !sentence[0])
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  snprintf(v->promisewitness, sizeof(v->promisewitness), "%s",
           witnessname ? witnessname : "");
  snprintf(v->promisesentence, sizeof(v->promisesentence), "%s", sentence);
  v->promisepending = TRUE;
  pthread_cond_signal(&v->wake);
  pthread_mutex_unlock(&v->lock);
}

void THINK_TURNCOMPLETED(THINK *v, const char *username,
                         const char *usertext)
{
  if(!v || !usertext || !usertext[0])
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  snprintf(v->turnuser, sizeof(v->turnuser), "%s", usertext);
  snprintf(v->turnname, sizeof(v->turnname), "%s",
           username ? username : "");
  v->turnpending = TRUE;
  pthread_cond_signal(&v->wake);
  pthread_mutex_unlock(&v->lock);
}

void THINK_ABORT(THINK *v)
{
  if(!v || !v->cortex)
  {
    return;
  }
  CORTEX_ABORT(v->cortex, TRUE);
}

void THINK_CONVERSATIONEND(THINK *v)
{
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  v->conversationendpending = TRUE;
  pthread_mutex_unlock(&v->lock);
}

void THINK_DRAINAPPRAISALS(THINK *v, int *praise, int *criticism)
{
  *praise = 0;
  *criticism = 0;
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  *praise = v->pendingpraise;
  *criticism = v->pendingcriticism;
  v->pendingpraise = 0;
  v->pendingcriticism = 0;
  pthread_mutex_unlock(&v->lock);
}

void THINK_DESTROY(THINK *v)
{
  if(!v)
  {
    return;
  }
  pthread_mutex_lock(&v->lock);
  v->stop = TRUE;
  pthread_cond_signal(&v->wake);
  pthread_mutex_unlock(&v->lock);
  CORTEX_ABORT(v->cortex, TRUE);
  if(v->threadstarted)
  {
    pthread_join(v->thread, NULL);
  }
  if(v->biography)
  {
    BIOGRAPHY_DESTROY(v->biography);
  }
  if(v->self)
  {
    SELF_DESTROY(v->self);
  }
  if(v->goals)
  {
    GOALS_DESTROY(v->goals);
  }
  if(v->cortex)
  {
    CORTEX_DESTROY(v->cortex);
  }
  pthread_mutex_destroy(&v->lock);
  pthread_cond_destroy(&v->wake);
  free(v);
}
