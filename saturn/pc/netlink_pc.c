/*
 * netlink_pc.c: netlink.h on a PC, over TCP (Windows, Linux, macOS). With it the same netplay.c, and a game's logic, run
 * without a Saturn or an emulator: to test them against the relay, or to play a PC build against consoles.
 *
 * NL_PC_LINK chooses what the PC stands for:
 *  - "relay" (the default): a console whose call reaches the relay at MDFN_NLMODEM (host:port, default 127.0.0.1:4822),
 *    with the relay's AUTH handshake when MDFN_NLMODEM_SECRET is set: what Mednafen's NetLink cartridge does.
 *  - "bridge": a console on a serial link or the USB cartridge, its pipe the TCP port NL_PC_PIPE ("listen:port") that the
 *    PC bridge opens (bridge/serial_bridge.py --port socket://127.0.0.1:port): nlpipe.c's call, as on a Saturn.
 *  - "cable": a console on the link cable, its pipe NL_PC_PIPE ("listen:port" on one PC console, "host:port" on the
 *    other): nlpipe.c's game of two, as on a Saturn. NL_PC_SEED=n draws the same number on both (two emulated Saturns
 *    started alike do).
 * The field clock is a thread, 60 fields a second: do not call nl_vblank yourself. nl_connected waits 1 ms at most for
 * the line, so that netplay.c's waiting loops, which ask it, do not burn a core; nl_recv never waits (Windows makes 1 ms
 * about 15: a step that already had its records would pay it). NL_PC_LOSE=n drops the n-th byte received (and
 * counts it in nl_lost): what a lost byte does to a game. NL_PC_DREAMPI=1 (relay only) throws away what the console sends
 * right after the call, as a DreamPi does (PROTOCOL.md): 0.2 s, then for as long as bytes keep coming 50 ms apart.
 *
 * MIT licence, as the rest of saturn/.
 */
#include "../nlpipe.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <process.h>
typedef SOCKET nlSock;
#define NL_NOSOCK INVALID_SOCKET
#define nlCloseSock closesocket
#define nlPid() ((unsigned long)_getpid())
static int nlAgain(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
#else
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int nlSock;
#define NL_NOSOCK (-1)
#define nlCloseSock close
#define nlPid() ((unsigned long)getpid())
static int nlAgain(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK 0x7f000001      /* macOS hides it under _POSIX_C_SOURCE */
#endif
#endif

volatile unsigned long nl_fields;
int (*nl_idle)(void);
int nl_baud, nl_error;
volatile int nl_bytes_in, nl_lost;

enum { NL_RELAY, NL_BRIDGE, NL_CABLE };
static int nlMode;
static nlSock nlS = NL_NOSOCK, nlL = NL_NOSOCK;   /* the line; a listening socket */
static int nlUp;                        /* connected, and the other end has not closed */
static long nlLoseAt = -1, nlCount;
static int nlDreamPi;                   /* NL_PC_DREAMPI */
static unsigned long nlFlush0, nlFlushEnd;  /* NL_PC_DREAMPI: its first look at the input; when it stops emptying it */
static nl_pipe nlPipe;
static unsigned char nlIn[4096];        /* the pipe's bytes, received and not yet taken */
static int nlInN, nlInR;

void nl_vblank(void)
{
    nl_fields = nl_fields + 1;
}

/* ---- the field clock -------------------------------------------------------------------------------------------- */

#ifdef _WIN32
static DWORD WINAPI nlClock(LPVOID unused)
{
    LARGE_INTEGER f, t0, t;
    (void)unused;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    for (;;)
    {
        Sleep(1);
        QueryPerformanceCounter(&t);
        nl_fields = (unsigned long)((t.QuadPart - t0.QuadPart) * 60 / f.QuadPart);
    }
    return 0;
}

static void nlClockStart(void)
{
    timeBeginPeriod(1);                 /* Sleep(1) is 1 ms, not the default 15.6: the fields come on time */
    CreateThread(NULL, 0, nlClock, NULL, 0, NULL);
}
#else
static unsigned long long nlMs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000 + (unsigned long long)t.tv_nsec / 1000000;
}

static void *nlClock(void *unused)
{
    unsigned long long t0 = nlMs();
    struct timespec two = {0, 2000000};
    (void)unused;
    for (;;)
    {
        nanosleep(&two, NULL);
        nl_fields = (unsigned long)((nlMs() - t0) * 60 / 1000);
    }
    return NULL;
}

static void nlClockStart(void)
{
    pthread_t t;
    pthread_create(&t, NULL, nlClock, NULL);
    pthread_detach(t);
}
#endif

/* ---- sockets ---------------------------------------------------------------------------------------------------- */

static void nlNonBlock(nlSock s, int on)
{
#ifdef _WIN32
    u_long v = (u_long)on;
    ioctlsocket(s, FIONBIO, &v);
#else
    int f = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, on ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK));
#endif
}

static int nlReady(nlSock s, int ms)    /* something to read (or a connection to accept) within ms */
{
    fd_set r;
    struct timeval t;
    t.tv_sec = 0;
    t.tv_usec = ms * 1000;
    FD_ZERO(&r);
    FD_SET(s, &r);
    return select((int)s + 1, &r, NULL, NULL, &t) > 0;
}

/* "host:port" into its parts; "listen:port" gives host "listen" */
static void nlSplit(const char *e, const char *dhost, const char *dport, char *host, size_t hs, char *port, size_t ps)
{
    const char *colon;
    size_t hl;
    snprintf(host, hs, "%s", dhost);
    snprintf(port, ps, "%s", dport);
    if (!e || !*e)
        return;
    colon = strrchr(e, ':');
    hl = colon ? (size_t)(colon - e) : strlen(e);
    if (hl && hl < hs)
    {
        memcpy(host, e, hl);
        host[hl] = 0;
    }
    if (colon)
        snprintf(port, ps, "%s", colon + 1);
}

static nlSock nlConnect(const char *host, const char *port)
{
    struct addrinfo hint, *res = NULL, *a;
    nlSock s = NL_NOSOCK;
    int one = 1;
    memset(&hint, 0, sizeof(hint));
    hint.ai_family = AF_UNSPEC;
    hint.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hint, &res) != 0)
        return NL_NOSOCK;
    for (a = res; a; a = a->ai_next)
    {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == NL_NOSOCK)
            continue;
        if (connect(s, a->ai_addr, (int)a->ai_addrlen) == 0)
            break;
        nlCloseSock(s);
        s = NL_NOSOCK;
    }
    freeaddrinfo(res);
    if (s != NL_NOSOCK)
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    return s;
}

static nlSock nlListen(const char *port)
{
    struct sockaddr_in a;
    nlSock s = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    if (s == NL_NOSOCK)
        return NL_NOSOCK;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);     /* this PC only */
    a.sin_port = htons((unsigned short)atoi(port));
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 1) != 0)
    {
        nlCloseSock(s);
        return NL_NOSOCK;
    }
    return s;
}

/* nl_idle once a field: 1 = cancelled */
static int nlTick(unsigned long *last)
{
    if (nl_fields == *last)
        return 0;
    *last = nl_fields;
    return nl_idle && nl_idle();
}

/* ---- the pipe (bridge, cable) ----------------------------------------------------------------------------------- */

static void nlFill(void)                /* what the socket has, into nlIn (NL_PC_LOSE applied) */
{
    int n, i, kept = 0;
    if (nlInR < nlInN || nlS == NL_NOSOCK)
        return;
    nlInN = nlInR = 0;
    n = recv(nlS, (char *)nlIn, sizeof(nlIn), 0);
    if (n == 0 || (n < 0 && !nlAgain()))
        nlUp = 0;
    for (i = 0; i < n; i++)
        if (++nlCount == nlLoseAt)
            nl_lost = nl_lost + 1;      /* NL_PC_LOSE: this one never arrived */
        else
            nlIn[kept++] = nlIn[i];
    nlInN = kept;
    nl_bytes_in = nl_bytes_in + kept;
}

static int nlPipeGet(void)
{
    nlFill();
    return nlInR < nlInN ? nlIn[nlInR++] : -1;
}

static void nlPipePut(const unsigned char *d, int n)
{
    int done = 0;
    if (nlS == NL_NOSOCK)
        return;
    nlNonBlock(nlS, 0);
    while (done < n)
    {
        int k = send(nlS, (const char *)d + done, n - done, 0);
        if (k <= 0)
            break;
        done += k;
    }
    nlNonBlock(nlS, 1);
}

static void nlPipeDrain(int fields)     /* TCP sends at once; the time a line would take, so that the end does not come
                                           in one read with the bytes before it (pyserial's socket:// drops that read) */
{
    unsigned long t0 = nl_fields;
    while ((long)(nl_fields - t0) < fields)
        ;
}

/* the pipe's other end: accepted on nlL, or connected to host:port; within `fields`, nl_idle may cancel */
static int nlPipeOpen(const char *host, const char *port, int fields)
{
    unsigned long t0 = nl_fields, last = nl_fields, tried = nl_fields - 12;
    while ((long)(nl_fields - t0) < fields)
    {
        if (nlTick(&last))
        {
            nl_error = NL_ERR_CANCELLED;
            return 0;
        }
        if (nlL != NL_NOSOCK)
        {
            if (nlReady(nlL, 5) && (nlS = accept(nlL, NULL, NULL)) != NL_NOSOCK)
                break;
        }
        else if ((long)(nl_fields - tried) >= 12)
        {
            tried = nl_fields;          /* the other PC console may not listen yet: again every 200 ms */
            if ((nlS = nlConnect(host, port)) != NL_NOSOCK)
                break;
        }
    }
    if (nlS == NL_NOSOCK)
    {
        nl_error = NL_ERR_NO_ANSWER;
        return 0;
    }
    nlNonBlock(nlS, 1);
    nlInN = nlInR = 0;
    nlUp = 1;
    nlPipe.get = nlPipeGet;
    nlPipe.put = nlPipePut;
    nlPipe.drain = nlPipeDrain;
    nlPipe.closed = 1;
    return 1;
}

/* ---- netlink.h -------------------------------------------------------------------------------------------------- */

int nl_open(void)
{
    static int started;
    const char *lose = getenv("NL_PC_LOSE"), *link = getenv("NL_PC_LINK");
    char host[256], port[16];
    if (!started)
    {
#ifdef _WIN32
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0)
        {
            nl_error = NL_ERR_NO_MODEM;
            return 0;
        }
#endif
        nlClockStart();
        started = 1;
    }
    nlLoseAt = lose && *lose ? atol(lose) : -1;
    nlDreamPi = getenv("NL_PC_DREAMPI") && atoi(getenv("NL_PC_DREAMPI"));
    nlMode = !link || !*link || !strcmp(link, "relay") ? NL_RELAY : !strcmp(link, "bridge") ? NL_BRIDGE : NL_CABLE;
    nl_error = 0;
    nl_baud = nlMode == NL_BRIDGE ? 0 : 28800;
    if (nlMode != NL_RELAY)
    {
        nlSplit(getenv("NL_PC_PIPE"), "listen", "4830", host, sizeof(host), port, sizeof(port));
        if ((nlMode == NL_BRIDGE || !strcmp(host, "listen")) && (nlL = nlListen(port)) == NL_NOSOCK)
        {
            nl_error = NL_ERR_NO_MODEM;
            return 0;
        }
    }
    return 1;
}

/* AUTH, its length, the secret; the relay answers one byte, 0x01 */
static int nlAuth(const char *secret)
{
    unsigned char b[260], ok = 0;
    size_t n = strlen(secret);
    if (n > 255)
        return 0;
    memcpy(b, "AUTH", 4);
    b[4] = (unsigned char)n;
    memcpy(b + 5, secret, n);
    return send(nlS, (const char *)b, (int)(5 + n), 0) == (int)(5 + n) && recv(nlS, (char *)&ok, 1, 0) == 1 && ok == 1;
}

int nl_dial(const char *number)
{
    char host[256], port[16];
    const char *secret = getenv("MDFN_NLMODEM_SECRET");
    (void)number;
    nl_error = NL_ERR_NO_ANSWER;
    nl_bytes_in = 0;
    nlCount = 0;
    if (nlMode == NL_BRIDGE)
        return nlPipeOpen("", "", 60 * 10) && nlp_pc_call(&nlPipe);
    if (nlMode == NL_CABLE)
    {
        nlSplit(getenv("NL_PC_PIPE"), "listen", "4830", host, sizeof(host), port, sizeof(port));
        if (!nlPipeOpen(host, port, 60 * 60))
            return 0;
        nlPipe.seed = getenv("NL_PC_SEED") ? (unsigned long)atol(getenv("NL_PC_SEED"))    /* two identical consoles */
                                           : nlPid() * 2654435761ul ^ (unsigned long)nl_fields;
        return nlp_cable_call(&nlPipe);
    }
    nlSplit(getenv("MDFN_NLMODEM"), "127.0.0.1", "4822", host, sizeof(host), port, sizeof(port));
    if ((nlS = nlConnect(host, port)) == NL_NOSOCK)
        return 0;
    if (secret && *secret && !nlAuth(secret))
    {
        nl_close();
        nl_error = NL_ERR_NO_ANSWER;
        return 0;
    }
    nlNonBlock(nlS, 1);
    nlUp = 1;
    nl_error = 0;
    nlFlush0 = nlFlushEnd = nl_fields + 12;     /* NL_PC_DREAMPI: time.sleep(0.2) after CONNECT */
    return 1;
}

int nl_connected(void)
{
    char c;
    int n;
    if (!nlUp)
        return 0;
    if (nlInR >= nlInN)
        nlReady(nlS, 1);                /* netplay.c asks while it waits: 1 ms for the line, not a core */
    if (nlMode != NL_RELAY)
        return nlp_connected(&nlPipe);
    n = recv(nlS, &c, 1, MSG_PEEK);
    if (n == 0 || (n < 0 && !nlAgain()))
        nlUp = 0;                       /* the other end closed: carrier lost */
    return nlUp;
}

int nl_send(const void *data, int n)
{
    if (!nlUp)
        return 0;
    if (nlMode != NL_RELAY)
        return nlp_send(&nlPipe, data, n);
    if (nlDreamPi && (long)(nl_fields - nlFlushEnd) < 0)
    {
        unsigned long seen = (long)(nl_fields - nlFlush0) > 0 ? nl_fields : nlFlush0;
        if ((long)(seen + 3 - nlFlushEnd) > 0)
            nlFlushEnd = seen + 3;      /* it reads them, sleeps 50 ms and looks again */
        return n;                       /* the console cannot tell: its bytes went out on the line */
    }
    nlPipePut((const unsigned char *)data, n);
    return n;
}

int nl_recv(void *data, int max)
{
    int n = 0;
    if (nlS == NL_NOSOCK || max <= 0)
        return 0;
    if (nlInR >= nlInN && !nlReady(nlS, 0))
        n = nlMode != NL_RELAY ? nlp_recv(&nlPipe, data, max) : 0;
    else if (nlMode != NL_RELAY)
        n = nlp_recv(&nlPipe, data, max);
    else
    {
        unsigned char *d = (unsigned char *)data;
        while (n < max && (nlFill(), nlInR < nlInN))
            d[n++] = nlIn[nlInR++];
    }
    return n;
}

void nl_close(void)
{
    if (nlMode != NL_RELAY && nlS != NL_NOSOCK)
        nlp_hangup(&nlPipe);
    if (nlS != NL_NOSOCK)
    {
        /* half-close and read to the end: closing with unread bytes would send a reset, and the relay could lose
           what this console sent last */
        char b[256];
        unsigned long t0 = nl_fields;
#ifdef _WIN32
        shutdown(nlS, SD_SEND);
#else
        shutdown(nlS, SHUT_WR);
#endif
        while ((long)(nl_fields - t0) < 30)
            if (nlReady(nlS, 10) && recv(nlS, b, sizeof(b), 0) <= 0)
                break;
        nlCloseSock(nlS);
    }
    if (nlL != NL_NOSOCK)
        nlCloseSock(nlL);
    nlS = nlL = NL_NOSOCK;
    nlUp = 0;
    nlInN = nlInR = 0;
}
