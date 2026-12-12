/*
 * UEFI-DOS -- emulated NE2000 + virtual LAN, internal interface.
 *
 * Everything here is polled: no IRQ line is wired to the card, so a guest driver
 * that forgets to acknowledge cannot wedge the timer.  See emu/nic.c for the
 * register model and the virtual segment.
 */
#ifndef UEFIDOS_NIC_H
#define UEFIDOS_NIC_H

#include "uefidos.h"
#include "emu.h"

/* I/O hooks: return 1 when the port belongs to the card (base 0x300). */
int nic_in_port(u16 port, u16 *out);
int nic_out_port(u16 port, u16 val);

/* INT 7Fh packet-driver calls (AH = function). */
void int7f_handler(Emu *e);

/* Always 1: the card is part of the machine model, not a host probe. */
int nic_present(void);

/* Reset registers, ring pointers and counters (also done lazily on first I/O). */
void nic_reset(void);

/* Print the card's state for the NET shell command. */
void nic_report(void);

/* Frame interface used by the native DOS API (src/api/dosapi.c).  Same card,
 * same ring as the INT 7Fh driver: a native program transmits and pops received
 * frames without touching DP8390 registers. */
int nic_packet_send(const void *frame, int len);   /* 0 = ok */
int nic_packet_recv(void *buf, int max);           /* length, 0 = ring empty */
void nic_packet_info(unsigned short *tx, unsigned short *rx,
                     unsigned short *dropped, unsigned short *pending);
void nic_packet_reset(void);
/* The card's own address (6 bytes; the firmware's MAC on a wired build).
 * Returns 0 once the card is up, 1 before that. */
int  nic_packet_mac(void *mac);

/* Medium and firmware-NIC state, packed for the DOS API's net_media():
 *   bit 0    : 1 = physical wire, 0 = in-emulator virtual LAN
 *   bit 1    : 1 = the medium reports the link up
 *   bits 8-13: plat_net_stage() (5 = firmware NIC opened, 2 = no SNP instance) */
int  nic_media_state(void);

#endif
