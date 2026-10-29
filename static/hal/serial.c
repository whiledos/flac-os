/* Hal: 16550 UART on COM1 - debug log sink and a second console input. */
#include "hal.h"

#define COM1 0x3F8

void HalSerialInit(void)
{
    outb(COM1 + 1, 0x00);          /* no interrupts */
    outb(COM1 + 3, 0x80);          /* DLAB on */
    outb(COM1 + 0, 0x01);          /* 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);          /* 8N1 */
    outb(COM1 + 2, 0xC7);          /* FIFO on */
    outb(COM1 + 4, 0x0B);          /* DTR, RTS, OUT2 */
}

void HalSerialPutc(char c)
{
    for (int i = 0; i < 100000 && !(inb(COM1 + 5) & 0x20); i++) { }
    outb(COM1, (uint8_t)c);
}

static int RawGet(void)
{
    return (inb(COM1 + 5) & 1) ? inb(COM1) : -1;
}

/* Tiny ANSI parser so arrow keys typed in a host terminal work. */
int HalSerialGetc(void)
{
    static int state;               /* 0 idle, 1 got ESC, 2 in CSI */
    static int param;
    int c;

    while ((c = RawGet()) >= 0) {
        switch (state) {
        case 0:
            if (c == 0x1B) { state = 1; continue; }
            if (c == '\r') return '\n';
            if (c == 0x7F) return '\b';
            return c;
        case 1:
            if (c == '[') { state = 2; param = 0; continue; }
            state = 0;
            return c;
        default:
            if (c >= '0' && c <= '9') { param = param * 10 + (c - '0'); continue; }
            state = 0;
            switch (c) {
            case 'A': return KEY_UP;
            case 'B': return KEY_DOWN;
            case 'C': return KEY_RIGHT;
            case 'D': return KEY_LEFT;
            case 'H': return KEY_HOME;
            case 'F': return KEY_END;
            case '~':
                if (param == 1) return KEY_HOME;
                if (param == 3) return KEY_DELETE;
                if (param == 4) return KEY_END;
                continue;
            default: continue;
            }
        }
    }
    return -1;
}
