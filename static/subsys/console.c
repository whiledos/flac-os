/*
 * Con: console subsystem - key input from the keyboard and serial devices
 * (through IRPs) and a zsh-flavoured line editor: history, Tab completion,
 * Ctrl-A/E/U/K/W/L/D.
 */
#include "con.h"
#include "io.h"
#include "ke.h"
#include "rtl.h"

#define HIST_MAX 128
#define LINE_MAX 256

static DEVICE_OBJECT *KbdDev, *SerialDev;
static char History[HIST_MAX][LINE_MAX];
static int  HistCount;
static CON_COMPLETER Completer;

void ConInitialize(void)
{
    OBJECT *o;
    if (ST_SUCCESS(ObLookup("\\Device\\Keyboard0", &o))) KbdDev = (DEVICE_OBJECT *)o;
    if (ST_SUCCESS(ObLookup("\\Device\\Serial0", &o))) SerialDev = (DEVICE_OBJECT *)o;
}

static int ReadFrom(DEVICE_OBJECT *dev)
{
    int32_t key;
    if (!dev) return -1;
    return ST_SUCCESS(IoReadWrite(dev, IRP_MJ_READ, 0, &key, sizeof(key))) ? key : -1;
}

int ConPollKey(void)
{
    int k = ReadFrom(KbdDev);
    return k >= 0 ? k : ReadFrom(SerialDev);
}

int ConReadKey(void)
{
    int k = ConPollKey();
    if (k >= 0) return k;
    HalFbShowCursor(true);
    while ((k = ConPollKey()) < 0) KeWaitEvent(&HalInputEvent, 20);   /* serial has no IRQ: poll every 20 ms */
    HalFbShowCursor(false);
    return k;
}

void ConClear(void) { KePrint("\x1b[2J\x1b[H"); }
void ConSetCompleter(CON_COMPLETER c) { Completer = c; }

/* ---- history ------------------------------------------------------------------- */

void ConHistoryAdd(const char *line)
{
    if (!line[0]) return;
    if (HistCount && !strcmp(History[(HistCount - 1) % HIST_MAX], line)) return;
    strlcpy(History[HistCount++ % HIST_MAX], line, LINE_MAX);
}

void ConHistoryReplaceLast(const char *line)
{
    if (HistCount) strlcpy(History[(HistCount - 1) % HIST_MAX], line, LINE_MAX);
}

int ConHistoryCount(void) { return HistCount; }

const char *ConHistoryGet(int i)
{
    if (i < 0 || i >= HistCount || i < HistCount - HIST_MAX) return 0;
    return History[i % HIST_MAX];
}

/* ---- line editor ----------------------------------------------------------------- */

static void Emit(const char *s, size_t n) { KeDebugWrite(s, n); }
static void Back(size_t n) { while (n--) Emit("\b", 1); }
static void Spaces(size_t n) { while (n--) Emit(" ", 1); }

/* Repaints the line after an edit. The cursor was at oldpos with oldlen
 * characters on screen; afterwards it sits at newpos. */
static void Refresh(const char *buf, size_t len, size_t oldpos, size_t oldlen, size_t newpos)
{
    Back(oldpos);
    Emit(buf, len);
    if (oldlen > len) { Spaces(oldlen - len); Back(oldlen - len); }
    Back(len - newpos);
}

static void SetLine(char *buf, size_t *len, size_t *pos, const char *text)
{
    size_t oldlen = *len, oldpos = *pos;
    size_t n = strlcpy(buf, text, LINE_MAX);
    if (n >= LINE_MAX) n = LINE_MAX - 1;
    *len = *pos = n;
    Refresh(buf, n, oldpos, oldlen, n);
}

static void Replace(char *buf, size_t cap, size_t *len, size_t *pos, size_t from, const char *text)
{
    size_t tl = strlen(text);
    size_t oldlen = *len, oldpos = *pos;
    char tail[LINE_MAX];
    strlcpy(tail, buf + oldpos, sizeof(tail));
    size_t taillen = strlen(tail);
    if (from + tl + taillen + 1 > cap) return;
    memcpy(buf + from, text, tl);
    memcpy(buf + from + tl, tail, taillen + 1);
    *len = from + tl + taillen;
    *pos = from + tl;
    Refresh(buf, *len, oldpos, oldlen, *pos);
}

static void ShowCandidates(char *cands, int n)
{
    char *list[64];
    int count = 0;
    size_t maxw = 0;
    for (char *p = cands; *p && count < 64;) {
        list[count++] = p;
        char *e = strchr(p, '\n');
        size_t w = e ? (size_t)(e - p) : strlen(p);
        if (w > maxw) maxw = w;
        if (!e) break;
        *e = 0;
        p = e + 1;
    }
    (void)n;
    size_t cols = HalFbReady() ? HalFbCols() : 80;
    size_t colw = maxw + 2;
    size_t per = colw ? cols / colw : 1;
    if (per < 1) per = 1;
    size_t rows = ((size_t)count + per - 1) / per;

    Emit("\n", 1);
    for (size_t r = 0; r < rows; r++) {
        for (size_t c = 0; c < per; c++) {
            size_t i = c * rows + r;
            if (i >= (size_t)count) continue;
            size_t w = strlen(list[i]);
            Emit(list[i], w);
            if (c + 1 < per && (c + 1) * rows + r < (size_t)count) Spaces(colw - w);
        }
        Emit("\n", 1);
    }
}

static void DoComplete(const char *prompt, char *buf, size_t cap, size_t *len, size_t *pos)
{
    static char cands[4096];
    size_t ws = 0;
    int n = Completer(buf, *pos, cands, sizeof(cands), &ws);
    if (n <= 0 || ws > *pos) return;

    /* longest common prefix of all candidates */
    char lcp[LINE_MAX];
    lcp[0] = 0;
    bool first = true;
    for (char *p = cands; *p;) {
        char *e = strchr(p, '\n');
        size_t w = e ? (size_t)(e - p) : strlen(p);
        if (first) {
            if (w >= sizeof(lcp)) w = sizeof(lcp) - 1;
            memcpy(lcp, p, w);
            lcp[w] = 0;
            first = false;
        } else {
            size_t i = 0;
            while (lcp[i] && i < w && lcp[i] == p[i]) i++;
            lcp[i] = 0;
        }
        if (!e) break;
        p = e + 1;
    }

    size_t wordlen = *pos - ws;
    if (n == 1) {
        size_t l = strlen(lcp);
        if (l + 2 < sizeof(lcp) && (l == 0 || lcp[l - 1] != '/')) { lcp[l] = ' '; lcp[l + 1] = 0; }
        Replace(buf, cap, len, pos, ws, lcp);
        return;
    }
    if (strlen(lcp) > wordlen) {
        Replace(buf, cap, len, pos, ws, lcp);
        return;
    }
    ShowCandidates(cands, n);
    Emit(prompt, strlen(prompt));
    Emit(buf, *len);
    Back(*len - *pos);
}

int ConReadLine(const char *prompt, char *buf, size_t cap)
{
    if (cap > LINE_MAX) cap = LINE_MAX;
    size_t len = 0, pos = 0;
    int hist = HistCount;
    buf[0] = 0;
    Emit(prompt, strlen(prompt));

    for (;;) {
        int k = ConReadKey();

        if (k == '\n') {
            Emit("\n", 1);
            ConHistoryAdd(buf);
            return (int)len;
        } else if (k == 3) {                              /* Ctrl-C */
            Emit("^C\n", 3);
            buf[0] = 0;
            return 0;
        } else if (k == 4) {                              /* Ctrl-D */
            if (!len) { Emit("\n", 1); return -1; }
            if (pos < len) {
                size_t ol = len;
                memmove(buf + pos, buf + pos + 1, len - pos);
                len--;
                Refresh(buf, len, pos, ol, pos);
            }
        } else if (k == '\b') {
            if (!pos) continue;
            size_t ol = len, op = pos;
            memmove(buf + pos - 1, buf + pos, len - pos + 1);
            pos--; len--;
            Refresh(buf, len, op, ol, pos);
        } else if (k == KEY_DELETE) {
            if (pos >= len) continue;
            size_t ol = len;
            memmove(buf + pos, buf + pos + 1, len - pos);
            len--;
            Refresh(buf, len, pos, ol, pos);
        } else if (k == KEY_LEFT) {
            if (pos) { pos--; Back(1); }
        } else if (k == KEY_RIGHT) {
            if (pos < len) { Emit(buf + pos, 1); pos++; }
        } else if (k == KEY_HOME || k == 1) {             /* Ctrl-A */
            Back(pos); pos = 0;
        } else if (k == KEY_END || k == 5) {              /* Ctrl-E */
            Emit(buf + pos, len - pos); pos = len;
        } else if (k == 21) {                             /* Ctrl-U: kill to start */
            size_t ol = len, op = pos;
            memmove(buf, buf + pos, len - pos + 1);
            len -= pos; pos = 0;
            Refresh(buf, len, op, ol, 0);
        } else if (k == 11) {                             /* Ctrl-K: kill to end */
            size_t ol = len;
            buf[pos] = 0; len = pos;
            Refresh(buf, len, pos, ol, pos);
        } else if (k == 23) {                             /* Ctrl-W: kill word */
            size_t s = pos;
            while (s && buf[s - 1] == ' ') s--;
            while (s && buf[s - 1] != ' ') s--;
            size_t ol = len, op = pos;
            memmove(buf + s, buf + pos, len - pos + 1);
            len -= pos - s; pos = s;
            Refresh(buf, len, op, ol, pos);
        } else if (k == 12) {                             /* Ctrl-L: clear screen */
            ConClear();
            Emit(prompt, strlen(prompt));
            Emit(buf, len);
            Back(len - pos);
        } else if (k == '\t') {
            if (Completer) DoComplete(prompt, buf, cap, &len, &pos);
        } else if (k == KEY_UP) {
            int oldest = HistCount > HIST_MAX ? HistCount - HIST_MAX : 0;
            if (hist > oldest) SetLine(buf, &len, &pos, History[--hist % HIST_MAX]);
        } else if (k == KEY_DOWN) {
            if (hist < HistCount) {
                hist++;
                SetLine(buf, &len, &pos, hist == HistCount ? "" : History[hist % HIST_MAX]);
            }
        } else if (k >= 0x20 && k < 0x7F) {
            if (len + 1 >= cap) continue;
            memmove(buf + pos + 1, buf + pos, len - pos + 1);
            buf[pos] = (char)k;
            len++;
            if (pos == len - 1) {
                Emit(buf + pos, 1);
                pos++;
            } else {
                size_t op = pos;
                pos++;
                Refresh(buf, len, op, len - 1, pos);
            }
        }
    }
}
