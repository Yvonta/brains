#pragma once

/*
 * config - runtime configuration for Brains.
 *
 * Loaded the same way as the Yvonta API's and Axon's config
 * (shared mechanism, decided 2026-12-15): built-in defaults
 * first, then a simple key=value file (see brains.conf.example),
 * then overridden by environment variables of the same name in
 * capitals with a BRAINS_ prefix (BRAINS_AXONURL,
 * BRAINS_APIKEY, ...). The config file path comes from the
 * --config argument, with a BRAINS_CONFIG environment fallback
 * and a plain brains.conf in the working directory as the
 * default (handled in main.c).
 *
 * This file holds the clone's credentials: the maintainer
 * Api-Token (apikey), this clone's own userid login token,
 * and (step 3) the memory database password and the memory
 * encryption key. Keep the filled-in file at 0600
 * permissions; the values are never logged.
 */

typedef struct {
    char axonurl[512];      /* Axon WebSocket endpoint, ws:// or wss:// */
    char apikey[512];       /* maintainer Api-Token, sent in the hello package */
    char userid[512];       /* this clone's userid login token, sent in the hello package */
    char replytext[512];    /* step 1: the canned reply sentence (LLM route off) */
    char cortexbaseurl[512];/* step 2: Cortex base URL; empty = LLM off, canned replies */
    char cortexapikey[512]; /* step 2: key for Cortex, sent as the API-Key header */
    char llmmodel[128];     /* step 2: Ollama model name on Cortex */
    char persona[1024];     /* step 2: free-text system persona for the clone */
    char cardfacts[1024];   /* section 5A: the identity card's anchor facts, served in the prompt under the persona; empty = no facts line */
    char fallbacktext[512]; /* step 2: one sentence spoken when the LLM route fails */
    char llmroute[64];      /* step 2: which LLM route; only "cortex" is built */
    char apibaseurl[512];   /* step 3: Yvonta API base URL (clone fetch, balance, usage reports) */
    char graceline[512];    /* step 3: the one line spoken when the credits run out */
    char memoryhost[256];   /* step 3: host of the clone's own memory MariaDB */
    int memoryport;         /* step 3: port of the memory MariaDB */
    char memoryuser[128];   /* step 3: database user for the memory database */
    char memorypassword[256]; /* step 3: that user's password; never logged */
    char memorykey[128];    /* step 3: the memory encryption key, 64 hex chars; never logged */
    char embedmodel[128];   /* v2 layer 3: the embedding model on Cortex (design v2 section 5.2) */
    int recallcandidates;   /* v2 layer 3: the bounded candidate set of hybrid retrieval (section 5.3) */
    int recalltop;          /* v2 layer 3: how many recalled memories enter the prompt (section 4.4) */
    int stagemaxturns;      /* section 5A: how many of the last history turns the conversation prompt may hold */
    int stagemaxlines;      /* section 5A: how many lines of the self block may stand on the stage */
    int weightvector;       /* v2 layer 3: the hybrid score's weights, integer percents (section 5.3) */
    int weightemotion;
    int weightkeyword;
    int weightimportance;
    int weightrecency;
    char thinkmodel[128];   /* v2 layer 4: the model that thinks; empty = the llmmodel (decision 6) */
    int thinktickseconds;   /* v2 layer 4: the think loop's tick (design v2 section 2.6) */
    int thinkidleseconds;   /* v2 layer 4: at most one idle thought per this many seconds (decision 2's timescale) */
    int thinkbudgetperhour; /* v2 layer 4: hard cap on idle-thinking LLM tokens per hour (section 9.2) */
    int thinkmaxperconversation; /* v2 layer 4: cap on think LLM tokens per conversation (section 9.2) */
    int thinkmaxtokens;     /* v2 layer 4: per-thought output cap (section 9.2) */
    int consolidationbudgetpernight; /* v2 layer 4: the nightly cap - the droom's budget in this layer (section 9.2) */
    int thinkdroomstart;    /* v2 layer 4: the droom window opens this many minutes after midnight, local */
    int thinkdroomminutes;  /* v2 layer 4: and stays open this many minutes */
    char biographypath[512];/* v2 layer 8: directory a biography export document is written to when the clone himself writes one out (decision 12); empty = exports are kept in the sources store only */
    char cloneautonomy[32]; /* step 4: the autonomy level of design section 6.4 (responsive / social / silent) - a world rule (worlds.rules cloneautonomy) that no channel carries to Brains yet (decision 53), so the rules snapshot is filled from this key until one does */
    int chatterbudgetperhour; /* step 4: hard cap on clone-to-clone chatter turns per hour (design section 6.3's small hourly budget) */
    int chattermaxexchange;   /* step 4: the exchange bound - at most this many turns with one clone, then the cooldown (section 6.3) */
    int chattercooldownseconds; /* step 4: the cooldown after an exchange or the budget is spent (section 6.3) */
    int turntimeoutseconds;   /* step 4: the world-rule turn timeout of section 6.1; 0 = no rule served, no timeout */
    int sleepstart;         /* step 5: the resident night opens this many minutes after midnight, local (the wake/sleep numbers are decision 19's open question - config until decided) */
    int sleepminutes;       /* step 5: the night's length; the droom window is expected to fall inside it */
    int winddownminutes;    /* step 5: the evening wind-down before the night (return home, autonomy silent) */
    int dozeafterseconds;   /* step 5: an empty world standing this long puts a resident clone to dozing */
    int drivewishlevel;     /* step 5: a drive at or over this level raises a wish candidate (design v2 section 2.4) */
} CONFIG;

/* Reads the file at path (may be NULL or missing), then the
 * environment, on top of the built-in defaults. Always returns
 * a config. */
CONFIG *CONFIG_CREATE(const char *path);
void CONFIG_DESTROY(CONFIG *v);
