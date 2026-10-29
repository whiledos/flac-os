/*
 * Net: Intel 82540EM (e1000) driver - the default NIC of QEMU's "pc" machine.
 * Registers are reached through the I/O-port window (BAR1), DMA rings live in ordinary RAM
 * reached through the higher-half direct map. Receive is polled by the net thread.
 */
#include "net.h"
#include "hal.h"
#include "mm.h"
#include "proc.h"
#include "ke.h"
#include "rtl.h"

#define REG_CTRL   0x0000
#define REG_STATUS 0x0008
#define REG_IMC    0x00D8
#define REG_RCTL   0x0100
#define REG_TCTL   0x0400
#define REG_TIPG   0x0410
#define REG_RDBAL  0x2800
#define REG_RDBAH  0x2804
#define REG_RDLEN  0x2808
#define REG_RDH    0x2810
#define REG_RDT    0x2818
#define REG_TDBAL  0x3800
#define REG_TDBAH  0x3804
#define REG_TDLEN  0x3808
#define REG_TDH    0x3810
#define REG_TDT    0x3818
#define REG_MTA    0x5200
#define REG_RAL0   0x5400
#define REG_RAH0   0x5404

#define NRX 32
#define NTX 16
#define BUF 2048

typedef struct __attribute__((packed)) { uint64_t addr; uint16_t length, csum; uint8_t status, errors; uint16_t special; } RXD;
typedef struct __attribute__((packed)) { uint64_t addr; uint16_t length; uint8_t cso, cmd, status, css; uint16_t special; } TXD;

static volatile RXD *Rx;
static volatile TXD *Tx;
static uint8_t *RxBuf, *TxBuf;
static uint32_t RxHead, TxTail;
static uint8_t Mac[6];
static bool Ready;

/* QEMU's e1000 implements only the memory BAR (its I/O window is a stub), so registers are reached
 * through the higher-half direct map of BAR0. */
static volatile uint32_t *Mmio;

static uint32_t Rd(uint32_t reg) { return Mmio[reg / 4]; }
static void Wr(uint32_t reg, uint32_t v) { Mmio[reg / 4] = v; }

const uint8_t *E1000Mac(void) { return Mac; }
bool E1000LinkUp(void) { return Ready && (Rd(REG_STATUS) & 2); }

bool E1000Init(void)
{
    const HAL_PCI_DEV *d = 0;
    for (int i = 0; i < HalPciCount(); i++) {
        const HAL_PCI_DEV *p = HalPciAt(i);
        if (p->vendor == 0x8086 && (p->device == 0x100E || p->device == 0x100F || p->device == 0x1004)) { d = p; break; }
    }
    if (!d || (d->bar0 & 1) || !(d->bar0 & ~0xFu)) return false;
    Mmio = MmMapMmio(d->bar0 & ~0xFull, 0x20000);
    if (!Mmio) return false;
    HalPciEnableBusMaster(d);

    Wr(REG_CTRL, Rd(REG_CTRL) | (1u << 26));                       /* reset */
    for (int i = 0; i < 100000 && (Rd(REG_CTRL) & (1u << 26)); i++) { }
    Wr(REG_IMC, 0xFFFFFFFF);                                       /* no interrupts: we poll */
    Wr(REG_CTRL, (Rd(REG_CTRL) | (1u << 6) | (1u << 5)) & ~((1u << 31) | (1u << 30) | (1u << 3)));   /* SLU, ASDE */

    uint32_t ral = Rd(REG_RAL0), rah = Rd(REG_RAH0);
    Mac[0] = (uint8_t)ral; Mac[1] = (uint8_t)(ral >> 8); Mac[2] = (uint8_t)(ral >> 16); Mac[3] = (uint8_t)(ral >> 24);
    Mac[4] = (uint8_t)rah; Mac[5] = (uint8_t)(rah >> 8);

    for (int i = 0; i < 128; i++) Wr(REG_MTA + i * 4, 0);

    uint64_t rx_phys = MmAllocPages(1), tx_phys = MmAllocPages(1);
    uint64_t rxb_phys = MmAllocPages(NRX * BUF / PAGE_SIZE), txb_phys = MmAllocPages(NTX * BUF / PAGE_SIZE);
    if (!rx_phys || !tx_phys || !rxb_phys || !txb_phys) return false;
    Rx = MmPhysToVirt(rx_phys); Tx = MmPhysToVirt(tx_phys);
    RxBuf = MmPhysToVirt(rxb_phys); TxBuf = MmPhysToVirt(txb_phys);
    memset((void *)Rx, 0, PAGE_SIZE); memset((void *)Tx, 0, PAGE_SIZE);

    for (int i = 0; i < NRX; i++) Rx[i].addr = rxb_phys + (uint64_t)i * BUF;
    for (int i = 0; i < NTX; i++) { Tx[i].addr = txb_phys + (uint64_t)i * BUF; Tx[i].status = 1; }   /* DD: free */

    Wr(REG_RDBAL, (uint32_t)rx_phys); Wr(REG_RDBAH, (uint32_t)(rx_phys >> 32));
    Wr(REG_RDLEN, NRX * sizeof(RXD)); Wr(REG_RDH, 0); Wr(REG_RDT, NRX - 1);
    Wr(REG_RCTL, (1u << 1) | (1u << 15) | (1u << 26));             /* EN, broadcast accept, strip CRC; 2 KiB buffers */
    Wr(REG_TDBAL, (uint32_t)tx_phys); Wr(REG_TDBAH, (uint32_t)(tx_phys >> 32));
    Wr(REG_TDLEN, NTX * sizeof(TXD)); Wr(REG_TDH, 0); Wr(REG_TDT, 0);
    Wr(REG_TIPG, 0x0060200A);
    Wr(REG_TCTL, (1u << 1) | (1u << 3) | (0x10u << 4) | (0x40u << 12));

    Ready = true;
    KeLog("e1000", "%02x:%02x:%02x:%02x:%02x:%02x, link %s", Mac[0], Mac[1], Mac[2], Mac[3], Mac[4], Mac[5], E1000LinkUp() ? "up" : "down");
    return true;
}

void E1000Send(const void *frame, size_t len)
{
    if (!Ready || len > BUF) return;
    for (int i = 0; i < 20000 && !(Tx[TxTail].status & 1); i++) { }          /* wait for the slot to be free */
    memcpy(TxBuf + (size_t)TxTail * BUF, frame, len);
    if (len < 60) { memset(TxBuf + (size_t)TxTail * BUF + len, 0, 60 - len); len = 60; }
    Tx[TxTail].length = (uint16_t)len;
    Tx[TxTail].cmd = 0x0B;                                                    /* EOP | IFCS | RS */
    Tx[TxTail].status = 0;
    TxTail = (TxTail + 1) % NTX;
    Wr(REG_TDT, TxTail);
}

const uint8_t *E1000Poll(size_t *len)
{
    if (!Ready) return 0;
    volatile RXD *d = &Rx[RxHead];
    if (!(d->status & 1)) return 0;
    *len = d->length;
    return RxBuf + (size_t)RxHead * BUF;
}

void E1000RxDone(void)
{
    Rx[RxHead].status = 0;
    Wr(REG_RDT, RxHead);                                                      /* give the descriptor back */
    RxHead = (RxHead + 1) % NRX;
}
