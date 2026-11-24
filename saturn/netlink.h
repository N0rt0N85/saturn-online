#ifndef SATURN_NETLINK_H
#define SATURN_NETLINK_H

/*
 * netlink.h: the Sega NetLink modem as a byte pipe. Power, serial port, Hayes AT commands, dialing, then bytes both ways.
 * Needs no SDK and no C library: SGL, Jo Engine, SRL and Yaul games can all use it as it is.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* The clock of this kit: video fields since boot (60 a second in NTSC, 50 in PAL). Call nl_vblank() once per field from
   your V-blank interrupt, for example jo_core_add_vblank_callback(nl_vblank) with Jo Engine (see README.md). */
extern volatile unsigned long nl_fields;
void nl_vblank(void);

int  nl_open(void);                     /* powers the modem on and sets it up: 1 = it answers, 0 = no NetLink */
int  nl_dial(const char *number);       /* 1 = connected (CONNECT within 40 s), 0 = no answer, busy or no line */
int  nl_connected(void);                /* 1 while the line is up */
int  nl_send(const void *data, int n);  /* queues n bytes for the line; returns how many were queued */
int  nl_recv(void *data, int max);      /* copies what arrived, at most max bytes; never waits */
void nl_close(void);                    /* hangs up and powers the modem off */

extern int nl_baud;                     /* 28800, or 14400 (a Japanese NetLink), once nl_open succeeded */
extern int nl_bytes_in;                 /* bytes received since nl_dial */
extern int nl_lost;                     /* bytes lost: the serial port overflowed, or nl_recv was not called for too long */

#ifdef __cplusplus
}
#endif

#endif
