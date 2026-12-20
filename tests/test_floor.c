/*
 * test_floor - unit tests for the v1 step-4 module
 * (floor): the floor table (speaking state and open
 * typed turns), the addressing judgement of design
 * section 6.1, and the decide gate of section 4.2 with
 * its section 6.3/6.4 rules for clone-to-clone chatter.
 *
 * The scenarios are the design's own: a group where the
 * clone answers the person who addressed him and stays
 * quiet through an exchange that is not his; a human
 * holding the floor making a reply wait, while a clone
 * holding it never blocks a human's answer; the
 * wind-down's shape preserved behind the gate (the
 * memory gate first, the graceful line only on the
 * generation route at a known zero balance); and the
 * chatter bounds - addressed by name, living room only,
 * the exchange bound closing into its cooldown, the
 * hourly budget as a hard cap, silence at the silent
 * autonomy level, and the first cut at a zero balance.
 *
 * Build and run (also done by tests/test_brains_step4.py):
 *   cc -std=c11 -Wall -Wextra -Isrc tests/test_floor.c \
 *      src/floor.c src/log.c src/commons.c src/linkedlist.c \
 *      -o /tmp/test_floor
 *   /tmp/test_floor
 *
 * Prints one PASS/FAIL line per check; exit code 0 only
 * when all pass.
 */

#include <stdio.h>
#include <string.h>

#include "floor.h"
#include "log.h"

static int passed = 0;
static int failed = 0;

static void check(const char *name, int ok, const char *detail)
{
  if(ok)
  {
    passed++;
    printf("PASS  %s\n", name);
  }
  else
  {
    failed++;
    printf("FAIL  %s  %s\n", name, detail ? detail : "");
  }
}

static int logcapture(char *msg)
{
  (void)msg;
  return 0;
}

/* The facts of a healthy moment: memory ready, speaking
   allowed, a positive known balance, the generation
   route live, and (for chatter) both clones together in
   the living room. Each check bends one fact. */
static FLOORFACTS goodfacts(void)
{
  FLOORFACTS facts;
  memset(&facts, 0, sizeof(facts));
  facts.canspeak = TRUE;
  facts.balanceknown = TRUE;
  facts.balance = 100;
  facts.cortexlive = TRUE;
  facts.sameroom = TRUE;
  facts.inlivingroom = TRUE;
  return facts;
}

static FLOOR *newfloor(void)
{
  FLOOR *f = FLOOR_CREATE("Kloon Karel", "responsive", 12, 4, 300, 0);
  FLOOR_SETSELF(f, 10, "Kloon Karel");
  FLOOR_NOTEJOIN(f, 2, "user", "Henk Human");
  FLOOR_NOTEJOIN(f, 3, "user", "Bep");
  FLOOR_NOTEJOIN(f, 5, "clone", "Kloon Sjaan");
  return f;
}

int main(void)
{
  LOG_CREATE(FALSE, FALSE, FALSE, logcapture);
  char detail[256];
  FLOOROUTCOME outcome;
  FLOORFACTS facts = goodfacts();

  /* ---- addressing (section 6.1) ---------------------- */
  {
    FLOOR *f = newfloor();
    check("addressing: his name in the text is for him",
          FLOOR_ADDRESSED(f, 2, TRUE, "Karel, vertel eens iets"), detail);
    check("addressing: a word of his name is enough (Karel finds Kloon Karel)",
          FLOOR_ADDRESSED(f, 2, TRUE, "Zeg Karel, hoe gaat het"), detail);
    check("addressing: a text naming Bep and not him is for Bep",
          !FLOOR_ADDRESSED(f, 2, TRUE, "Bep, wat vind jij ervan"), detail);
    check("addressing: no name, two known humans, no partner yet: not his",
          !FLOOR_ADDRESSED(f, 2, TRUE, "Wat een weer vandaag"), detail);
    FLOOR_NOTETURN(f, FLOORACT_REPLY, 2, TRUE, 100.0);
    check("addressing: no name, but the speaker is his partner: his",
          FLOOR_ADDRESSED(f, 2, TRUE, "En hoe was dat toen"), detail);
    check("addressing: no name from the other human while Henk is partner: not his",
          !FLOOR_ADDRESSED(f, 3, TRUE, "Vertel verder"), detail);
    check("addressing: a clone's text without his name is not an address",
          !FLOOR_ADDRESSED(f, 5, FALSE, "Het is mooi weer in de tuin"), detail);
    check("addressing: a clone's text with his name is an address",
          FLOOR_ADDRESSED(f, 5, FALSE, "Karel, de tuin doet het goed"), detail);
    check("addressing: a text naming Karel first and Sjaan second is for Karel",
          FLOOR_ADDRESSED(f, 2, TRUE, "Karel, stel Sjaan eens aan me voor"), detail);
    check("addressing: a question ABOUT Henk, ending on Karel's name, is for Karel",
          FLOOR_ADDRESSED(f, 3, TRUE, "Waar is Henk heen, Karel?"), detail);
    check("addressing: a question about Karel, ending on Bep's name, is for Bep",
          !FLOOR_ADDRESSED(f, 2, TRUE, "Waar is Karel heen, Bep?"), detail);
    FLOOR_DESTROY(f);
  }
  {
    /* the partner is a person, not a wire id: he leaves
       and rejoins under a new participant id, and the
       conversation is still with him */
    FLOOR *f = newfloor();
    FLOOR_NOTETURN(f, FLOORACT_REPLY, 2, TRUE, 100.0);
    FLOOR_NOTELEFT(f, 2);
    check("addressing: with the partner gone, Bep is the lone known human: hers",
          FLOOR_ADDRESSED(f, 3, TRUE, "Vertel verder"), detail);
    FLOOR_NOTEJOIN(f, 9, "user", "Henk Human");
    check("addressing: the partner rejoined under a new id: still his",
          FLOOR_ADDRESSED(f, 9, TRUE, "Vertel verder"), detail);
    FLOOR_DESTROY(f);
  }
  {
    /* mention order, from the other side: the same text
       in Sjaan's floor is not for her */
    FLOOR *f = FLOOR_CREATE("Kloon Sjaan", "responsive", 12, 4, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Sjaan");
    FLOOR_NOTEJOIN(f, 2, "user", "Henk Human");
    FLOOR_NOTEJOIN(f, 5, "clone", "Kloon Karel");
    check("addressing: a text naming Karel first is for Karel, not Sjaan",
          !FLOOR_ADDRESSED(f, 2, TRUE, "Karel, stel Sjaan eens aan me voor"), detail);
    check("addressing: a text naming Sjaan first is for Sjaan",
          FLOOR_ADDRESSED(f, 2, TRUE, "Sjaan, dit is Henk"), detail);
    FLOOR_DESTROY(f);
  }
  {
    FLOOR *f = FLOOR_CREATE("Kloon Karel", "responsive", 12, 4, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    FLOOR_NOTEJOIN(f, 2, "user", "Henk Human");
    check("addressing: one known human and no name: his (the two-person shape of steps 1-3)",
          FLOOR_ADDRESSED(f, 2, TRUE, "Vertel eens iets"), detail);
    FLOOR_DESTROY(f);
  }

  /* ---- the floor (section 6.3) ------------------------ */
  {
    FLOOR *f = newfloor();
    BOOL ishuman = FALSE;
    check("floor: free at the start", FLOOR_HOLDER(f, &ishuman) == 0, detail);
    FLOOR_TURNOPEN(f, 2, 100.0);
    check("floor: an open typed turn holds it",
          FLOOR_HOLDER(f, &ishuman) == 2 && ishuman, detail);
    int verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 3, TRUE,
                               "Karel, wat vind jij", &facts, 101.0, &outcome);
    check("decide: a reply waits while another human holds the floor",
          verdict == FLOOR_WAIT && strcmp(outcome.reason, "floor") == 0, detail);
    FLOOR_TURNCLOSE(f, 2);
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 3, TRUE,
                           "Karel, wat vind jij", &facts, 102.0, &outcome);
    check("decide: the same reply is allowed once the floor frees",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_SPEAKING(f, 2, TRUE, 103.0);
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 3, TRUE,
                           "Karel, wat vind jij", &facts, 104.0, &outcome);
    check("decide: a speaking human holds the floor the same way",
          verdict == FLOOR_WAIT, detail);
    FLOOR_SPEAKING(f, 2, FALSE, 105.0);
    FLOOR_SPEAKING(f, 5, TRUE, 106.0);
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 3, TRUE,
                           "Karel, wat vind jij", &facts, 107.0, &outcome);
    check("decide: a clone holding the floor never blocks a human's answer",
          verdict == FLOOR_ALLOW, detail);
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 5, FALSE,
                           "Sjaan, hoe is de tuin", &facts, 108.0, &outcome);
    check("decide: the floor holder's own text is judged on its merits (it is the target)",
          verdict == FLOOR_LISTEN || verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);
  }

  /* ---- the gate's gathered checks keep their order ---- */
  {
    FLOOR *f = newfloor();
    FLOORFACTS bent = goodfacts();
    bent.memoryblocked = TRUE;
    bent.balance = 0;
    int verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                               "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: the memory gate is judged before the balance (step 3's order)",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "memory") == 0, detail);
    bent = goodfacts();
    bent.canspeak = FALSE;
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                           "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: canspeak false is a settled skip",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "canspeak") == 0, detail);
    bent = goodfacts();
    bent.balance = 0;
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                           "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: zero balance on the generation route grants the one graceful line",
          verdict == FLOOR_GRACE && outcome.route == FLOORROUTE_LLM, detail);
    bent.gracesent = TRUE;
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                           "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: after the graceful line, zero balance is a quiet skip",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "balance") == 0, detail);
    bent = goodfacts();
    bent.balance = 0;
    bent.cortexlive = FALSE;
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                           "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: the canned route is not gated by the balance (step 2's shape)",
          verdict == FLOOR_ALLOW && outcome.route == FLOORROUTE_CANNED, detail);
    bent.usefallback = TRUE;
    verdict = FLOOR_DECIDE(f, FLOORACT_REPLY, 2, TRUE,
                           "Karel, vertel", &bent, 100.0, &outcome);
    check("gate: the fallback route is classified, not gated, either",
          verdict == FLOOR_ALLOW && outcome.route == FLOORROUTE_FALLBACK, detail);
    FLOOR_DESTROY(f);
  }

  /* ---- chatter (section 6.3) -------------------------- */
  {
    FLOOR *f = newfloor();
    int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                               "Karel, de tuin doet het goed", &facts, 100.0,
                               &outcome);
    check("chatter: an addressed text in the living room is allowed",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_NOTETURN(f, FLOORACT_CHATTER, 5, FALSE, 100.0);
    check("chatter: the sent turn charges budget and exchange (1 + 1)",
          FLOOR_CHATTERTURNS(f, 100.0) == 1 && FLOOR_EXCHANGETURNS(f) == 2,
          detail);
    verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                           "Het is er rustig", &facts, 101.0, &outcome);
    check("chatter: a clone text without his name is listened to, never answered",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "notaddressed") == 0,
          detail);
    FLOORFACTS bent = goodfacts();
    bent.inlivingroom = FALSE;
    verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                           "Karel, kom eens", &bent, 102.0, &outcome);
    check("chatter: outside the living room there is no chatter",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "room") == 0, detail);
    bent = goodfacts();
    bent.sameroom = FALSE;
    verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                           "Karel, kom eens", &bent, 102.0, &outcome);
    check("chatter: different rooms do not chatter",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "room") == 0, detail);
    bent = goodfacts();
    bent.balance = 0;
    verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                           "Karel, kom eens", &bent, 103.0, &outcome);
    check("chatter: a zero balance cuts chatter first (no graceful line to a clone)",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "balance") == 0, detail);
    FLOOR_DESTROY(f);
  }
  {
    FLOOR *f = FLOOR_CREATE("Kloon Karel", "silent", 12, 4, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    FLOOR_NOTEJOIN(f, 5, "clone", "Kloon Sjaan");
    int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                               "Karel, de tuin doet het goed", &facts, 100.0,
                               &outcome);
    check("chatter: the silent autonomy level hears a clone and does not answer",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "autonomy") == 0,
          detail);
    FLOOR_DESTROY(f);
  }
  {
    /* The exchange bound: bound 4 - the received text
       counts, the sent answer counts; the fifth turn of
       the exchange meets the bound and the cooldown. */
    FLOOR *f = newfloor();
    double now = 200.0;
    int allowed = 0;
    for(int i = 0; i < 10; i++)
    {
      int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                                 "Karel, vertel verder", &facts, now + i,
                                 &outcome);
      if(verdict != FLOOR_ALLOW)
      {
        break;
      }
      allowed++;
      FLOOR_NOTETURN(f, FLOORACT_CHATTER, 5, FALSE, now + i);
    }
    check("chatter: the exchange bound stops the exchange (2 answers at bound 4)",
          allowed == 2 && FLOOR_EXCHANGETURNS(f) == 0, detail);
    int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                               "Karel, vertel verder", &facts, now + 20,
                               &outcome);
    check("chatter: after the bound, the cooldown answers the next text",
          verdict == FLOOR_LISTEN && strcmp(outcome.reason, "cooldown") == 0,
          detail);
    verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                           "Karel, vertel verder", &facts, now + 400,
                           &outcome);
    check("chatter: after the cooldown a new exchange may seed",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);
  }
  {
    /* The hourly budget as a hard cap: budget 3, a wide
       exchange bound - the third charged turn spends it. */
    FLOOR *f = FLOOR_CREATE("Kloon Karel", "responsive", 3, 100, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    FLOOR_NOTEJOIN(f, 5, "clone", "Kloon Sjaan");
    double now = 300.0;
    int allowed = 0;
    for(int i = 0; i < 10; i++)
    {
      int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                                 "Karel, vertel verder", &facts, now + i,
                                 &outcome);
      if(verdict != FLOOR_ALLOW)
      {
        break;
      }
      allowed++;
      FLOOR_NOTETURN(f, FLOORACT_CHATTER, 5, FALSE, now + i);
    }
    check("chatter: the hourly budget is a hard cap (3 answers at budget 3)",
          allowed == 3 && strcmp(outcome.reason, "budget") == 0, detail);
    int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                               "Karel, vertel verder", &facts, now + 3700,
                               &outcome);
    check("chatter: a new hour opens a new budget window",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);
  }
  {
    /* A human's reply closes the open exchange without a
       cooldown: interrupted, not exhausted. */
    FLOOR *f = newfloor();
    FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                 "Karel, de tuin doet het goed", &facts, 100.0, &outcome);
    FLOOR_NOTETURN(f, FLOORACT_CHATTER, 5, FALSE, 100.0);
    FLOOR_NOTETURN(f, FLOORACT_REPLY, 2, TRUE, 101.0);
    check("chatter: a visitor's answer closes the open exchange",
          FLOOR_EXCHANGETURNS(f) == 0, detail);
    int verdict = FLOOR_DECIDE(f, FLOORACT_CHATTER, 5, FALSE,
                               "Karel, en verder", &facts, 102.0, &outcome);
    check("chatter: and a later text seeds a fresh exchange at once",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);
  }

  /* ---- the turn timeout (section 6.1's world rule) ---- */
  {
    FLOOR *f = FLOOR_CREATE("Kloon Karel", "responsive", 12, 4, 300, 30);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    FLOOR_NOTEJOIN(f, 2, "user", "Henk Human");
    FLOOR_TURNOPEN(f, 2, 100.0);
    FLOOR_TICK(f, 120.0);
    BOOL ishuman = FALSE;
    check("timeout: a turn inside the timeout still holds the floor",
          FLOOR_HOLDER(f, &ishuman) == 2, detail);
    FLOOR_TICK(f, 131.0);
    check("timeout: a turn held past the timeout frees the floor",
          FLOOR_HOLDER(f, &ishuman) == 0, detail);
    FLOOR_DESTROY(f);
  }

  /* ---- step 5: the proposal act (the morning drift) ---- */
  {
    FLOOROUTCOME outcome;
    FLOORFACTS facts = goodfacts();
    FLOOR *f = FLOOR_CREATE("Kloon Karel", "social", 12, 4, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    int verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                               &facts, 100.0, &outcome);
    check("proposal: the social level may initiate (the morning drift)",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);

    f = FLOOR_CREATE("Kloon Karel", "resident", 12, 4, 300, 0);
    FLOOR_SETSELF(f, 10, "Kloon Karel");
    verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                           &facts, 100.0, &outcome);
    check("proposal: the resident level may initiate too",
          verdict == FLOOR_ALLOW, detail);
    FLOOR_DESTROY(f);

    f = newfloor(); /* responsive */
    verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                           &facts, 100.0, &outcome);
    check("proposal: responsive does not initiate",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "autonomy") == 0,
          detail);
    /* The wind-down borrows the level: silent initiates
       nothing, and the wake gives the word back. */
    FLOOR_SETAUTONOMY(f, "silent");
    verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                           &facts, 100.0, &outcome);
    check("proposal: silent (the wind-down) initiates nothing",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "autonomy") == 0,
          detail);
    FLOOR_SETAUTONOMY(f, "social");
    verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                           &facts, 100.0, &outcome);
    check("proposal: the wake restores the configured level",
          verdict == FLOOR_ALLOW, detail);
    /* A known zero balance rests, on any route. */
    facts.balance = 0;
    verdict = FLOOR_DECIDE(f, FLOORACT_PROPOSAL, 0, FALSE, NULL,
                           &facts, 100.0, &outcome);
    check("proposal: a known zero balance rests",
          verdict == FLOOR_SKIP && strcmp(outcome.reason, "balance") == 0,
          detail);
    FLOOR_DESTROY(f);
  }

  /* ---- step 5: the name test (the dozing tier's door) ---- */
  {
    FLOOR *f = newfloor();
    check("name: his name spoken at the start is a mention",
          FLOOR_NAMEMENTIONED(f, "Karel, ben je daar?"), detail);
    check("name: his name inside a sentence is about him, not to him - "
          "but the mention test still hears the name",
          FLOOR_NAMEMENTIONED(f, "Ik zag Karel gisteren in de tuin"), detail);
    check("name: no name, no mention",
          !FLOOR_NAMEMENTIONED(f, "Is er iemand wakker?"), detail);
    FLOOR_DESTROY(f);
  }

  printf("%d passed, %d failed\n", passed, failed);
  return failed == 0 ? 0 : 1;
}
