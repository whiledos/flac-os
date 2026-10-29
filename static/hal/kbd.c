/*
 * Hal: i8042 controller - PS/2 keyboard (scancode set 1, US layout) and PS/2 mouse
 * (with the IntelliMouse wheel extension). Both are interrupt driven: the IRQ
 * handlers fill ring buffers and signal HalInputEvent.
 */
#include "hal.h"
#include "rtl.h"

static const char Normal[0x3B] = {
    0, 27, '1','2','3','4','5','6','7','8','9','0','-','=', '\b', '\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0,
    '\\','z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' ', 0
};

static const char Shifted[0x3B] = {
    0, 27, '!','@','#','$','%','^','&','*','(',')','_','+', '\b', '\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0,
    '|','Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' ', 0
};

_Static_assert(sizeof(Normal) == 0x3B, "scancode table size");

KEVENT HalInputEvent = { false, true };

static bool Shift, Ctrl, Alt, Super, Caps, E0;

static uint32_t Mods(void)
{
    return (Shift ? HAL_MOD_SHIFT : 0) | (Ctrl ? HAL_MOD_CTRL : 0) | (Alt ? HAL_MOD_ALT : 0) | (Super ? HAL_MOD_SUPER : 0);
}

/* ---- keyboard ring ---------------------------------------------------------------- */

#define KQ_SIZE 128
static volatile uint32_t KQ[KQ_SIZE];
static volatile uint32_t KqHead, KqTail;

static void KqPush(int key)
{
    uint32_t next = (KqHead + 1) % KQ_SIZE;
    if (next == KqTail) return;
    KQ[KqHead] = (uint32_t)key | (Mods() << 16);
    KqHead = next;
}

static void Translate(uint8_t sc)
{
    bool release = sc & 0x80;
    sc &= 0x7F;

    if (E0) {
        E0 = false;
        if (sc == 0x1D) { Ctrl = !release; return; }
        if (sc == 0x38) { Alt = !release; return; }
        if (sc == 0x5B || sc == 0x5C) { Super = !release; if (!release) KqPush(KEY_SUPER); return; }
        if (release) return;
        switch (sc) {
        case 0x48: KqPush(KEY_UP); break;
        case 0x50: KqPush(KEY_DOWN); break;
        case 0x4B: KqPush(KEY_LEFT); break;
        case 0x4D: KqPush(KEY_RIGHT); break;
        case 0x47: KqPush(KEY_HOME); break;
        case 0x4F: KqPush(KEY_END); break;
        case 0x53: KqPush(KEY_DELETE); break;
        case 0x49: KqPush(KEY_PGUP); break;
        case 0x51: KqPush(KEY_PGDN); break;
        case 0x1C: KqPush('\n'); break;
        case 0x35: KqPush('/'); break;
        }
        return;
    }

    switch (sc) {
    case 0x2A: case 0x36: Shift = !release; return;
    case 0x1D:            Ctrl  = !release; return;
    case 0x38:            Alt   = !release; return;
    case 0x3A: if (!release) Caps = !Caps;  return;
    }
    if (release) { if (sc >= 0x3B && sc <= 0x44) { /* function keys: release ignored */ } return; }
    if (sc >= 0x3B && sc <= 0x44) { KqPush(KEY_F1 + (sc - 0x3B)); return; }     /* F1-F10 */
    if (sc == 0x57) { KqPush(KEY_F11); return; }
    if (sc == 0x58) { KqPush(KEY_F12); return; }
    if (sc >= sizeof(Normal)) return;

    char c = (Shift ? Shifted : Normal)[sc];
    if (!c) return;
    bool letter = (Normal[sc] >= 'a' && Normal[sc] <= 'z');
    if (letter && Caps) c = Shift ? Normal[sc] : Shifted[sc];
    if (Ctrl && letter) { KqPush(Normal[sc] - 'a' + 1); return; }
    KqPush((uint8_t)c);
}

int HalKbdPollEx(uint32_t *mods)
{
    if (KqTail == KqHead) return -1;
    uint32_t v = KQ[KqTail];
    KqTail = (KqTail + 1) % KQ_SIZE;
    if (mods) *mods = v >> 16;
    return (int)(v & 0xFFFF);
}

int HalKbdPoll(void) { return HalKbdPollEx(0); }

/* ---- mouse ring ------------------------------------------------------------------------ */

#define MQ_SIZE_ 128
static volatile HAL_MOUSE_EVENT MQ[MQ_SIZE_];
static volatile uint32_t MqHead, MqTail;
static uint8_t Pkt[4];
static int PktIdx, PktSize = 3;
static uint8_t LastButtons;

static void MousePushEx(int dx, int dy, int wheel, uint8_t buttons, bool absolute, uint16_t ax, uint16_t ay)
{
    uint32_t next = (MqHead + 1) % MQ_SIZE_;
    if (next == MqTail) return;
    MQ[MqHead].dx = (int16_t)dx;
    MQ[MqHead].dy = (int16_t)dy;
    MQ[MqHead].wheel = (int8_t)wheel;
    MQ[MqHead].buttons = buttons;
    MQ[MqHead].absolute = absolute;
    MQ[MqHead].ax = ax;
    MQ[MqHead].ay = ay;
    MqHead = next;
}

static void MousePush(int dx, int dy, int wheel, uint8_t buttons) { MousePushEx(dx, dy, wheel, buttons, false, 0, 0); }

/* ---- VMMouse: absolute pointer over the VMware backdoor (QEMU "vmport") ---------------------- */

static bool VmOn;

static void VmCmd(uint32_t cmd, uint32_t arg, uint32_t out[4])
{
    uint32_t a, b, c, d;
    __asm__ volatile("inl %%dx, %%eax" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
                     : "0"(0x564D5868u), "1"(arg), "2"(cmd), "3"(0x5658u) : "memory");
    out[0] = a; out[1] = b; out[2] = c; out[3] = d;
}

bool HalVmmouseActive(void) { return VmOn; }

static void VmDrain(void)
{
    uint32_t o[4];
    VmCmd(40, 0, o);                                   /* status: high half = flags, low half = queued words */
    if ((o[0] & 0xFFFF0000u) == 0xFFFF0000u) { VmCmd(41, 0x53424152, o); return; }
    for (uint32_t q = o[0] & 0xFFFF; q >= 4; q -= 4) {
        VmCmd(39, 4, o);
        uint32_t st = o[0];
        uint8_t btn = (uint8_t)(((st & 0x20) ? 1 : 0) | ((st & 0x10) ? 2 : 0) | ((st & 0x08) ? 4 : 0));
        uint32_t x = o[1] > 0xFFFF ? 0xFFFF : o[1], y = o[2] > 0xFFFF ? 0xFFFF : o[2];
        MousePushEx(0, 0, -(int8_t)o[3], btn, true, (uint16_t)x, (uint16_t)y);
    }
}

static void VmInit(void)
{
    uint32_t o[4];
    VmCmd(41, 0xF5, o);                                /* disable first: known state */
    VmCmd(41, 0x45414552, o);                          /* READ_ID queues the protocol version */
    VmCmd(40, 0, o);
    if ((o[0] & 0xFFFF) != 1) return;
    VmCmd(39, 1, o);
    if (o[0] != 0x3442554A) return;
    VmCmd(41, 0x53424152, o);                          /* REQUEST_ABSOLUTE */
    VmOn = true;
}

static void MouseByte(uint8_t b)
{
    if (PktIdx == 0 && !(b & 0x08)) return;           /* out of sync */
    Pkt[PktIdx++] = b;
    if (PktIdx < PktSize) return;
    PktIdx = 0;

    if (VmOn) { VmDrain(); return; }                  /* the packet was only a doorbell */
    if (Pkt[0] & 0xC0) return;                        /* overflow */
    int dx = Pkt[1] - ((Pkt[0] & 0x10) ? 256 : 0);
    int dy = Pkt[2] - ((Pkt[0] & 0x20) ? 256 : 0);
    int wheel = 0;
    if (PktSize == 4) { wheel = -((int8_t)(Pkt[3] << 4) >> 4); }      /* positive = scroll up */
    LastButtons = Pkt[0] & 7;
    MousePush(dx, -dy, wheel, LastButtons);
}

bool HalMousePoll(HAL_MOUSE_EVENT *out)
{
    if (MqTail == MqHead) return false;
    out->dx = MQ[MqTail].dx; out->dy = MQ[MqTail].dy;
    out->wheel = MQ[MqTail].wheel; out->buttons = MQ[MqTail].buttons;
    out->absolute = MQ[MqTail].absolute; out->ax = MQ[MqTail].ax; out->ay = MQ[MqTail].ay;
    MqTail = (MqTail + 1) % MQ_SIZE_;
    return true;
}

/* ---- controller --------------------------------------------------------------------------- */

static void Drain(void)
{
    bool any = false;
    uint8_t st;
    while ((st = inb(0x64)) & 1) {
        uint8_t b = inb(0x60);
        any = true;
        if (st & 0x20) MouseByte(b);
        else if (b == 0xE0) E0 = true;
        else if (b != 0xE1 && b != 0xFA) Translate(b);      /* 0xFA = ACK; note 0xAA is also left-shift release */
    }
    if (any) KeSetEvent(&HalInputEvent);
}

static void KbdIrq(void) { Drain(); }
static void MouseIrq(void) { Drain(); }

static void WaitIn(void)  { for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) { } }
static bool WaitOut(void) { for (int i = 0; i < 100000; i++) if (inb(0x64) & 1) return true; return false; }
static void CtrlCmd(uint8_t c) { WaitIn(); outb(0x64, c); }
static void MouseWrite(uint8_t b) { CtrlCmd(0xD4); WaitIn(); outb(0x60, b); }
static uint8_t MouseRead(void) { return WaitOut() ? inb(0x60) : 0; }
static void MouseCmd(uint8_t c, uint8_t arg, bool has_arg)
{
    MouseWrite(c); MouseRead();
    if (has_arg) { MouseWrite(arg); MouseRead(); }
}

void HalInputInit(void)
{
    while (inb(0x64) & 1) inb(0x60);                  /* flush */

    CtrlCmd(0xA8);                                    /* enable the aux port */
    CtrlCmd(0x20);
    WaitOut();
    uint8_t cfg = inb(0x60);
    cfg |= 0x03;                                      /* IRQ1 + IRQ12 */
    cfg &= (uint8_t)~0x30;                            /* clocks on */
    CtrlCmd(0x60);
    WaitIn();
    outb(0x60, cfg);

    MouseCmd(0xF6, 0, false);                         /* defaults */
    MouseCmd(0xF3, 200, true);                        /* IntelliMouse magic */
    MouseCmd(0xF3, 100, true);
    MouseCmd(0xF3, 80, true);
    MouseWrite(0xF2); MouseRead();
    uint8_t id = MouseRead();
    PktSize = (id == 3 || id == 4) ? 4 : 3;
    MouseCmd(0xF3, 100, true);
    MouseCmd(0xF4, 0, false);                         /* enable streaming */

    while (inb(0x64) & 1) inb(0x60);
    VmInit();
    while (inb(0x64) & 1) inb(0x60);
    HalSetIrqHandler(1, KbdIrq);
    HalSetIrqHandler(12, MouseIrq);
}
