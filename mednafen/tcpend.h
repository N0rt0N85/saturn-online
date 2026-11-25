/* tcpend.h - one end of a TCP connection for an emulated port (usbcart.cpp, scilink.cpp).  GPL-2.0-or-later, as Mednafen.
**
** The setting is "listen:PORT" (wait for one connection on 127.0.0.1, this computer only) or "HOST:PORT" (connect, again
** every second until it answers). Never blocks the emulator, except a connect to a host that does not answer at all (a
** refused one is at once): it stalls until TCP gives up.
*/
#ifndef __MDFN_SS_TCPEND_H
#define __MDFN_SS_TCPEND_H

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET TESock;
#define TE_NOSOCK INVALID_SOCKET
#define TE_CLOSE(s) closesocket(s)
#else
#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <unistd.h>
typedef int TESock;
#define TE_NOSOCK (-1)
#define TE_CLOSE(s) close(s)
#endif
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct TcpEnd
{
 const char* name;              // for stderr
 bool listening;
 char host[64];
 char port[8];
 TESock lsn, sock;
 time_t tried;
};

static inline bool TE_NetUp(void)
{
#ifdef _WIN32
 static bool up = false;

 if(!up)
 {
  WSADATA w;

  up = (WSAStartup(MAKEWORD(2, 2), &w) == 0);
 }
 return up;
#else
 return true;
#endif
}

static inline bool TE_Again(void)
{
#ifdef _WIN32
 const int e = WSAGetLastError();

 return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
 return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static inline void TE_NonBlock(TESock s)
{
 int one = 1;

#ifdef _WIN32
 u_long nb = 1;

 ioctlsocket(s, FIONBIO, &nb);
#else
 fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
 setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
}

// false: no setting, the port stays unplugged
static inline bool TE_Init(TcpEnd* e, const char* name, const char* spec, const char* dport)
{
 e->name = name;
 e->lsn = e->sock = TE_NOSOCK;
 e->tried = 0;
 if(!spec || !*spec)
  return false;

 const char* colon = strrchr(spec, ':');
 const size_t hl = colon ? (size_t)(colon - spec) : 0;

 snprintf(e->port, sizeof(e->port), "%s", colon ? colon + 1 : (*spec >= '0' && *spec <= '9') ? spec : dport);
 e->listening = !colon || !hl || (hl == 6 && !strncmp(spec, "listen", 6));
 snprintf(e->host, sizeof(e->host), "%.*s", (int)(hl < sizeof(e->host) ? hl : sizeof(e->host) - 1), spec);
 if(!TE_NetUp())
  return false;
 if(e->listening)
 {
  struct sockaddr_in a;
  int one = 1;

  e->lsn = socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(e->lsn, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons((unsigned short)atoi(e->port));
  if(e->lsn == TE_NOSOCK || bind(e->lsn, (struct sockaddr*)&a, sizeof(a)) || listen(e->lsn, 1))
  {
   fprintf(stderr, "%s: cannot listen on 127.0.0.1:%s\n", name, e->port);
   if(e->lsn != TE_NOSOCK)
    TE_CLOSE(e->lsn);
   e->lsn = TE_NOSOCK;
   return false;
  }
  TE_NonBlock(e->lsn);
  fprintf(stderr, "%s: waiting on 127.0.0.1:%s\n", name, e->port);
 }
 return true;
}

static inline void TE_Close(TcpEnd* e)         // the connection only: a listening end waits for the next one
{
 if(e->sock != TE_NOSOCK)
 {
  TE_CLOSE(e->sock);
  fprintf(stderr, "%s: connection closed\n", e->name);
 }
 e->sock = TE_NOSOCK;
}

static inline void TE_Kill(TcpEnd* e)
{
 TE_Close(e);
 if(e->lsn != TE_NOSOCK)
  TE_CLOSE(e->lsn);
 e->lsn = TE_NOSOCK;
}

// the connection is there; when it is not, accept it, or connect (once a second)
static inline bool TE_Up(TcpEnd* e)
{
 if(e->sock != TE_NOSOCK)
  return true;
 if(e->listening)
 {
  if(e->lsn != TE_NOSOCK && (e->sock = accept(e->lsn, nullptr, nullptr)) != TE_NOSOCK)
  {
   TE_NonBlock(e->sock);
   fprintf(stderr, "%s: connected\n", e->name);
  }
 }
 else if(time(nullptr) != e->tried)
 {
  struct addrinfo hints, *res = nullptr;

  e->tried = time(nullptr);
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if(!getaddrinfo(e->host, e->port, &hints, &res) && res)
  {
   TESock s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);

   if(s != TE_NOSOCK && !connect(s, res->ai_addr, res->ai_addrlen))
   {
    e->sock = s;
    TE_NonBlock(s);
    fprintf(stderr, "%s: connected to %s:%s\n", e->name, e->host, e->port);
   }
   else if(s != TE_NOSOCK)
    TE_CLOSE(s);
   freeaddrinfo(res);
  }
 }
 return e->sock != TE_NOSOCK;
}

// bytes that came, max at most; 0 none. A connection the other end closed is closed here
static inline unsigned TE_Recv(TcpEnd* e, uint8* buf, unsigned max)
{
 if(!max || !TE_Up(e))
  return 0;

 const int n = recv(e->sock, (char*)buf, max, 0);

 if(n > 0)
  return (unsigned)n;
 if(n == 0 || !TE_Again())
  TE_Close(e);
 return 0;
}

// what TCP takes now, n at most
static inline unsigned TE_Send(TcpEnd* e, const uint8* buf, unsigned n)
{
 if(!n || !TE_Up(e))
  return 0;

 const int k = send(e->sock, (const char*)buf, n, 0);

 if(k > 0)
  return (unsigned)k;
 if(!TE_Again())
  TE_Close(e);
 return 0;
}

#endif
