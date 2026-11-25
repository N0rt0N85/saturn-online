#ifndef SATURN_NETLINK_H
#define SATURN_NETLINK_H

/*
 * netlink.h: the line under netplay.c, a byte pipe. By default the Sega NetLink modem (netlink.c): power, serial port,
 * Hayes AT commands, dialing, then bytes both ways. Other links (nl_use): antime's USB dev cartridge, the rear serial port
 * to a PC, or the link cable to another Saturn. Needs no SDK and no C library: SGL, Jo Engine, SRL and Yaul games can all
 * use it as it is.
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NL_RX_BYTES
#define NL_RX_BYTES 2048                /* bytes received and not yet read, at most (a power of two) */
#endif
#ifndef NL_TX_BYTES
#define NL_TX_BYTES 1024                /* bytes queued for the line, at most (a power of two) */
#endif

/* The clock of this kit: video fields since boot (60 a second in NTSC, 50 in PAL). Call nl_vblank() once per field from
   your V-blank interrupt, for example jo_core_add_vblank_callback(nl_vblank) with Jo Engine (see README.md). */
extern volatile unsigned long nl_fields;
void nl_vblank(void);

/* Called once a field while nl_open and nl_dial wait (they can take seconds), if set: draw a waiting screen there. It may
   wait for the next frame (slSynch, SRL::Core::Synchronize). Return nonzero to cancel: nl_error is then NL_ERR_CANCELLED. */
extern int (*nl_idle)(void);

/* A link: what the nl_* functions below go through. Set nl_use before nl_open (np_connect), or leave it 0 for the NetLink.
   Each link is in its own file: compile the ones your game offers (nlserial.c and nlusb.c also need nlpipe.c). */
typedef struct nl_link
{
    const char *name;
    int  (*open)(void);
    int  (*dial)(const char *number);
    int  (*connected)(void);
    int  (*send)(const void *data, int n);
    int  (*recv)(void *data, int max);
    void (*close)(void);
} nl_link;
extern const nl_link nl_netlink;        /* netlink.c: the NetLink modem, to a relay through a DreamPi or a PC bridge */
extern const nl_link nl_usbcart;        /* nlusb.c: antime's USB dev cartridge, to a relay through a PC (bridge/) */
extern const nl_link nl_serial;         /* nlserial.c: the rear serial port, to a relay through a PC and a serial adapter */
extern const nl_link nl_taisen;         /* nlserial.c: the rear serial port, to another Saturn by the link cable: two
                                           players, no relay, no PC */
extern const nl_link *nl_use;           /* 0: &nl_netlink */

int  nl_open(void);                     /* powers the link on and sets it up: 1 = it answers, 0 = see nl_error */
int  nl_dial(const char *number);       /* 1 = connected, 0 = see nl_error. Only the NetLink uses the number */
int  nl_connected(void);                /* 1 while the line is up */
int  nl_send(const void *data, int n);  /* queues n bytes for the line; returns how many were queued */
int  nl_recv(void *data, int max);      /* copies what arrived, at most max bytes; never waits */
void nl_close(void);                    /* sends what is queued, hangs up and powers the link off */

extern int nl_baud;                     /* the line's speed in bit/s once nl_open succeeded: 28800, or 14400 (a Japanese
                                           NetLink); the serial port's rate; 0 for the USB cartridge */
extern int nl_error;                    /* why nl_open or nl_dial returned 0: */
#define NL_ERR_NO_NETLINK  1            /*   nothing in the cartridge slot */
#define NL_ERR_NO_MODEM    2            /*   a NetLink, but its modem does not answer */
#define NL_ERR_NO_DIALTONE 3            /*   no phone line (a DreamPi gives one) */
#define NL_ERR_BUSY        4            /*   the number is busy */
#define NL_ERR_NO_ANSWER   5            /*   NO CARRIER, or no CONNECT within 40 s; no PC bridge, or no other console */
#define NL_ERR_CANCELLED   6            /*   nl_idle returned nonzero */
#define NL_ERR_RELAY       7            /*   the PC bridge could not reach the relay, or the relay refused it */
extern volatile int nl_bytes_in;        /* bytes received since nl_dial */
extern volatile int nl_lost;            /* bytes lost: the serial port overflowed, or nlRx was full (nl_recv not called) */

#ifdef __cplusplus
}
#endif

#endif
