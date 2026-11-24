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

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NP_REC_BYTES
#define NP_REC_BYTES   4                /* one player's input for one step, 1..251 bytes */
#endif
#ifndef NP_DELAY
#define NP_DELAY       2                /* steps between reading an input and playing it: hides the line's latency */
#endif
#ifndef NP_SUMS
#define NP_SUMS        1                /* 32-bit checksums of the game state compared every NP_SUM_EVERY steps */
#endif
#ifndef NP_SUM_EVERY
#define NP_SUM_EVERY   20
#endif
#ifndef NP_HALL_SECONDS
#define NP_HALL_SECONDS 180             /* time in the hall before np_connect gives up */
#endif
#define NP_MAXP        4                /* players at most */

/* np_connect calls idle(state) while it waits */
#define NP_ST_MODEM    0                /* starting the modem */
#define NP_ST_DIAL     1                /* calling: nl_dial blocks until it answers, up to 40 s */
#define NP_ST_HALL     2                /* waiting for players, see np_hall */

/* np_end: why np_step ended the game */
#define NP_END_LINE    1                /* the line is gone */
#define NP_END_LEFT    2                /* another console left */
#define NP_END_SILENT  3                /* no input from another console for 30 s */

extern int np_on;                       /* an online game is running */
extern int np_players, np_local;        /* players in the game; this console's player, 0..np_players-1 */
extern int np_step_n;                   /* the next step */
extern int np_desync;                   /* the first step whose checksums differed, -1: none */
extern int np_desync_which;             /* which checksums differed then (bit k: sums[k]) */
extern int np_sums_checked;             /* checksums compared so far */
extern int np_end;                      /* NP_END_*, 0 while the game goes on */
extern int np_bot;                      /* set to 1 before np_connect for a filler console (the relay's bots) */
extern unsigned long np_waited;         /* fields np_step spent waiting for the other consoles */
extern unsigned char np_hall[5];        /* in the hall: humans waiting, bots waiting, games running, consoles playing in
                                           them, seconds before the start (255: none planned) */

/* Starts the modem, dials `number`, says hello to the relay and waits in the hall until a game of `game_id` starts.
   The relay only puts consoles with the same game id, NP_DELAY and seats together: change the id whenever the game's
   logic or its record changes. `number` selects the relay on a DreamPi (see README.md); any number reaches the relay in
   Mednafen. idle(state) is called about once a field: draw your waiting screen there, return nonzero to cancel.
   Returns 1 when the game starts (np_players and np_local are set), 0 when there is no game, -1 when cancelled. */
int  np_connect(const char *number, const char *game_id, int min_players, int max_players, int (*idle)(int state));

/* One step. Sends this console's record (read now, played NP_DELAY steps later) with `fields`, the number of video fields
   this console's last step took, then waits for every player's record of step np_step_n. Returns the step's length in
   fields, the same on every console (player 0's), or 0 when the game must end (see np_end).
   The first call also stands for the first NP_DELAY steps, which play its record. */
int  np_step(const void *rec, int fields);

const unsigned char *np_rec(int player);    /* a player's record for the step np_step just returned */

int  np_sums_due(void);                 /* checksums are due after this step */
void np_sums(const unsigned long *sums); /* sends NP_SUMS checksums of the state after this step, compares the others' */

void np_stop(void);                     /* hangs up */

#ifdef __cplusplus
}
#endif

#endif
