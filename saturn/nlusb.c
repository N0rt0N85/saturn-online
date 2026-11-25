#include "nlpipe.h"

/*
 * nlusb.c: antime's USB dev cartridge, an FTDI FT245R on the A-bus, as the link to a PC whose bridge
 * (bridge/serial_bridge.py) joins the relay: nlpipe.c's call to a PC bridge. XL2 asked for it, for Aguzzino (NETUSB.C).
 *
 * The cartridge (antime.kapsi.fi/sega/usbcart/usbcart.html):
 *  - the FT245R's FIFO at 0x22100001, its flags at 0x22200001 (A-bus CS0). Reads only where the address's two low bits
 *    are 01 (an SCU defect, the page says). Flags bit 0 set: nothing to read (RXF#); bit 1 set: no room to write (TXE#).
 *  - nothing to power or set: no SMPC command, no UART.
 *  - nothing is lost: while the chip's buffer towards the Saturn is full the PC's USB waits, so a console drawing for tens
 *    of ms only delays what comes. No interrupt: what comes is read at nl_recv, what goes through a ring emptied whenever
 *    the FIFO has room (nl_send, nl_recv), so nl_send does not wait for the PC.
 *  - the PC side: FTDI's driver shows the chip as a serial port. Its latency timer holds what the Saturn sends for up to
 *    16 ms by default: set it to 1 ms (bridge/README.md).
 * Not known: whether a CD game boots with this cartridge in the slot (it has its own flash).
 */

#define USB_FIFO  (*(volatile unsigned char *)0x22100001)
#define USB_FLAGS (*(volatile unsigned char *)0x22200001)
#define USB_RXF   0x01                  /* set: nothing to read */
#define USB_TXE   0x02                  /* set: no room to write */

typedef char nluCheckTx[(NL_TX_BYTES >= 64 && (NL_TX_BYTES & (NL_TX_BYTES - 1)) == 0) ? 1 : -1];

static unsigned char nluTx[NL_TX_BYTES];
static int nluTxHead, nluTxTail;
static int nluOn;
static nl_pipe nluPipe;

static void nluFlush(void)              /* the ring into the FIFO, as far as it has room */
{
    while (nluTxTail != nluTxHead && !(USB_FLAGS & USB_TXE))
    {
        USB_FIFO = nluTx[nluTxTail];
        nluTxTail = (nluTxTail + 1) & (NL_TX_BYTES - 1);
    }
}

static int nluGet(void)
{
    if (USB_FLAGS & USB_RXF)
        return -1;
    nl_bytes_in = nl_bytes_in + 1;
    return USB_FIFO;
}

static void nluPut(const unsigned char *d, int n)
{
    int i;
    unsigned long t0 = nl_fields;
    for (i = 0; i < n; i++)
    {
        int h = (nluTxHead + 1) & (NL_TX_BYTES - 1);
        while (h == nluTxTail)
        {
            nluFlush();
            if ((long)(nl_fields - t0) >= 60)
                return;                 /* a second and no room: the PC reads nothing; the rest is dropped */
        }
        nluTx[nluTxHead] = d[i];
        nluTxHead = h;
    }
    nluFlush();
}

static void nluDrain(int fields)
{
    unsigned long t0 = nl_fields;
    while (nluTxTail != nluTxHead && (long)(nl_fields - t0) < fields)
        nluFlush();
}

static void nluClose(void)
{
    if (nluOn)
        nlp_hangup(&nluPipe);
    nluOn = 0;
}

static int nluOpen(void)
{
    int i;
    nluClose();
    nluTxHead = nluTxTail = 0;
    for (i = 0; i < 4096 && !(USB_FLAGS & USB_RXF); i++)
        (void)USB_FIFO;                 /* what an earlier call left in the chip: dropped */
    nluPipe.get = nluGet;
    nluPipe.put = nluPut;
    nluPipe.drain = nluDrain;
    nluPipe.closed = 1;
    nl_baud = 0;                        /* no line speed */
    nluOn = 1;
    return 1;                           /* nothing to check here: whether a bridge answers, the call says in 3 s */
}

static int nluDial(const char *number)
{
    (void)number;                       /* the bridge knows its relay */
    return nluOn && nlp_pc_call(&nluPipe);
}

static int nluConnected(void)
{
    return nluOn && nlp_connected(&nluPipe);
}

static int nluSend(const void *data, int n)
{
    return nluOn ? nlp_send(&nluPipe, data, n) : 0;
}

static int nluRecv(void *data, int max)
{
    if (!nluOn)
        return 0;
    nluFlush();
    return nlp_recv(&nluPipe, data, max);
}

const nl_link nl_usbcart = {"usbcart", nluOpen, nluDial, nluConnected, nluSend, nluRecv, nluClose};
