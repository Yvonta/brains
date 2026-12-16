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
 * Api-Token (apikey) and this clone's own userid login token.
 * Keep the filled-in file at 0600 permissions; the values are
 * never logged.
 */

typedef struct {
    char axonurl[512];   /* Axon WebSocket endpoint, ws:// or wss:// */
    char apikey[512];    /* maintainer Api-Token, sent in the hello package */
    char userid[512];    /* this clone's userid login token, sent in the hello package */
    char replytext[512]; /* step 1: the canned reply sentence (no AI yet) */
} CONFIG;

/* Reads the file at path (may be NULL or missing), then the
 * environment, on top of the built-in defaults. Always returns
 * a config. */
CONFIG *CONFIG_CREATE(const char *path);
void CONFIG_DESTROY(CONFIG *v);
