#pragma once

#include "commons.h"
#include "memory.h"
#include "cortex.h"
#include "metering.h"

/* v2 layer 8 (design v2 sections 4.6, 4.7 and 8, section
   12 item 8): the timeline and the biography.
 *
 * The timeline itself lives in the memory store (the
 * spine entries are written with the experiences they
 * index, and read back through MEMORY_TIMELINELOAD);
 * this module is the biography: the import that makes a
 * clone from a written life, and the export that only
 * the clone himself can give.
 *
 * Import is an operator action at creation time - the
 * binary's --import-biography mode - because importing
 * is how a clone is made. It follows section 4.7 step by
 * step: the source text is stored whole and encrypted in
 * `sources` before any parsing; a parse pass (the think
 * model, in a strict line format the code validates
 * mechanically) yields candidate experiences, facts,
 * person models and gaps, all lifeowner=original with
 * source=biography and the parsed certainty; contradictions
 * are kept as flagged alternatives, never merged; person
 * models are seeded with the inherited standing and the
 * decision-13 starting chapter on the clone side; the
 * self-narrative's first volume is filled from the
 * imported life; and the activation entry opens the
 * clone's own life. A re-import is versioned and
 * deduplicated by content fingerprint.
 *
 * Export is the clone's alone (decision 12, DECIDED):
 * there is no API endpoint, no Axon message type and no
 * operator command for it. The only caller of
 * BIOGRAPHY_EXPORT is the think loop's review step,
 * executing a wish the clone himself formed and his own
 * review accepted. The document is kept encrypted in
 * `sources` and, when the biographypath config names a
 * directory, also written there as a readable file.
 *
 * Nothing here logs biography text: counts, ids, dates
 * and tallies only. */
typedef struct BIOGRAPHY BIOGRAPHY;

/* The import's tally, existence signals only. deferred
   is TRUE when the source was stored but the parse could
   not run (no model configured, or the call failed):
   the import is then honestly incomplete - no records,
   no activation - and a later re-import completes it. */
typedef struct {
    long long sourceid;
    int version;
    int events;
    int facts;
    int persons;
    int gaps;
    int duplicates;
    int contradictions;
    BOOL activated;
    BOOL parsed;
    BOOL deferred;
} BIOGRAPHYIMPORTRESULT;

BIOGRAPHY *BIOGRAPHY_CREATE(MEMORY *memory, CORTEX *cortex,
                            METERING *metering, const char *llmroute,
                            const char *exportpath, const char *clonename);
void BIOGRAPHY_DESTROY(BIOGRAPHY *v);

/* Import a biography text under a title (the file name,
   for the operator mode). 0 when the source was stored
   (parsed or explicitly deferred), -1 on a hard failure
   (nothing stored, or the memory unusable). */
int BIOGRAPHY_IMPORT(BIOGRAPHY *v, const char *text, const char *title,
                     BIOGRAPHYIMPORTRESULT *result);

/* Read a biography file and import it; the title is the
   file's base name. */
int BIOGRAPHY_IMPORTFILE(BIOGRAPHY *v, const char *path,
                         BIOGRAPHYIMPORTRESULT *result);

/* Write one export of the given form - "clone",
   "original", "combined", or "source" (the newest
   imported source document verbatim, section 4.7's
   separately exportable document) - and keep it in the
   sources store. Returns the export's sources id, 0 on
   failure. Only the clone's own decision path calls
   this (see the header note). */
long long BIOGRAPHY_EXPORT(BIOGRAPHY *v, const char *form);
