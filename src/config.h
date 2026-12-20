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
    char fallbacktext[512]; /* step 2: one sentence spoken when the LLM route fails */
    char llmroute[64];      /* step 2: which LLM route; only "cortex" is built */
    char apibaseurl[512];   /* step 3: Yvonta API base URL (clone fetch, balance, usage reports) */
    char graceline[512];    /* step 3: the one line spoken when the credits run out */
    char memoryhost[256];   /* step 3: host of the clone's own memory MariaDB */
    int memoryport;         /* step 3: port of the memory MariaDB */
    char memoryuser[128];   /* step 3: database user for the memory database */
    char memorypassword[256]; /* step 3: that user's password; never logged */
    char memorykey[128];    /* step 3: the memory encryption key, 64 hex chars; never logged */
} CONFIG;

/* Reads the file at path (may be NULL or missing), then the
 * environment, on top of the built-in defaults. Always returns
 * a config. */
CONFIG *CONFIG_CREATE(const char *path);
void CONFIG_DESTROY(CONFIG *v);
