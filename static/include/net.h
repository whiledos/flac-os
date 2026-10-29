/* Net: Intel e1000 driver and a small IPv4 stack (ARP, ICMP echo, UDP, DNS, TCP client) with blocking sockets. */
#ifndef NET_H
#define NET_H

#include "types.h"
#include "abi.h"

/* ---- e1000 (net/e1000.c) ---- */
bool           E1000Init(void);
void           E1000Send(const void *frame, size_t len);
/* Returns the next received frame (valid until E1000RxDone) or NULL. */
const uint8_t *E1000Poll(size_t *len);
void           E1000RxDone(void);
const uint8_t *E1000Mac(void);
bool           E1000LinkUp(void);

/* ---- stack (net/net.c) ---- */
void   NetInit(void);
bool   NetUp(void);
void   NetGetInfo(ABI_NETINFO *out);
STATUS NetResolve(const char *name, uint32_t *ip_be);                  /* dotted quad or DNS name; address in network order */
STATUS NetPing(uint32_t ip_be, uint32_t timeout_ms, uint32_t *rtt_ms);

int    SockConnect(uint32_t ip_be, uint16_t port, int owner_pid, STATUS *err);
long   SockSend(int h, const void *data, size_t len);
long   SockRecv(int h, void *buf, size_t cap, uint32_t timeout_ms);    /* >0 bytes, 0 = closed, ST_END = timeout */
void   SockClose(int h);
void   SockCloseOwner(int pid);

#endif
