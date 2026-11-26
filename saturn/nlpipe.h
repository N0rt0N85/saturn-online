#ifndef SATURN_NLPIPE_H
#define SATURN_NLPIPE_H

/*
 * nlpipe.h: what the links without a modem share, over a plain byte pipe (nlserial.c, nlusb.c, and pc/netlink_pc.c on a
 * PC): the call to a PC bridge (bridge/), and the link cable's game of two, where each console plays the relay's part.
 * A game does not include it.
 */

#include "netlink.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nl_pipe
{
    int  (*get)(void);                          /* a byte that came, -1 none: never waits */
    void (*put)(const unsigned char *d, int n); /* bytes for the other end, in order */
    void (*drain)(int fields);                  /* waits, at most that many fields, until what put queued has left */
    unsigned long seed;                         /* the cable: a number that differs between the two consoles */

    /* nlpipe.c's */
    int cable, closed, at, type, left;
    int me, peer, started, peer_gone;           /* the cable: player numbers; the game started (both hellos alike); the
                                                   other console hung up */
    unsigned char hello[24], their[24];         /* the cable: the hellos ('B' payloads), [0] = their length + 1 */
    int timing;                                 /* the cable, the delay to choose: 1 player 0 times the line, 2 player 1
                                                   waits for its choice */
    int pn, got, worst, dmax, step;             /* its pings: sent, answered, the longest round trip (fields) */
    unsigned long t0, pinged, sent_at[8];
    unsigned char raw[260];                     /* the cable: a frame from the other console, until whole */
    int raw_n;
    unsigned char out[600];                     /* the cable: what nl_recv gives, as from a relay */
    int out_n;
} nl_pipe;

int  nlp_pc_call(nl_pipe *p);                   /* the PC bridge: 1 the relay joined. 0: nl_error says why */
int  nlp_cable_call(nl_pipe *p);                /* the other Saturn: 1 found. 0: nl_error says why */
int  nlp_recv(nl_pipe *p, void *data, int max);
int  nlp_send(nl_pipe *p, const void *data, int n);
int  nlp_connected(nl_pipe *p);
void nlp_hangup(nl_pipe *p);                    /* the line's end: the other side learns it */

#ifdef __cplusplus
}
#endif

#endif
