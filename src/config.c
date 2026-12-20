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
                          "persona", "fallbacktext", "llmroute",
                          "apibaseurl", "graceline",
                          "memoryhost", "memoryport", "memoryuser",
                          "memorypassword", "memorykey", NULL};
    for (int i = 0; keys[i]; i++) apply_env(v, keys[i]);

    return v;
}

void CONFIG_DESTROY(CONFIG *v)
{
    if (!v) return;
    free(v);
}
