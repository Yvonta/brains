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
    const char *keys[] = {"axonurl", "apikey", "userid", "replytext", NULL};
    for (int i = 0; keys[i]; i++) apply_env(v, keys[i]);

    return v;
}

void CONFIG_DESTROY(CONFIG *v)
{
    if (!v) return;
    free(v);
}
