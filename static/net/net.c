/*
 * Net: a compact IPv4 stack - Ethernet, ARP, ICMP echo, UDP, DNS (A records) and a TCP client
 * with blocking sockets. The address comes from DHCP; if nobody answers it falls back to QEMU's user
 * networking values (10.0.2.15 via 10.0.2.2, DNS 10.0.2.3). A kernel thread polls the NIC.
 */
#include "net.h"
#include "hal.h"
#include "ke.h"
#include "mm.h"
#include "rtl.h"
#include "sched.h"
#include "proc.h"

#define IP4(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
static inline uint16_t Hs(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint32_t Hl(uint32_t v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }

typedef struct __attribute__((packed)) { uint8_t dst[6], src[6]; uint16_t type; } ETH;
typedef struct __attribute__((packed)) { uint16_t htype, ptype; uint8_t hlen, plen; uint16_t op; uint8_t sha[6]; uint32_t spa; uint8_t tha[6]; uint32_t tpa; } ARP;
typedef struct __attribute__((packed)) { uint8_t vhl, tos; uint16_t len, id, frag; uint8_t ttl, proto; uint16_t csum; uint32_t src, dst; } IPH;
typedef struct __attribute__((packed)) { uint16_t sport, dport, len, csum; } UDPH;
typedef struct __attribute__((packed)) { uint16_t sport, dport; uint32_t seq, ack; uint8_t off, flags; uint16_t wnd, csum, urg; } TCPH;
typedef struct __attribute__((packed)) { uint8_t type, code; uint16_t csum, id, seq; } ICMPH;

#define TH_FIN 0x01
#define TH_SYN 0x02
#define TH_RST 0x04
#define TH_PSH 0x08
#define TH_ACK 0x10

static uint32_t MyIp = IP4(10, 0, 2, 15), Mask = IP4(255, 255, 255, 0), Gw = IP4(10, 0, 2, 2), Dns = IP4(10, 0, 2, 3);
static uint64_t RxFrames, TxFrames;
static bool Up;

bool NetUp(void) { return Up; }

void NetGetInfo(ABI_NETINFO *o)
{
    memset(o, 0, sizeof(*o));
    if (E1000Mac()) memcpy(o->mac, E1000Mac(), 6);
    o->up = Up && E1000LinkUp();
    o->ip = MyIp; o->mask = Mask; o->gw = Gw; o->dns = Dns;
    o->rx = RxFrames; o->tx = TxFrames;
}

/* ---- checksums ----------------------------------------------------------------------------------- */

static uint32_t Sum(const void *data, size_t len, uint32_t sum)
{
    const uint8_t *p = data;
    for (; len > 1; len -= 2, p += 2) sum += (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    if (len) sum += p[0];
    return sum;
}

static uint16_t Fold(uint32_t sum)
{
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint32_t PseudoSum(uint32_t src, uint32_t dst, uint8_t proto, size_t len)
{
    uint32_t s = 0;
    s += (src & 0xFFFF) + (src >> 16) + (dst & 0xFFFF) + (dst >> 16);
    s += Hs(proto) + Hs((uint16_t)len);
    return s;
}

/* ---- ARP ------------------------------------------------------------------------------------------- */

static struct { uint32_t ip; uint8_t mac[6]; bool valid; } ArpTab[8];
static KEVENT ArpEv;

static void ArpSet(uint32_t ip, const uint8_t *mac)
{
    int slot = -1;
    for (int i = 0; i < 8; i++) if (ArpTab[i].valid && ArpTab[i].ip == ip) slot = i;
    for (int i = 0; i < 8 && slot < 0; i++) if (!ArpTab[i].valid) slot = i;
    if (slot < 0) slot = (int)(HalTicks() & 7);
    ArpTab[slot].ip = ip; ArpTab[slot].valid = true;
    memcpy(ArpTab[slot].mac, mac, 6);
}

static void SendArp(uint16_t op, const uint8_t *dst_mac, uint32_t target_ip, const uint8_t *target_mac)
{
    uint8_t buf[sizeof(ETH) + sizeof(ARP)];
    ETH *e = (ETH *)buf;
    ARP *a = (ARP *)(e + 1);
    memcpy(e->dst, dst_mac, 6); memcpy(e->src, E1000Mac(), 6); e->type = Hs(0x0806);
    a->htype = Hs(1); a->ptype = Hs(0x0800); a->hlen = 6; a->plen = 4; a->op = Hs(op);
    memcpy(a->sha, E1000Mac(), 6); a->spa = MyIp;
    memcpy(a->tha, target_mac, 6); a->tpa = target_ip;
    E1000Send(buf, sizeof(buf));
    TxFrames++;
}

static bool ArpResolve(uint32_t ip, uint8_t *mac)
{
    static const uint8_t bcast[6] = { 255, 255, 255, 255, 255, 255 }, zero[6] = { 0 };
    if (ip == 0xFFFFFFFFu) { memcpy(mac, bcast, 6); return true; }
    for (int tries = 0; tries < 4; tries++) {
        for (int i = 0; i < 8; i++)
            if (ArpTab[i].valid && ArpTab[i].ip == ip) { memcpy(mac, ArpTab[i].mac, 6); return true; }
        KeClearEvent(&ArpEv);
        SendArp(1, bcast, ip, zero);
        KeWaitEvent(&ArpEv, 300);
    }
    return false;
}

/* ---- IPv4 --------------------------------------------------------------------------------------------- */

static uint16_t IpId;

static STATUS SendIp(uint8_t proto, uint32_t dst, const void *payload, size_t len)
{
    if (!Up || len > 1480) return ST_INVALID;
    uint32_t hop = ((dst ^ MyIp) & Mask) == 0 || dst == 0xFFFFFFFFu ? dst : Gw;
    uint8_t mac[6];
    if (!ArpResolve(hop, mac)) return ST_NOT_FOUND;

    uint8_t frame[sizeof(ETH) + sizeof(IPH) + 1500];
    ETH *e = (ETH *)frame;
    IPH *ip = (IPH *)(e + 1);
    memcpy(e->dst, mac, 6); memcpy(e->src, E1000Mac(), 6); e->type = Hs(0x0800);
    ip->vhl = 0x45; ip->tos = 0; ip->len = Hs((uint16_t)(sizeof(IPH) + len)); ip->id = Hs(++IpId); ip->frag = 0;
    ip->ttl = 64; ip->proto = proto; ip->csum = 0; ip->src = MyIp; ip->dst = dst;
    ip->csum = Fold(Sum(ip, sizeof(IPH), 0));
    memcpy(ip + 1, payload, len);
    E1000Send(frame, sizeof(ETH) + sizeof(IPH) + len);
    TxFrames++;
    return ST_OK;
}

/* ---- ICMP ---------------------------------------------------------------------------------------------- */

static struct { uint16_t id, seq; bool got; KEVENT ev; } PingCtx;

STATUS NetPing(uint32_t ip, uint32_t timeout_ms, uint32_t *rtt_ms)
{
    uint8_t pkt[sizeof(ICMPH) + 32];
    ICMPH *h = (ICMPH *)pkt;
    h->type = 8; h->code = 0; h->csum = 0; h->id = Hs(0x5354); h->seq = Hs(++PingCtx.seq);
    for (int i = 0; i < 32; i++) pkt[sizeof(ICMPH) + i] = (uint8_t)('a' + i % 26);
    h->csum = Fold(Sum(pkt, sizeof(pkt), 0));
    PingCtx.id = h->id; PingCtx.got = false;
    KeClearEvent(&PingCtx.ev);
    uint64_t t0 = HalUptimeMs();
    STATUS st = SendIp(1, ip, pkt, sizeof(pkt));
    if (!ST_SUCCESS(st)) return st;
    if (!KeWaitEvent(&PingCtx.ev, timeout_ms) || !PingCtx.got) return ST_END;
    if (rtt_ms) *rtt_ms = (uint32_t)(HalUptimeMs() - t0);
    return ST_OK;
}

static void IcmpInput(const IPH *ip, const uint8_t *data, size_t len)
{
    if (len < sizeof(ICMPH)) return;
    const ICMPH *h = (const ICMPH *)data;
    if (h->type == 8) {                                          /* echo request: reply */
        uint8_t reply[1480];
        if (len > sizeof(reply)) return;
        memcpy(reply, data, len);
        ICMPH *r = (ICMPH *)reply;
        r->type = 0; r->csum = 0;
        r->csum = Fold(Sum(reply, len, 0));
        SendIp(1, ip->src, reply, len);
    } else if (h->type == 0 && h->id == PingCtx.id) {
        PingCtx.got = true;
        KeSetEvent(&PingCtx.ev);
    }
}

/* ---- UDP and DNS --------------------------------------------------------------------------------------------- */

static STATUS SendUdp(uint32_t dst, uint16_t sport, uint16_t dport, const void *data, size_t len)
{
    uint8_t seg[sizeof(UDPH) + 600];
    if (len > 600) return ST_INVALID;
    UDPH *u = (UDPH *)seg;
    u->sport = Hs(sport); u->dport = Hs(dport); u->len = Hs((uint16_t)(sizeof(UDPH) + len)); u->csum = 0;
    memcpy(u + 1, data, len);
    uint16_t c = Fold(Sum(seg, sizeof(UDPH) + len, PseudoSum(MyIp, dst, 17, sizeof(UDPH) + len)));
    u->csum = c ? c : 0xFFFF;
    return SendIp(17, dst, seg, sizeof(UDPH) + len);
}

static struct { bool waiting; uint16_t id, port; uint8_t resp[512]; size_t resp_len; KEVENT ev; } DnsCtx;

/* ---- DHCP client: VMware/VirtualBox/QEMU all hand out an address; the static QEMU values are the fallback ------ */

static struct { bool waiting; uint8_t msg; uint32_t xid, yiaddr, mask, gw, dns, server; KEVENT ev; } Dhcp;

static void DhcpInput(const uint8_t *p, size_t len)
{
    if (!Dhcp.waiting || len < 241 || p[0] != 2 || memcmp(p + 4, &Dhcp.xid, 4)) return;
    if (memcmp(p + 28, E1000Mac(), 6)) return;
    uint8_t msg = 0;
    uint32_t mask = 0, gw = 0, dns = 0, server = 0;
    for (size_t o = 240; o + 2 <= len && p[o] != 255;) {
        if (p[o] == 0) { o++; continue; }
        uint8_t code = p[o], l = p[o + 1];
        if (o + 2 + l > len) break;
        const uint8_t *v = p + o + 2;
        if (code == 53 && l >= 1) msg = v[0];
        else if (code == 1 && l >= 4) memcpy(&mask, v, 4);
        else if (code == 3 && l >= 4) memcpy(&gw, v, 4);
        else if (code == 6 && l >= 4) memcpy(&dns, v, 4);
        else if (code == 54 && l >= 4) memcpy(&server, v, 4);
        o += 2 + (size_t)l;
    }
    memcpy(&Dhcp.yiaddr, p + 16, 4);
    Dhcp.mask = mask; Dhcp.gw = gw; Dhcp.dns = dns; Dhcp.server = server;
    Dhcp.msg = msg;
    KeSetEvent(&Dhcp.ev);
}

static STATUS SendUdp(uint32_t dst, uint16_t sport, uint16_t dport, const void *data, size_t len);

static void DhcpSend(uint8_t type, uint32_t req_ip, uint32_t server)
{
    uint8_t b[300];
    memset(b, 0, sizeof(b));
    b[0] = 1; b[1] = 1; b[2] = 6;                                  /* BOOTREQUEST, Ethernet */
    memcpy(b + 4, &Dhcp.xid, 4);
    b[10] = 0x80;                                                  /* ask for a broadcast reply: we have no address yet */
    memcpy(b + 28, E1000Mac(), 6);
    b[236] = 99; b[237] = 130; b[238] = 83; b[239] = 99;           /* magic cookie */
    size_t o = 240;
    b[o++] = 53; b[o++] = 1; b[o++] = type;
    if (req_ip) { b[o++] = 50; b[o++] = 4; memcpy(b + o, &req_ip, 4); o += 4; }
    if (server) { b[o++] = 54; b[o++] = 4; memcpy(b + o, &server, 4); o += 4; }
    b[o++] = 55; b[o++] = 3; b[o++] = 1; b[o++] = 3; b[o++] = 6;   /* want mask, router, DNS */
    b[o++] = 255;
    SendUdp(0xFFFFFFFFu, 68, 67, b, sizeof(b));
}

static bool DhcpWait(uint8_t want)
{
    for (int i = 0; i < 4; i++) {
        if (!KeWaitEvent(&Dhcp.ev, 600)) return false;
        if (Dhcp.msg == want) return true;
        if (Dhcp.msg == 6) return false;                           /* NAK */
        KeClearEvent(&Dhcp.ev);
    }
    return false;
}

static void DhcpThread(void *arg)
{
    (void)arg;
    uint32_t keep_ip = MyIp, keep_mask = Mask, keep_gw = Gw, keep_dns = Dns;
    MyIp = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        Dhcp.xid = (uint32_t)HalRandom64();
        Dhcp.waiting = true; Dhcp.msg = 0;
        KeClearEvent(&Dhcp.ev);
        DhcpSend(1, 0, 0);                                         /* DISCOVER */
        if (!DhcpWait(2)) continue;                                /* OFFER */
        uint32_t ip = Dhcp.yiaddr, srv = Dhcp.server, mask = Dhcp.mask, gw = Dhcp.gw, dns = Dhcp.dns;
        Dhcp.msg = 0;
        KeClearEvent(&Dhcp.ev);
        DhcpSend(3, ip, srv);                                      /* REQUEST */
        if (!DhcpWait(5)) continue;                                /* ACK */
        Dhcp.waiting = false;
        for (int i = 0; i < 8; i++) ArpTab[i].valid = false;
        MyIp = ip;
        Mask = mask ? mask : IP4(255, 255, 255, 0);
        Gw = gw ? gw : srv;
        Dns = dns ? dns : Gw;
        KeLog("net", "dhcp: %u.%u.%u.%u gw %u.%u.%u.%u dns %u.%u.%u.%u", ip & 255, (ip >> 8) & 255, (ip >> 16) & 255, ip >> 24,
              Gw & 255, (Gw >> 8) & 255, (Gw >> 16) & 255, Gw >> 24, Dns & 255, (Dns >> 8) & 255, (Dns >> 16) & 255, Dns >> 24);
        return;
    }
    Dhcp.waiting = false;
    MyIp = keep_ip; Mask = keep_mask; Gw = keep_gw; Dns = keep_dns;
    KeLog("net", "no DHCP answer; keeping the static address");
}

static void UdpInput(const uint8_t *data, size_t len)
{
    if (len < sizeof(UDPH)) return;
    const UDPH *u = (const UDPH *)data;
    size_t plen = len - sizeof(UDPH);
    if (Hs(u->dport) == 68) { DhcpInput((const uint8_t *)(u + 1), plen); return; }
    if (DnsCtx.waiting && Hs(u->dport) == DnsCtx.port && plen >= 12 && plen <= sizeof(DnsCtx.resp)) {
        memcpy(DnsCtx.resp, u + 1, plen);
        DnsCtx.resp_len = plen;
        KeSetEvent(&DnsCtx.ev);
    }
}

static struct { char name[64]; uint32_t ip; } DnsCache[16];
static int DnsNext;

static size_t SkipName(const uint8_t *p, size_t off, size_t len)
{
    while (off < len) {
        uint8_t l = p[off];
        if (l == 0) return off + 1;
        if ((l & 0xC0) == 0xC0) return off + 2;
        off += (size_t)l + 1;
    }
    return len;
}

static bool ParseDotted(const char *s, uint32_t *ip)
{
    uint32_t b[4];
    int n = 0;
    while (n < 4) {
        if (!RtlIsDigit(*s)) return false;
        uint32_t v = 0;
        while (RtlIsDigit(*s)) { v = v * 10 + (uint32_t)(*s++ - '0'); if (v > 255) return false; }
        b[n++] = v;
        if (n < 4) { if (*s++ != '.') return false; }
    }
    if (*s) return false;
    *ip = IP4(b[0], b[1], b[2], b[3]);
    return true;
}

STATUS NetResolve(const char *name, uint32_t *ip)
{
    if (ParseDotted(name, ip)) return ST_OK;
    for (int i = 0; i < 16; i++)
        if (DnsCache[i].name[0] && !stricmp(DnsCache[i].name, name)) { *ip = DnsCache[i].ip; return ST_OK; }
    if (!Up || strlen(name) > 60) return ST_INVALID;

    uint8_t q[300];
    size_t n = 12;
    memset(q, 0, 12);
    uint16_t id = (uint16_t)HalRandom64();
    q[0] = (uint8_t)(id >> 8); q[1] = (uint8_t)id; q[2] = 0x01; q[5] = 1;           /* RD, one question */
    for (const char *p = name; *p;) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (!l || l > 63) return ST_INVALID;
        q[n++] = (uint8_t)l;
        memcpy(q + n, p, l);
        n += l;
        p += l + (dot ? 1 : 0);
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;                       /* type A, class IN */

    DnsCtx.port = (uint16_t)(20000 + (HalRandom64() % 20000));
    DnsCtx.id = id;
    for (int attempt = 0; attempt < 3; attempt++) {
        DnsCtx.waiting = true;
        KeClearEvent(&DnsCtx.ev);
        STATUS st = SendUdp(Dns, DnsCtx.port, 53, q, n);
        if (!ST_SUCCESS(st)) { DnsCtx.waiting = false; return st; }
        if (!KeWaitEvent(&DnsCtx.ev, 1500)) continue;
        const uint8_t *r = DnsCtx.resp;
        size_t rl = DnsCtx.resp_len;
        if (((r[0] << 8) | r[1]) != id) continue;
        DnsCtx.waiting = false;
        if ((r[3] & 0x0F) != 0) return ST_NOT_FOUND;                                  /* NXDOMAIN etc. */
        int qd = (r[4] << 8) | r[5], an = (r[6] << 8) | r[7];
        size_t off = 12;
        for (int i = 0; i < qd; i++) off = SkipName(r, off, rl) + 4;
        for (int i = 0; i < an && off + 10 <= rl; i++) {
            off = SkipName(r, off, rl);
            if (off + 10 > rl) break;
            int type = (r[off] << 8) | r[off + 1], rdlen = (r[off + 8] << 8) | r[off + 9];
            off += 10;
            if (type == 1 && rdlen == 4 && off + 4 <= rl) {
                *ip = IP4(r[off], r[off + 1], r[off + 2], r[off + 3]);
                strlcpy(DnsCache[DnsNext].name, name, sizeof(DnsCache[0].name));
                DnsCache[DnsNext].ip = *ip;
                DnsNext = (DnsNext + 1) % 16;
                return ST_OK;
            }
            off += (size_t)rdlen;
        }
        return ST_NOT_FOUND;
    }
    DnsCtx.waiting = false;
    return ST_IO_ERROR;
}

/* ---- TCP ----------------------------------------------------------------------------------------------------------- */

#define MAX_SOCKS 8
#define SOCK_RX   32768
enum { S_CLOSED = 0, S_SYN_SENT, S_ESTAB };

typedef struct SOCK {
    bool     used;
    int      owner, state;
    uint32_t rip;
    uint16_t lport, rport, mss, peer_wnd;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    bool     fin_rcvd, reset;
    uint32_t rx_r, rx_w;
    KEVENT   ev;
    uint8_t  rx[SOCK_RX];
} SOCK;

static SOCK Socks[MAX_SOCKS];
static uint16_t NextPort = 49152;

#define SEQ_LT(a, b) ((int32_t)((a) - (b)) < 0)
#define SEQ_GE(a, b) ((int32_t)((a) - (b)) >= 0)

static void TcpSegment(SOCK *s, uint8_t flags, const void *data, size_t len, uint32_t seq)
{
    uint8_t seg[sizeof(TCPH) + 4 + 1460];
    TCPH *t = (TCPH *)seg;
    size_t hl = sizeof(TCPH) + ((flags & TH_SYN) ? 4 : 0);
    if (len > 1460) len = 1460;
    memset(t, 0, sizeof(*t));
    t->sport = Hs(s->lport); t->dport = Hs(s->rport);
    t->seq = Hl(seq); t->ack = (flags & TH_ACK) ? Hl(s->rcv_nxt) : 0;
    t->off = (uint8_t)((hl / 4) << 4); t->flags = flags;
    uint32_t free_space = SOCK_RX - (s->rx_w - s->rx_r);
    t->wnd = Hs(free_space > 65535 ? 65535 : (uint16_t)free_space);
    if (flags & TH_SYN) { seg[20] = 2; seg[21] = 4; seg[22] = 0x05; seg[23] = 0xB4; }       /* MSS 1460 */
    if (len) memcpy(seg + hl, data, len);
    t->csum = 0;
    t->csum = Fold(Sum(seg, hl + len, PseudoSum(MyIp, s->rip, 6, hl + len)));
    SendIp(6, s->rip, seg, hl + len);
}

static void TcpInput(const IPH *ip, const uint8_t *data, size_t len)
{
    if (len < sizeof(TCPH)) return;
    const TCPH *t = (const TCPH *)data;
    size_t hl = (size_t)(t->off >> 4) * 4;
    if (hl < sizeof(TCPH) || hl > len) return;
    const uint8_t *payload = data + hl;
    size_t plen = len - hl;
    uint16_t sport = Hs(t->sport), dport = Hs(t->dport);

    SOCK *s = 0;
    for (int i = 0; i < MAX_SOCKS; i++)
        if (Socks[i].used && Socks[i].rip == ip->src && Socks[i].rport == sport && Socks[i].lport == dport) s = &Socks[i];
    if (!s) return;

    uint32_t seq = Hl(t->seq), ack = Hl(t->ack);
    if (t->flags & TH_RST) { s->reset = true; s->state = S_CLOSED; KeSetEvent(&s->ev); return; }

    if (s->state == S_SYN_SENT) {
        if ((t->flags & (TH_SYN | TH_ACK)) == (TH_SYN | TH_ACK) && ack == s->snd_nxt) {
            s->rcv_nxt = seq + 1;
            s->snd_una = ack;
            s->peer_wnd = Hs(t->wnd);
            for (size_t o = sizeof(TCPH); o + 4 <= hl;) {                                 /* options: MSS */
                if (data[o] == 0) break;
                if (data[o] == 1) { o++; continue; }
                if (data[o] == 2 && data[o + 1] == 4) s->mss = (uint16_t)((data[o + 2] << 8) | data[o + 3]);
                o += data[o + 1] ? data[o + 1] : 1;
            }
            if (s->mss > 1460 || s->mss < 64) s->mss = 1460;
            s->state = S_ESTAB;
            TcpSegment(s, TH_ACK, 0, 0, s->snd_nxt);
            KeSetEvent(&s->ev);
        }
        return;
    }

    if (t->flags & TH_ACK) {
        if (SEQ_LT(s->snd_una, ack) && SEQ_GE(s->snd_nxt, ack)) s->snd_una = ack;
        s->peer_wnd = Hs(t->wnd);
    }

    bool need_ack = false;
    if (plen) {
        if (seq == s->rcv_nxt) {
            uint32_t space = SOCK_RX - (s->rx_w - s->rx_r);
            size_t take = plen < space ? plen : space;
            for (size_t i = 0; i < take; i++) s->rx[(s->rx_w + i) % SOCK_RX] = payload[i];
            s->rx_w += (uint32_t)take;
            s->rcv_nxt += (uint32_t)take;
        }
        need_ack = true;                                                                  /* also answers duplicates and gaps */
    }
    if ((t->flags & TH_FIN) && seq + (uint32_t)plen == s->rcv_nxt) {
        s->rcv_nxt++;
        s->fin_rcvd = true;
        need_ack = true;
    }
    if (need_ack) TcpSegment(s, TH_ACK, 0, 0, s->snd_nxt);
    KeSetEvent(&s->ev);
}

int SockConnect(uint32_t ip, uint16_t port, int owner, STATUS *err)
{
    STATUS dummy;
    if (!err) err = &dummy;
    if (!Up) { *err = ST_NO_MEDIA; return -1; }
    SOCK *s = 0;
    for (int i = 0; i < MAX_SOCKS && !s; i++) if (!Socks[i].used) s = &Socks[i];
    if (!s) { *err = ST_NO_MEMORY; return -1; }

    memset(s, 0, sizeof(*s));
    s->used = true; s->owner = owner; s->rip = ip; s->rport = port;
    s->lport = NextPort++; if (NextPort < 49152) NextPort = 49152;
    s->mss = 1460; s->peer_wnd = 1024;
    s->snd_una = (uint32_t)HalRandom64();
    s->snd_nxt = s->snd_una + 1;
    s->state = S_SYN_SENT;

    for (int tries = 0; tries < 5 && s->state == S_SYN_SENT && !s->reset; tries++) {
        KeClearEvent(&s->ev);
        TcpSegment(s, TH_SYN, 0, 0, s->snd_una);
        KeWaitEvent(&s->ev, 1000);
    }
    if (s->state != S_ESTAB) { *err = s->reset ? ST_NO_MEDIA : ST_IO_ERROR; s->used = false; return -1; }
    return (int)(s - Socks);
}

long SockSend(int h, const void *data, size_t len)
{
    if (h < 0 || h >= MAX_SOCKS || !Socks[h].used) return ST_INVALID;
    SOCK *s = &Socks[h];
    const uint8_t *p = data;
    size_t sent = 0;
    while (sent < len) {
        if (s->reset || s->state != S_ESTAB) return ST_IO_ERROR;
        size_t chunk = len - sent;
        if (chunk > s->mss) chunk = s->mss;
        if (s->peer_wnd && chunk > s->peer_wnd) chunk = s->peer_wnd;
        if (!s->peer_wnd) { KeSleepMs(50); s->peer_wnd = 1; continue; }                    /* zero window: probe */
        uint32_t seq = s->snd_nxt, end = seq + (uint32_t)chunk;
        s->snd_nxt = end;
        bool acked = false;
        for (int tries = 0; tries < 8 && !acked; tries++) {
            KeClearEvent(&s->ev);
            TcpSegment(s, TH_ACK | TH_PSH, p + sent, chunk, seq);
            uint64_t deadline = HalUptimeMs() + 600;
            while (!(acked = SEQ_GE(s->snd_una, end)) && !s->reset && HalUptimeMs() < deadline) {
                KeWaitEvent(&s->ev, 100);
                KeClearEvent(&s->ev);
            }
            if (s->reset) return ST_IO_ERROR;
        }
        if (!acked) return ST_IO_ERROR;
        sent += chunk;
    }
    return (long)sent;
}

long SockRecv(int h, void *buf, size_t cap, uint32_t timeout_ms)
{
    if (h < 0 || h >= MAX_SOCKS || !Socks[h].used) return ST_INVALID;
    SOCK *s = &Socks[h];
    uint64_t deadline = HalUptimeMs() + timeout_ms;
    while (s->rx_w == s->rx_r) {
        if (s->fin_rcvd || s->reset) return 0;
        int64_t left = (int64_t)(deadline - HalUptimeMs());
        if (left <= 0) return ST_END;
        KeClearEvent(&s->ev);
        if (s->rx_w != s->rx_r || s->fin_rcvd || s->reset) break;
        KeWaitEvent(&s->ev, (uint32_t)left);
    }
    uint32_t avail = s->rx_w - s->rx_r;
    size_t n = avail < cap ? avail : cap;
    uint8_t *o = buf;
    for (size_t i = 0; i < n; i++) o[i] = s->rx[(s->rx_r + i) % SOCK_RX];
    s->rx_r += (uint32_t)n;
    if (SOCK_RX - avail < 4096 && SOCK_RX - (s->rx_w - s->rx_r) >= 8192)               /* the window re-opened: tell the peer */
        TcpSegment(s, TH_ACK, 0, 0, s->snd_nxt);
    return (long)n;
}

void SockClose(int h)
{
    if (h < 0 || h >= MAX_SOCKS || !Socks[h].used) return;
    SOCK *s = &Socks[h];
    if (s->state == S_ESTAB && !s->reset) {
        uint32_t seq = s->snd_nxt;
        s->snd_nxt++;
        KeClearEvent(&s->ev);
        TcpSegment(s, TH_FIN | TH_ACK, 0, 0, seq);
        KeWaitEvent(&s->ev, 200);
    }
    s->used = false;
    s->state = S_CLOSED;
}

void SockCloseOwner(int pid)
{
    for (int i = 0; i < MAX_SOCKS; i++) if (Socks[i].used && Socks[i].owner == pid) SockClose(i);
}

/* ---- receive path and the poll thread ------------------------------------------------------------------------------------ */

static void Input(const uint8_t *f, size_t len)
{
    if (len < sizeof(ETH)) return;
    const ETH *e = (const ETH *)f;
    RxFrames++;

    if (e->type == Hs(0x0806) && len >= sizeof(ETH) + sizeof(ARP)) {
        const ARP *a = (const ARP *)(e + 1);
        if (a->tpa == MyIp || a->spa == Gw) ArpSet(a->spa, a->sha);
        if (Hs(a->op) == 1 && a->tpa == MyIp) SendArp(2, a->sha, a->spa, a->sha);
        KeSetEvent(&ArpEv);
        return;
    }
    if (e->type != Hs(0x0800) || len < sizeof(ETH) + sizeof(IPH)) return;

    const IPH *ip = (const IPH *)(e + 1);
    size_t ihl = (size_t)(ip->vhl & 0x0F) * 4, total = Hs(ip->len);
    if ((ip->vhl >> 4) != 4 || ihl < sizeof(IPH) || total > len - sizeof(ETH) || total < ihl) return;
    if (MyIp && ip->dst != MyIp && ip->dst != 0xFFFFFFFFu && ip->dst != (MyIp | ~Mask)) return;   /* MyIp == 0 while DHCP runs */
    if (Hs(ip->frag) & 0x3FFF) return;                                                    /* fragments are not supported */

    const uint8_t *payload = (const uint8_t *)ip + ihl;
    size_t plen = total - ihl;
    switch (ip->proto) {
    case 1:  IcmpInput(ip, payload, plen); break;
    case 6:  TcpInput(ip, payload, plen); break;
    case 17: UdpInput(payload, plen); break;
    }
}

static void NetThread(void *arg)
{
    (void)arg;
    for (;;) {
        size_t len;
        const uint8_t *f;
        for (int n = 0; n < 32 && (f = E1000Poll(&len)); n++) {
            Input(f, len);
            E1000RxDone();
        }
        KeSleepMs(1);
    }
}

void NetInit(void)
{
    if (!E1000Init()) { KeLog("net", "no supported network adapter"); return; }
    Up = true;
    KeCreateThread("net", NetThread, 0, 0);
    KeLog("net", "static fallback 10.0.2.15/24 gw 10.0.2.2 dns 10.0.2.3; asking DHCP");
    KeCreateThread("dhcp", DhcpThread, 0, 0);
}
