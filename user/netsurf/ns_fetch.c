/*
 * The http and https fetchers of the FlacOS NetSurf port: HTTP/1.1 over the kernel's sockets (vnet_*) and the TLS
 * client with certificate verification (vtls_*). One connection per request (Connection: close), chunked bodies,
 * redirects handed to NetSurf's core. Connecting and the TLS handshake block; the transfer itself is polled.
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdbool.h>

#include "utils/config.h"
#include "utils/errors.h"
#include "utils/log.h"
#include "utils/nsurl.h"
#include "utils/messages.h"
#include "utils/useragent.h"
#include "netsurf/misc.h"
#include "netsurf/cookie_db.h"
#include "content/fetch.h"
#include "content/urldb.h"
#include "content/fetchers.h"

#include <zlib.h>

#include "vgui.h"

enum { ST_NEW, ST_RECV_HEADERS, ST_BODY, ST_DONE };

struct vfetch {
    struct fetch *parent;
    nsurl *url;
    bool only_2xx, aborted, zombie;
    char *post;                                  /* urlencoded body, or NULL */
    char *headers[16];
    int nheaders;
    int state, sock;
    void *tls;
    uint8_t *hdr;                                /* header block under construction */
    size_t hdr_len, hdr_cap;
    long http_code;
    long content_length;                         /* -1 unknown */
    bool chunked;
    long chunk_left;                             /* bytes left in the current chunk, -1 when a size line is expected */
    char chunk_line[24];
    int chunk_line_len;
    long body_seen;
    char *location;
    bool sent_headers;
    bool gz, zinit;                              /* Content-Encoding: gzip, inflated before it goes to the core */
    z_stream zs;
    bool released;                               /* taken out of the core's fetch ring (frees a slot for queued fetches) */
    struct vfetch *next;
};

static struct vfetch *Active;
static bool Polling;

static bool Initialise(lwc_string *scheme) { (void)scheme; return true; }
static void Finalise(lwc_string *scheme) { (void)scheme; }

static bool Acceptable(const nsurl *url) { (void)url; return true; }

static void *Setup(struct fetch *parent, nsurl *url, bool only_2xx, bool downgrade_tls, const char *post_urlenc,
                   const struct fetch_multipart_data *post_multipart, const char **headers)
{
    (void)downgrade_tls; (void)post_multipart;
    struct vfetch *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->parent = parent;
    f->url = nsurl_ref(url);
    f->only_2xx = only_2xx;
    f->sock = -1;
    f->content_length = -1;
    f->chunk_left = -1;
    if (post_urlenc) f->post = strdup(post_urlenc);
    for (int i = 0; headers && headers[i] && f->nheaders < 16; i++) f->headers[f->nheaders++] = strdup(headers[i]);
    return f;
}

static bool Start(void *handle)
{
    struct vfetch *f = handle;
    f->next = Active;
    Active = f;
    return true;
}

static void CloseConn(struct vfetch *f)
{
    if (f->tls) { vtls_close(f->tls); f->tls = NULL; }
    if (f->sock >= 0) { vnet_close(f->sock); f->sock = -1; }
}

/* The core counts a fetch against its limits until the fetcher says it is finished; without this the queue stalls. */
static void Release(struct vfetch *f)
{
    if (f->released) return;
    f->released = true;
    fetch_remove_from_queues(f->parent);
}

static void Abort(void *handle)
{
    struct vfetch *f = handle;
    f->aborted = true;
    CloseConn(f);
}

static void Unlink(struct vfetch *f)
{
    for (struct vfetch **pp = &Active; *pp; pp = &(*pp)->next)
        if (*pp == f) { *pp = f->next; break; }
}

static void Free(void *handle)
{
    struct vfetch *f = handle;
    Release(f);
    if (Polling) { f->zombie = true; f->aborted = true; CloseConn(f); return; }       /* released after the poll loop */
    Unlink(f);
    CloseConn(f);
    nsurl_unref(f->url);
    for (int i = 0; i < f->nheaders; i++) free(f->headers[i]);
    if (f->zinit) inflateEnd(&f->zs);
    free(f);
}

static void Fail(struct vfetch *f, const char *why)
{
    fetch_msg msg;
    msg.type = FETCH_ERROR;
    msg.data.error = why;
    CloseConn(f);
    Release(f);
    f->state = ST_DONE;
    if (!f->aborted) fetch_send_callback(&msg, f->parent);
}

/* Resolves, connects, runs TLS if needed and sends the request. */
static bool Connect(struct vfetch *f)
{
    lwc_string *scheme_s = nsurl_get_component(f->url, NSURL_SCHEME), *host_s = nsurl_get_component(f->url, NSURL_HOST);
    lwc_string *port_s = nsurl_get_component(f->url, NSURL_PORT);
    if (!host_s) { Fail(f, "no host in the address"); return false; }
    bool https = scheme_s && lwc_string_length(scheme_s) == 5;
    char host[256];
    snprintf(host, sizeof(host), "%.*s", (int)lwc_string_length(host_s), lwc_string_data(host_s));
    int port = https ? 443 : 80;
    if (port_s) port = atoi(lwc_string_data(port_s));
    if (scheme_s) lwc_string_unref(scheme_s);
    lwc_string_unref(host_s);
    if (port_s) lwc_string_unref(port_s);

    uint32_t ip = 0;
    if (vnet_resolve(host, &ip) < 0) { Fail(f, "the host name could not be resolved"); return false; }
    f->sock = vnet_connect(ip, port);
    if (f->sock < 0) { Fail(f, "the server did not accept the connection"); return false; }
    if (https) {
        f->tls = vtls_open(f->sock, host, 0);
        if (!f->tls) {
            char msg[200];
            snprintf(msg, sizeof(msg), "%s%s", vtls_cert_failure() ? "the server's certificate was rejected: " : "TLS: ", vtls_error());
            Fail(f, msg);
            return false;
        }
    }

    char *path = NULL;
    size_t plen = 0;
    nsurl_get(f->url, NSURL_PATH | NSURL_QUERY, &path, &plen);
    char hostport[300];
    if (port_s || (https ? port != 443 : port != 80)) snprintf(hostport, sizeof(hostport), "%s:%d", host, port);
    else snprintf(hostport, sizeof(hostport), "%s", host);

    char *cookie = urldb_get_cookie(f->url, true);
    size_t cap = 2048 + (f->post ? strlen(f->post) : 0) + (cookie ? strlen(cookie) : 0);
    for (int i = 0; i < f->nheaders; i++) cap += strlen(f->headers[i]) + 2;
    char *req = malloc(cap);
    int n = snprintf(req, cap, "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nAccept-Encoding: gzip\r\nConnection: close\r\n",
                     f->post ? "POST" : "GET", path && plen ? path : "/", hostport, user_agent_string());
    for (int i = 0; i < f->nheaders; i++) {
        if (!strncasecmp(f->headers[i], "Host:", 5) || !strncasecmp(f->headers[i], "Connection:", 11) || !strncasecmp(f->headers[i], "User-Agent:", 11) ||
            !strncasecmp(f->headers[i], "Accept-Encoding:", 16)) continue;
        n += snprintf(req + n, cap - n, "%s\r\n", f->headers[i]);
    }
    if (cookie && cookie[0]) n += snprintf(req + n, cap - n, "Cookie: %s\r\n", cookie);       /* urldb returns only "a=b; c=d" */
    if (f->post) n += snprintf(req + n, cap - n, "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %zu\r\n\r\n%s", strlen(f->post), f->post);
    else n += snprintf(req + n, cap - n, "\r\n");
    free(path); free(cookie);
    long sent = f->tls ? vtls_send(f->tls, req, (size_t)n) : vnet_send(f->sock, req, (size_t)n);
    free(req);
    if (sent < 0) { Fail(f, "the request could not be sent"); return false; }
    f->state = ST_RECV_HEADERS;
    return true;
}

static long Recv(struct vfetch *f, void *buf, size_t n)
{
    return f->tls ? vtls_recv(f->tls, buf, n, 0) : vnet_recv(f->sock, buf, n, 0);
}

static void Finished(struct vfetch *f)
{
    fetch_msg msg;
    msg.type = FETCH_FINISHED;
    CloseConn(f);
    Release(f);
    f->state = ST_DONE;
    if (!f->aborted) fetch_send_callback(&msg, f->parent);
}

static void Emit(struct vfetch *f, const uint8_t *data, size_t len)
{
    if (!len || f->aborted) return;
    fetch_msg msg;
    msg.type = FETCH_DATA;
    msg.data.header_or_data.buf = data;
    msg.data.header_or_data.len = len;
    fetch_send_callback(&msg, f->parent);
}

/* Body bytes as they came off the wire: inflated first when the server compressed them. */
static void SendData(struct vfetch *f, const uint8_t *data, size_t len)
{
    if (!f->gz) { Emit(f, data, len); return; }
    if (!f->zinit) {
        memset(&f->zs, 0, sizeof(f->zs));
        if (inflateInit2(&f->zs, 15 + 16) != Z_OK) { Fail(f, "gzip: out of memory"); return; }
        f->zinit = true;
    }
    uint8_t out[16384];
    f->zs.next_in = (Bytef *)data;
    f->zs.avail_in = (uInt)len;
    while (f->zs.avail_in && !f->aborted) {
        f->zs.next_out = out;
        f->zs.avail_out = sizeof(out);
        int r = inflate(&f->zs, Z_NO_FLUSH);
        Emit(f, out, sizeof(out) - f->zs.avail_out);
        if (r == Z_STREAM_END) break;
        if (r != Z_OK && r != Z_BUF_ERROR) { Fail(f, "the compressed data is damaged"); return; }
        if (r == Z_BUF_ERROR) break;
    }
}

/* The status line and header lines are in hdr[0..end): report them, then decide what the response is. */
static void ProcessHeaders(struct vfetch *f, size_t end)
{
    char *p = (char *)f->hdr;
    if (end < 12 || strncmp(p, "HTTP/", 5)) { Fail(f, "the server sent an invalid response"); return; }
    f->http_code = atol(p + 9);
    fetch_set_http_code(f->parent, f->http_code);
    for (size_t i = 0; i + 20 < end; i++)
        if ((i == 0 || p[i - 1] == '\n') && !strncasecmp(p + i, "Content-Encoding:", 17)) {
            const char *v = p + i + 17;
            while (*v == ' ') v++;
            if (!strncasecmp(v, "gzip", 4) || !strncasecmp(v, "x-gzip", 6)) f->gz = true;
        }
    size_t pos = 0;
    while (pos < end && !f->aborted) {
        size_t e = pos;
        while (e + 1 < end && !(p[e] == '\r' && p[e + 1] == '\n')) e++;
        size_t linelen = e + 2 - pos;                                       /* including CRLF */
        const char *line = p + pos;
        if (pos > 0 && linelen > 2) {                                       /* header lines, not the status line or the blank line */
            fetch_msg m;
            m.type = FETCH_HEADER;
            m.data.header_or_data.buf = (const uint8_t *)line;
            m.data.header_or_data.len = linelen;
            bool coded = f->gz && (!strncasecmp(line, "Content-Encoding:", 17) || !strncasecmp(line, "Content-Length:", 15));
            if (!coded) fetch_send_callback(&m, f->parent);                  /* the core must not see the size of the compressed form */
            if (f->aborted) return;
            const char *v = line;
            #define HDR(name) (linelen > sizeof(name) && !strncasecmp(line, name, sizeof(name) - 1))
            if (HDR("Location:")) { v += 9; while (*v == ' ' || *v == '\t') v++; free(f->location); f->location = strndup(v, (size_t)(line + linelen - 2 - v)); }
            else if (HDR("Content-Length:")) { v += 15; f->content_length = atol(v); }
            else if (HDR("Transfer-Encoding:")) { if (strcasestr(line, "chunked")) f->chunked = true; }
            else if (HDR("Set-Cookie:")) { v += 11; while (*v == ' ' || *v == '\t') v++; char *c = strndup(v, (size_t)(line + linelen - 2 - v)); fetch_set_cookie(f->parent, c); free(c); }
            #undef HDR
        }
        pos += linelen;
        if (linelen == 2) break;                                            /* the blank line ends the headers */
    }
    if (f->aborted) return;
    fetch_msg m;
    if (f->http_code == 304) { m.type = FETCH_NOTMODIFIED; CloseConn(f); Release(f); f->state = ST_DONE; fetch_send_callback(&m, f->parent); return; }
    if (f->http_code >= 300 && f->http_code < 400 && f->location) {
        m.type = FETCH_REDIRECT; m.data.redirect = f->location;
        CloseConn(f); Release(f); f->state = ST_DONE; fetch_send_callback(&m, f->parent); return;
    }
    if (f->http_code == 401) {
        m.type = FETCH_AUTH; m.data.auth.realm = "";
        CloseConn(f); Release(f); f->state = ST_DONE; fetch_send_callback(&m, f->parent); return;
    }
    if (f->only_2xx && (f->http_code < 200 || f->http_code > 299)) { Fail(f, messages_get("Not2xx")); return; }
    f->state = ST_BODY;
    if (f->content_length == 0 && !f->chunked) { Finished(f); return; }
    /* the part of the buffer after the headers is body */
    size_t body = end;
    if (body < f->hdr_len) {
        size_t extra = f->hdr_len - body;
        memmove(f->hdr, f->hdr + body, extra);
        f->hdr_len = extra;
    } else f->hdr_len = 0;
}

/* Decodes a chunked body incrementally. */
static void FeedChunked(struct vfetch *f, const uint8_t *d, size_t n)
{
    while (n && f->state == ST_BODY && !f->aborted) {
        if (f->chunk_left < 0) {                                            /* a chunk-size line */
            char c = (char)*d++; n--;
            if (c == '\n') {
                f->chunk_line[f->chunk_line_len] = 0;
                long sz = strtol(f->chunk_line, NULL, 16);
                f->chunk_line_len = 0;
                if (f->chunk_line[0] == 0) continue;                        /* the CRLF after a chunk */
                if (sz == 0) { Finished(f); return; }
                f->chunk_left = sz;
            } else if (c != '\r' && f->chunk_line_len < (int)sizeof(f->chunk_line) - 1) f->chunk_line[f->chunk_line_len++] = c;
            continue;
        }
        size_t take = (size_t)f->chunk_left < n ? (size_t)f->chunk_left : n;
        SendData(f, d, take);
        d += take; n -= take; f->chunk_left -= (long)take;
        if (f->chunk_left == 0) f->chunk_left = -1;                          /* then the CRLF and the next size line */
    }
}

static void Step(struct vfetch *f)
{
    if (f->aborted || f->state == ST_DONE) return;
    if (f->state == ST_NEW) { Connect(f); return; }
    uint8_t buf[8192];
    for (int round = 0; round < 8 && !f->aborted && f->state != ST_DONE; round++) {
        long n = Recv(f, buf, sizeof(buf));
        if (n == -12) return;                                               /* nothing yet */
        if (n < 0) { if (f->state == ST_BODY && f->content_length < 0 && !f->chunked) Finished(f); else Fail(f, "the connection was lost"); return; }
        if (n == 0) {                                                       /* the server closed the connection */
            if (f->state == ST_RECV_HEADERS) Fail(f, "the server closed the connection without answering");
            else Finished(f);
            return;
        }
        if (f->state == ST_RECV_HEADERS) {
            if (f->hdr_len + (size_t)n + 1 > f->hdr_cap) { f->hdr_cap = (f->hdr_len + (size_t)n + 1) * 2; f->hdr = realloc(f->hdr, f->hdr_cap); }
            memcpy(f->hdr + f->hdr_len, buf, (size_t)n);
            f->hdr_len += (size_t)n;
            f->hdr[f->hdr_len] = 0;
            char *end = strstr((char *)f->hdr, "\r\n\r\n");
            if (!end) { if (f->hdr_len > 65536) Fail(f, "the response headers are too large"); continue; }
            size_t header_end = (size_t)(end - (char *)f->hdr) + 4;
            ProcessHeaders(f, header_end);
            if (f->state == ST_BODY && f->hdr_len) {
                if (f->chunked) FeedChunked(f, f->hdr, f->hdr_len);
                else { SendData(f, f->hdr, f->hdr_len); f->body_seen += (long)f->hdr_len; }
                f->hdr_len = 0;
                if (f->state == ST_BODY && !f->chunked && f->content_length >= 0 && f->body_seen >= f->content_length) Finished(f);
            }
        } else if (f->state == ST_BODY) {
            if (f->chunked) FeedChunked(f, buf, (size_t)n);
            else {
                SendData(f, buf, (size_t)n);
                f->body_seen += n;
                if (f->content_length >= 0 && f->body_seen >= f->content_length) Finished(f);
            }
        }
    }
}

static void Poll(lwc_string *scheme)
{
    (void)scheme;
    Polling = true;
    int budget = 1;                                                         /* one new connection per poll: connecting blocks */
    for (struct vfetch *f = Active, *next; f; f = next) {
        next = f->next;
        if (f->state == ST_NEW && budget-- <= 0) continue;
        if (!f->zombie) Step(f);
    }
    Polling = false;
    for (struct vfetch *f = Active, *next; f; f = next) {                    /* release what the core freed during the loop */
        next = f->next;
        if (f->zombie) Free(f);
    }
}

static int Fdset(lwc_string *scheme, fd_set *r, fd_set *w, fd_set *e) { (void)scheme; (void)r; (void)w; (void)e; return -1; }

/* true while any transfer is in progress (the main loop polls faster then) */
bool vfetch_busy(void)
{
    for (struct vfetch *f = Active; f; f = f->next)
        if (f->state != ST_DONE && !f->zombie) return true;       /* the core may keep a finished fetch around for a while */
    return false;
}

/* ---- the flac: scheme: pages the browser builds itself (bookmarks, history), see ns_flac_page in ns.c --------------------------- */

struct lfetch {
    struct fetch *parent;
    nsurl *url;
    bool done, zombie, released;
    struct lfetch *next;
};

static struct lfetch *LActive;
static bool LPolling;
char *ns_flac_page(const char *what, const char **redirect);

static void *LSetup(struct fetch *parent, nsurl *url, bool only_2xx, bool downgrade_tls, const char *post_urlenc,
                    const struct fetch_multipart_data *post_multipart, const char **headers)
{
    (void)only_2xx; (void)downgrade_tls; (void)post_urlenc; (void)post_multipart; (void)headers;
    struct lfetch *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->parent = parent;
    f->url = nsurl_ref(url);
    return f;
}

static bool LStart(void *h) { struct lfetch *f = h; f->next = LActive; LActive = f; return true; }

static void LRelease(struct lfetch *f)
{
    if (f->released) return;
    f->released = true;
    fetch_remove_from_queues(f->parent);
}

static void LAbort(void *h) { struct lfetch *f = h; f->done = true; LRelease(f); }

static void LFree(void *h)
{
    struct lfetch *f = h;
    LRelease(f);
    if (LPolling) { f->zombie = true; return; }
    for (struct lfetch **pp = &LActive; *pp; pp = &(*pp)->next)
        if (*pp == f) { *pp = f->next; break; }
    nsurl_unref(f->url);
    free(f);
}

static void LPoll(lwc_string *scheme)
{
    (void)scheme;
    LPolling = true;
    for (struct lfetch *f = LActive, *next; f; f = next) {
        next = f->next;
        if (f->done || f->zombie) continue;
        f->done = true;
        const char *u = nsurl_access(f->url), *redirect = NULL;
        char *html = ns_flac_page(!strncmp(u, "flac:", 5) ? u + 5 : u, &redirect);
        LRelease(f);
        fetch_msg m;
        if (redirect) {
            m.type = FETCH_REDIRECT;
            m.data.redirect = redirect;
            fetch_send_callback(&m, f->parent);
            free(html);
            continue;
        }
        static const char type[] = "Content-Type: text/html; charset=utf-8\r\n";
        fetch_set_http_code(f->parent, 200);
        m.type = FETCH_HEADER;
        m.data.header_or_data.buf = (const uint8_t *)type;
        m.data.header_or_data.len = sizeof(type) - 1;
        fetch_send_callback(&m, f->parent);
        m.type = FETCH_DATA;
        m.data.header_or_data.buf = (const uint8_t *)html;
        m.data.header_or_data.len = strlen(html);
        fetch_send_callback(&m, f->parent);
        m.type = FETCH_FINISHED;
        fetch_send_callback(&m, f->parent);
        free(html);
    }
    LPolling = false;
    for (struct lfetch *f = LActive, *next; f; f = next) {            /* freed by the core while we were polling */
        next = f->next;
        if (f->zombie) LFree(f);
    }
}

nserror vfetch_register(void)
{
    static const struct fetcher_operation_table lops = {
        .initialise = Initialise, .acceptable = Acceptable, .setup = LSetup, .start = LStart, .abort = LAbort,
        .free = LFree, .poll = LPoll, .fdset = Fdset, .finalise = Finalise,
    };
    lwc_string *flac;
    if (lwc_intern_string("flac", 4, &flac) != lwc_error_ok) return NSERROR_NOMEM;
    nserror lerr = fetcher_add(flac, &lops);
    if (lerr != NSERROR_OK) return lerr;

    static const struct fetcher_operation_table ops = {
        .initialise = Initialise, .acceptable = Acceptable, .setup = Setup, .start = Start, .abort = Abort,
        .free = Free, .poll = Poll, .fdset = Fdset, .finalise = Finalise,
    };
    static const char *const schemes[] = { "http", "https" };
    for (int i = 0; i < 2; i++) {
        lwc_string *s;
        if (lwc_intern_string(schemes[i], strlen(schemes[i]), &s) != lwc_error_ok) return NSERROR_NOMEM;
        nserror err = fetcher_add(s, &ops);
        if (err != NSERROR_OK) return err;
    }
    return NSERROR_OK;
}
