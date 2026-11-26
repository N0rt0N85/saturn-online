#ifndef SATURN_NETPLAY_H
#define SATURN_NETPLAY_H

/*
 * netplay.h: online lockstep over the NetLink (netlink.c) and the saturn-online relay. Game-agnostic: each step, every
 * console sends one opaque record of NP_REC_BYTES (its player's input) and plays every player's record of that step.
 * Needs no SDK and no C library.
 *
 * The settings below must be the same in every file and on every console of a game: change them with -D for the whole
 * build, then change the game id too.
 */

#include "netlink.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NP_VERSION     10100            /* this kit, major * 10000 + minor * 100 + patch: 1.1.0 */

#ifndef NP_REC_BYTES
#define NP_REC_BYTES   4                /* one player's input for one step, 1..251 bytes */
#endif
#ifndef NP_DELAY
#define NP_DELAY       0                /* np_delay's default: 0, the relay chooses */
#endif
#ifndef NP_DELAY_MAX
#define NP_DELAY_MAX   15               /* the delay at most (memory: NP_MAXP x 32 records; 7: x 16, 31: x 64) */
#endif
#ifndef NP_STEP_MS
#define NP_STEP_MS     17               /* np_step_ms's default: 60 steps a second */
#endif
#ifndef NP_SUMS
#define NP_SUMS        1                /* 32-bit checksums of the game state compared every NP_SUM_EVERY steps */
#endif
#ifndef NP_SUM_EVERY
#define NP_SUM_EVERY   20
#endif
#ifndef NP_HELLO_WAIT
#define NP_HELLO_WAIT  60               /* np_hello_wait's default, in fields: 1 s */
#endif
#ifndef NP_HALL_SECONDS
#define NP_HALL_SECONDS 180             /* time in the hall before np_connect gives up */
#endif
#ifndef NP_SILENT_SECONDS
#define NP_SILENT_SECONDS 30            /* time without news from a console before np_step ends the game */
#endif
#ifndef NP_MAXP
#define NP_MAXP        4                /* players at most, 2..16 (the line's speed: see README.md) */
#endif

/* np_connect calls idle(state) about once a field while it waits */
#define NP_ST_MODEM    0                /* starting the modem, a second or more */
#define NP_ST_DIAL     1                /* calling, up to 40 s, then np_hello_wait */
#define NP_ST_HALL     2                /* waiting for players, see np_hall */

/* np_fail: why np_connect returned 0 */
#define NP_FAIL_NETLINK  NL_ERR_NO_NETLINK   /* no NetLink in the cartridge slot */
#define NP_FAIL_MODEM    NL_ERR_NO_MODEM     /* its modem does not answer */
#define NP_FAIL_DIALTONE NL_ERR_NO_DIALTONE  /* no phone line */
#define NP_FAIL_BUSY     NL_ERR_BUSY
#define NP_FAIL_ANSWER   NL_ERR_NO_ANSWER    /* nobody answered the call */
#define NP_FAIL_RELAY    NL_ERR_RELAY        /* the call was answered, then closed before a game: the relay refused it,
                                                the DreamPi or the PC bridge could not reach it; with the link cable, the
                                                other console plays another game or other settings */
#define NP_FAIL_HALL     8                   /* no game within NP_HALL_SECONDS */
#define NP_FAIL_LOST     9                   /* bytes were lost on the line */

/* np_end: why np_step (or np_share) ended the game */
#define NP_END_LINE    1                /* the line is gone */
#define NP_END_LEFT    2                /* another console left (np_play_on 0): at the first step it did not send, the
                                           same on every console. Or player 0 left before np_share */
#define NP_END_SILENT  3                /* no news from another console for NP_SILENT_SECONDS */
#define NP_END_LOST    4                /* bytes were lost or garbled: the consoles can no longer agree */
#define NP_END_QUIT    5                /* np_waiting returned nonzero */

/* set these before np_connect */
extern int np_delay;                    /* steps between reading an input and playing it. 0 (the default): the relay
                                           times each console's line in the hall and chooses the smallest delay that
                                           does not make the consoles wait, up to NP_DELAY_MAX (on the cable, player 0
                                           times it). 1..NP_DELAY_MAX: that delay, and only consoles asking for the same
                                           one meet. The game's delay is np_game_delay */
extern int np_step_ms;                  /* ms of one step, for the relay's choice: 17 at 60 steps a second, 33 at 30 */
extern int np_play_on;                  /* 0: a console that leaves ends the game. 1: the game goes on without it, see
                                           np_present */
extern int np_bot;                      /* 1: a filler console (the relay's bots) */
extern int np_hello_wait;               /* fields between the answer to the call and the hello: a DreamPi throws away
                                           what the console sends in about its first 0.25 s (PROTOCOL.md). 0: at once */
extern int (*np_waiting)(int fields);   /* if set, called about once a field while np_step or np_share waits for
                                           another console, with the fields waited so far: draw a waiting sign there,
                                           return nonzero to quit (np_end = NP_END_QUIT) */

extern int np_on;                       /* an online game is running */
extern int np_game_delay;               /* its delay, once np_connect returned 1 */
extern int np_players, np_local;        /* players in the game; this console's player, 0..np_players-1 */
extern int np_step_n;                   /* the next step */
extern int np_desync;                   /* the first step whose checksums differed, -1: none */
extern int np_desync_which;             /* which checksums differed then (bit k: sums[k]) */
extern int np_sums_checked;             /* checksums compared so far */
extern int np_end;                      /* NP_END_*, 0 while the game goes on */
extern int np_fail;                     /* NP_FAIL_*, when np_connect returned 0 */
extern unsigned long np_waited;         /* fields np_step spent waiting for the other consoles */
extern unsigned char np_hall[5];        /* in the hall: humans waiting, bots waiting, games running, consoles playing in
                                           them, seconds before the start (255: none planned) */

/* Starts the modem, dials `number`, says hello to the relay (np_hello_wait after the answer) and waits in the hall until a
   game of `game_id` starts.
   The relay only puts consoles with the same game id, delay and seats together: change the id whenever the game's
   logic or its record changes. `number` selects the relay on a DreamPi (see README.md); any number reaches the relay in
   Mednafen. idle(state) is called about once a field: draw your waiting screen there (it may wait for the next frame),
   return nonzero to cancel.
   Returns 1 when the game starts (np_players and np_local are set), 0 when there is no game (np_fail says why), -1 when
   cancelled. */
int  np_connect(const char *number, const char *game_id, int min_players, int max_players, int (*idle)(int state));

/* Optional, right after np_connect and before the first np_step: player 0 sends n bytes (254 at most: the track, the
   seed, the options), every other console waits for them and gets them in data. Returns 1, or 0 when the game must
   end (np_end). */
int  np_share(void *data, int n);

/* One step. Sends this console's record (read now, played np_delay steps later) with `fields`, the number of video fields
   this console's last step took, then waits for every player's record of step np_step_n. Returns the step's length in
   fields, 1..10, the same on every console, or 0 when the game must end (see np_end). A game with a fixed step can pass
   1 and ignore what it returns.
   Steps 0 to np_delay all play the record of the first call: nobody read an input np_delay steps before step 0. */
int  np_step(const void *rec, int fields);

const unsigned char *np_rec(int player);    /* a player's record for the step np_step just returned (zeros when it is
                                               not present) */
const unsigned char *np_ahead(int k);   /* this console's own record for k steps after the one np_step just returned,
                                           k = 1..np_game_delay: already sent, so every console will play it. Draw the
                                           local player's view from them and it turns at once, with nothing guessed:
                                           the delay stays in the game's state, not on the screen (README.md) */
int  np_present(int player);            /* 1: the player's record of this step is real. 0 (np_play_on): it left before
                                           this step, on every console at the same step: play it as you like (a bot) */

int  np_sums_due(void);                 /* checksums are due after this step */
void np_sums(const unsigned long *sums); /* sends NP_SUMS checksums of the state after this step, compares the others' */

void np_stop(void);                     /* hangs up */

#ifdef __cplusplus
}
#endif

#endif
