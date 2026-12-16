#pragma once

#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <libwebsockets.h>

#include "config.h"
#include "commons.h"
#include "linkedlist.h"
#include "log.h"
#include "buspackage.h"

/*
 * axonclient - Brains' WebSocket client to Axon.
 *
 * One connection for the one clone of this process. Brains is
 * outbound-only: this client connects to Axon, sends the hello
 * package as its first package, and exchanges buspackages.
 * Everything runs on the caller's thread: AXONCLIENT_TICK
 * services the libwebsockets context, and the callbacks below
 * fire from inside it, so the brain needs no locks.
 *
 * The callbacks receive the owner pointer given at create:
 *   onestablished - transport is up; send the hello now
 *   onpackage     - one complete, validated buspackage arrived
 *   ondisconnect  - the connection closed or failed (once)
 */

typedef struct {
    struct lws_context *context;
    struct lws *wsi;
    lws_sorted_usec_list_t sul; /* wake-up cadence, see axonclient.c */
    void *owner;
    void (*onpackage)(void *owner, BUSPACKAGE *bp);
    void (*onestablished)(void *owner);
    void (*ondisconnect)(void *owner);
    BOOL connected;
    BOOL disconnectreported;
    uint8_t recvbuffer[sizeof(BUSPACKAGE)];
    int recvbytes;
    void *outhead; /* file-local out-queue nodes (axonclient.c) */
    void *outtail;
} AXONCLIENT;

/* Connect to an Axon endpoint URL (ws://host[:port][/path] or
   wss://...). The connection completes inside AXONCLIENT_TICK;
   watch the callbacks. Returns NULL on a bad URL or when the
   libwebsockets context cannot be created. */
AXONCLIENT *AXONCLIENT_CREATE(const char *url, void *owner,
    void (*onpackage)(void *owner, BUSPACKAGE *bp),
    void (*onestablished)(void *owner),
    void (*ondisconnect)(void *owner));
void AXONCLIENT_DESTROY(AXONCLIENT *v);

/* Service the connection for up to timeoutms milliseconds;
   callbacks fire from inside this call. */
void AXONCLIENT_TICK(AXONCLIENT *v, int timeoutms);

/* Queue one package for sending (copied). Sent in order from
   the writable callback. */
BOOL AXONCLIENT_SEND(AXONCLIENT *v, BUSPACKAGE *bp);

/* TRUE while transport is up and TRUE once every queued
   package has been written out (used to flush the bye). */
BOOL AXONCLIENT_CONNECTED(AXONCLIENT *v);
BOOL AXONCLIENT_FLUSHED(AXONCLIENT *v);
