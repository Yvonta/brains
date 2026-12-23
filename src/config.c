#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, int dst_size, const char *src)
{
    if (!dst || dst_size <= 0) return;
    if (!src) src = "";
    snprintf(dst, (size_t)dst_size, "%s", src);
}

static void set_str(char *dst, int dst_size, const char *value)
{
    if (value && *value) copy_str(dst, dst_size, value);
}

static void apply(CONFIG *v, const char *key, const char *value)
{
    if (!key || !value) return;
    if (strcmp(key, "axonurl") == 0) set_str(v->axonurl, (int)sizeof(v->axonurl), value);
    else if (strcmp(key, "apikey") == 0) set_str(v->apikey, (int)sizeof(v->apikey), value);
    else if (strcmp(key, "userid") == 0) set_str(v->userid, (int)sizeof(v->userid), value);
    else if (strcmp(key, "replytext") == 0) set_str(v->replytext, (int)sizeof(v->replytext), value);
    else if (strcmp(key, "cortexbaseurl") == 0) set_str(v->cortexbaseurl, (int)sizeof(v->cortexbaseurl), value);
    else if (strcmp(key, "cortexapikey") == 0) set_str(v->cortexapikey, (int)sizeof(v->cortexapikey), value);
    else if (strcmp(key, "llmmodel") == 0) set_str(v->llmmodel, (int)sizeof(v->llmmodel), value);
    else if (strcmp(key, "persona") == 0) set_str(v->persona, (int)sizeof(v->persona), value);
    else if (strcmp(key, "cardfacts") == 0) set_str(v->cardfacts, (int)sizeof(v->cardfacts), value);
    else if (strcmp(key, "fallbacktext") == 0) set_str(v->fallbacktext, (int)sizeof(v->fallbacktext), value);
    else if (strcmp(key, "llmroute") == 0) set_str(v->llmroute, (int)sizeof(v->llmroute), value);
    else if (strcmp(key, "apibaseurl") == 0) set_str(v->apibaseurl, (int)sizeof(v->apibaseurl), value);
    else if (strcmp(key, "graceline") == 0) set_str(v->graceline, (int)sizeof(v->graceline), value);
    else if (strcmp(key, "memoryhost") == 0) set_str(v->memoryhost, (int)sizeof(v->memoryhost), value);
    else if (strcmp(key, "memoryport") == 0)
    {
        int port = atoi(value);
        if (port > 0 && port <= 65535) v->memoryport = port;
    }
    else if (strcmp(key, "memoryuser") == 0) set_str(v->memoryuser, (int)sizeof(v->memoryuser), value);
    else if (strcmp(key, "memorypassword") == 0) set_str(v->memorypassword, (int)sizeof(v->memorypassword), value);
    else if (strcmp(key, "memorykey") == 0) set_str(v->memorykey, (int)sizeof(v->memorykey), value);
    else if (strcmp(key, "embedmodel") == 0) set_str(v->embedmodel, (int)sizeof(v->embedmodel), value);
    else if (strcmp(key, "recallcandidates") == 0)
    {
        int count = atoi(value);
        if (count > 0 && count <= 5000) v->recallcandidates = count;
    }
    else if (strcmp(key, "recalltop") == 0)
    {
        int count = atoi(value);
        if (count > 0 && count <= 20) v->recalltop = count;
    }
    else if (strcmp(key, "stagemaxturns") == 0)
    {
        int count = atoi(value);
        if (count > 0 && count <= 10) v->stagemaxturns = count;
    }
    else if (strcmp(key, "stagemaxlines") == 0)
    {
        int count = atoi(value);
        if (count >= 0 && count <= 32) v->stagemaxlines = count;
    }
    else if (strcmp(key, "weightvector") == 0) v->weightvector = atoi(value);
    else if (strcmp(key, "weightemotion") == 0) v->weightemotion = atoi(value);
    else if (strcmp(key, "weightkeyword") == 0) v->weightkeyword = atoi(value);
    else if (strcmp(key, "weightimportance") == 0) v->weightimportance = atoi(value);
    else if (strcmp(key, "weightrecency") == 0) v->weightrecency = atoi(value);
    else if (strcmp(key, "thinkmodel") == 0) set_str(v->thinkmodel, (int)sizeof(v->thinkmodel), value);
    else if (strcmp(key, "thinktickseconds") == 0)
    {
        int seconds = atoi(value);
        if (seconds >= 1 && seconds <= 3600) v->thinktickseconds = seconds;
    }
    else if (strcmp(key, "thinkidleseconds") == 0)
    {
        int seconds = atoi(value);
        if (seconds >= 1 && seconds <= 86400) v->thinkidleseconds = seconds;
    }
    else if (strcmp(key, "thinkbudgetperhour") == 0)
    {
        int budget = atoi(value);
        if (budget >= 0) v->thinkbudgetperhour = budget;
    }
    else if (strcmp(key, "thinkmaxperconversation") == 0)
    {
        int cap = atoi(value);
        if (cap >= 0) v->thinkmaxperconversation = cap;
    }
    else if (strcmp(key, "thinkmaxtokens") == 0)
    {
        int cap = atoi(value);
        if (cap >= 16 && cap <= 4096) v->thinkmaxtokens = cap;
    }
    else if (strcmp(key, "consolidationbudgetpernight") == 0)
    {
        int budget = atoi(value);
        if (budget >= 0) v->consolidationbudgetpernight = budget;
    }
    else if (strcmp(key, "thinkdroomstart") == 0)
    {
        int minutes = atoi(value);
        if (minutes >= 0 && minutes <= 1439) v->thinkdroomstart = minutes;
    }
    else if (strcmp(key, "thinkdroomminutes") == 0)
    {
        int minutes = atoi(value);
        if (minutes >= 1 && minutes <= 720) v->thinkdroomminutes = minutes;
    }
    else if (strcmp(key, "biographypath") == 0) set_str(v->biographypath, (int)sizeof(v->biographypath), value);
    else if (strcmp(key, "cloneautonomy") == 0) set_str(v->cloneautonomy, (int)sizeof(v->cloneautonomy), value);
    else if (strcmp(key, "chatterbudgetperhour") == 0)
    {
        int budget = atoi(value);
        if (budget >= 0) v->chatterbudgetperhour = budget;
    }
    else if (strcmp(key, "chattermaxexchange") == 0)
    {
        int bound = atoi(value);
        if (bound >= 1 && bound <= 1000) v->chattermaxexchange = bound;
    }
    else if (strcmp(key, "chattercooldownseconds") == 0)
    {
        int seconds = atoi(value);
        if (seconds >= 0 && seconds <= 86400) v->chattercooldownseconds = seconds;
    }
    else if (strcmp(key, "turntimeoutseconds") == 0)
    {
        int seconds = atoi(value);
        if (seconds >= 0 && seconds <= 3600) v->turntimeoutseconds = seconds;
    }
    else if (strcmp(key, "sleepstart") == 0)
    {
        int minutes = atoi(value);
        if (minutes >= 0 && minutes <= 1439) v->sleepstart = minutes;
    }
    else if (strcmp(key, "sleepminutes") == 0)
    {
        int minutes = atoi(value);
        if (minutes >= 1 && minutes <= 1440) v->sleepminutes = minutes;
    }
    else if (strcmp(key, "winddownminutes") == 0)
    {
        int minutes = atoi(value);
        if (minutes >= 0 && minutes <= 720) v->winddownminutes = minutes;
    }
    else if (strcmp(key, "dozeafterseconds") == 0)
    {
        int seconds = atoi(value);
        if (seconds >= 1 && seconds <= 86400) v->dozeafterseconds = seconds;
    }
    else if (strcmp(key, "drivewishlevel") == 0)
    {
        int level = atoi(value);
        if (level >= 10 && level <= 100) v->drivewishlevel = level;
    }
}

static void apply_env(CONFIG *v, const char *key)
{
    char envname[64];
    snprintf(envname, sizeof(envname), "BRAINS_%s", key);
    for (char *p = envname; *p; p++)
    {
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    const char *value = getenv(envname);
    if (value && *value) apply(v, key, value);
}

CONFIG *CONFIG_CREATE(const char *path)
{
    CONFIG *v = (CONFIG *)calloc(1, sizeof(CONFIG));
    if (!v) return NULL;

    /* defaults: a local Axon, no credentials (main refuses to
       run without them), and the step-1 canned reply */
    copy_str(v->axonurl, (int)sizeof(v->axonurl), "ws://127.0.0.1:8079");
    copy_str(v->replytext, (int)sizeof(v->replytext),
             "Hello, I am a clone. I cannot really talk yet - my brain is still being built.");
    /* step 2: no Cortex by default (empty base URL = LLM off);
       the model Dirk's Cortex has pulled, the cortex route,
       and one short fallback sentence */
    copy_str(v->llmmodel, (int)sizeof(v->llmmodel), "gemma2:2b");
    copy_str(v->llmroute, (int)sizeof(v->llmroute), "cortex");
    copy_str(v->fallbacktext, (int)sizeof(v->fallbacktext),
             "Sorry, I cannot answer right now.");
    /* step 3: the API of record (same default as Axon's
       apibaseurl), one graceful line for an empty balance,
       and the clone's own memory MariaDB on this machine.
       Memory stays off until memorykey is set: no key, no
       persistent memory, and Brains runs exactly as step 2. */
    copy_str(v->apibaseurl, (int)sizeof(v->apibaseurl), "https://yvonta.net");
    copy_str(v->graceline, (int)sizeof(v->graceline),
             "I have to be quiet for now - my credits have run out. I hope we can talk again soon.");
    copy_str(v->memoryhost, (int)sizeof(v->memoryhost), "127.0.0.1");
    v->memoryport = 3306;
    /* v2 layer 3: hybrid retrieval (design v2 section 5) -
       the embedding model beside the LLM on Cortex, the
       bounded candidate set and prompt slots, and the
       section 5.3 starting weights as integer percents.
       The weights are normalised at use; a sum of zero
       falls back to these defaults in the brain. */
    copy_str(v->embedmodel, (int)sizeof(v->embedmodel), "nomic-embed-text");
    v->recallcandidates = 200;
    v->recalltop = 3;
    /* section 5A (the stage): the conversation prompt is
       a small room that does not grow with the clone's
       age - the last 8 history turns, however long the
       loaded history is, and at most 3 lines of the self
       block beside the persona. The full history and the
       full self still exist behind the stage; these two
       numbers only bound what is served to the speaking
       self. */
    v->stagemaxturns = 8;
    v->stagemaxlines = 3;
    v->weightvector = 40;
    v->weightemotion = 25;
    v->weightkeyword = 15;
    v->weightimportance = 10;
    v->weightrecency = 10;
    /* v2 layer 4: the think loop (design v2 sections 2.6
       and 9.2, decision 2's rates). The tick is the design's
       5 seconds; idle thinking is sized for roughly one
       thought per few minutes of idle wakefulness (one
       thought every 180 idle seconds, 20000 tokens per
       hour as the hard cap); a conversation's reflections
       share its own cap; a thought is a paragraph, not an
       essay (256 output tokens); the droom - the one short
       nightly processing period - opens at 03:00 local for
       30 minutes under the nightly cap. A budget of 0 is a
       hard off for its kind of thinking. thinkmodel stays
       empty: the thinking then uses the llmmodel, as
       decision 6 settled (same model at first). */
    v->thinktickseconds = 5;
    v->thinkidleseconds = 180;
    v->thinkbudgetperhour = 20000;
    v->thinkmaxperconversation = 4000;
    v->thinkmaxtokens = 256;
    v->consolidationbudgetpernight = 30000;
    v->thinkdroomstart = 180;
    v->thinkdroomminutes = 30;
    /* step 4: arbitration and autonomy (design sections
       6.3 and 6.4). The autonomy default is the design's
       decided one - responsive: he answers and joins when
       addressed, and does not start. The chatter numbers
       are the section 6.3 bounds with the design's "small"
       made concrete: twelve turns an hour is a short
       conversation, four turns an exchange is a greeting
       and an answer or two, and five quiet minutes follow
       a spent exchange. The turn timeout has no rule
       behind it yet (0 = off): worlds.rules is not served
       to Brains by any channel today (decision 53). */
    copy_str(v->cloneautonomy, (int)sizeof(v->cloneautonomy), "responsive");
    v->chatterbudgetperhour = 12;
    v->chattermaxexchange = 4;
    v->chattercooldownseconds = 300;
    v->turntimeoutseconds = 0;
    /* step 5: resident life (design v1 section 9.1,
       extended by design v2 section 12 item 9). The
       wake/sleep numbers are consolidated decision 19's
       open question - never decided - so the rhythm is
       configuration with a human day as the default: the
       wind-down opens at 22:30, the night runs 23:00 to
       07:00 (the droom's 03:00 window falls inside it,
       as section 4.5's sleeping-tier consolidation
       expects), and an empty world standing a quarter
       hour puts him to dozing. A drive raises its wish
       candidate at 70 of 100 (section 2.4 names the
       crossing, not the number). All of it runs only for
       a clone whose record says resident - section 9.1
       scopes the lifecycle to resident clones. */
    v->sleepstart = 1380;
    v->sleepminutes = 480;
    v->winddownminutes = 30;
    v->dozeafterseconds = 900;
    v->drivewishlevel = 70;

    /* config file: key=value lines, # starts a comment */
    if (path)
    {
        FILE *file = fopen(path, "r");
        if (file)
        {
            char line[1024];
            while (fgets(line, (int)sizeof(line), file))
            {
                char *hash = strchr(line, '#');
                if (hash) *hash = '\0';
                char *eq = strchr(line, '=');
                if (!eq) continue;
                *eq = '\0';
                char *key = line;
                char *value = eq + 1;
                while (*key == ' ' || *key == '\t') key++;
                char *end = key + strlen(key);
                while (end > key && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
                while (*value == ' ' || *value == '\t') value++;
                end = value + strlen(value);
                while (end > value && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) *--end = '\0';
                apply(v, key, value);
            }
            fclose(file);
        }
    }

    /* environment wins over the file */
    const char *keys[] = {"axonurl", "apikey", "userid", "replytext",
                          "cortexbaseurl", "cortexapikey", "llmmodel",
                          "persona", "cardfacts", "fallbacktext", "llmroute",
                          "apibaseurl", "graceline",
                          "memoryhost", "memoryport", "memoryuser",
                          "memorypassword", "memorykey", "embedmodel",
                          "recallcandidates", "recalltop",
                          "stagemaxturns", "stagemaxlines",
                          "weightvector", "weightemotion", "weightkeyword",
                          "weightimportance", "weightrecency",
                          "thinkmodel", "thinktickseconds", "thinkidleseconds",
                          "thinkbudgetperhour", "thinkmaxperconversation",
                          "thinkmaxtokens", "consolidationbudgetpernight",
                          "thinkdroomstart", "thinkdroomminutes",
                          "biographypath",
                          "cloneautonomy", "chatterbudgetperhour",
                          "chattermaxexchange", "chattercooldownseconds",
                          "turntimeoutseconds",
                          "sleepstart", "sleepminutes", "winddownminutes",
                          "dozeafterseconds", "drivewishlevel", NULL};
    for (int i = 0; keys[i]; i++) apply_env(v, keys[i]);

    return v;
}

void CONFIG_DESTROY(CONFIG *v)
{
    if (!v) return;
    free(v);
}
