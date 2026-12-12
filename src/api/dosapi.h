/*
 * UEFI-DOS -- native 32/64-bit DOS services API.
 *
 * This is the "same semantics, wider registers" view of INT 21h: every call
 * performs the same action as its INT 21h counterpart and reports the same
 * DOS error codes (0 = success, 2/3/5/0x0B/0x27/... see kernel/dos.c
 * dos_error_code()), but arguments are native UTF-8/ASCII pointers and
 * handles are native u16 values.  Code compiled for either UEFI class
 * (BOOTX64.EFI, BOOTIA32.EFI) links the same g_dosapi table.
 *
 * 16-bit bridge:
 *   - exec16() runs a 16-bit .COM/.EXE synchronously (native -> 16-bit
 *     "downcall", the V86-style fallback; the caller resumes afterwards),
 *   - INT 2Fh with AX=5544h lets the emulated 16-bit world call back into
 *     the native 32/64-bit side (16-bit -> native "upcall").
 *
 * External EFI applications can obtain the table through the UEFI
 * configuration table under UEFIDOS_API_GUID (see dosapi_exports).
 */
#ifndef UEFIDOS_DOSAPI_H
#define UEFIDOS_DOSAPI_H

#include "uefidos.h"

#define DOSAPI_VERSION 0x0107u      /* 1.06: getkey() -- a native program can read the
                                     * keyboard (the console's other half: putc writes,
                                     * getkey reads).  1.05 added net_media() (which
                                     * medium the card is on), 1.04 net_mac() (the card's
                                     * real address), 1.03 the emulated NE2000.
                                     * 1.02 added find_first/find_next long_name,
                                     * longname() and cpu_info(). */

/* UEFI configuration table GUID -> dosapi_exports */
#define UEFIDOS_API_GUID { 0x55454449u, 0x2D44, 0x4F53, \
                           { 0x41, 0x50, 0x49, 0x00, 0x00, 0x00, 0x00, 0x01 } }

#define DOSAPI_LFN_MAX 64

/* INT 21h AH=4Eh/4Fh result record, plus the VFAT long name. */
typedef struct dosapi_findinfo {
    char name[13];      /* 8.3 name, NUL padded */
    u8   attr;          /* directory-entry attributes */
    u32  size;          /* file size in bytes */
    u16  time;          /* packed DOS time (HHHHHMM MMMSSSSS) */
    u16  date;          /* packed DOS date (YYYYYYYM MMMDDDDD) */
    char long_name[DOSAPI_LFN_MAX]; /* VFAT long name, "" when there is none */
} dosapi_findinfo;

typedef struct dosapi_services {
    u32  version;                               /* DOSAPI_VERSION */

    /* INT 21h AH=30h -- (minor << 8) | major, e.g. 0x0A02 */
    u16  (*get_version)(void);
    /* AH=3Dh / AH=3Ch: mode 0=read 1=write 2=read/write; handle out */
    u16  (*open)(const char *path, u16 mode, u16 *handle);
    u16  (*create)(const char *path, u8 attr, u16 *handle);
    /* AH=3Eh / AH=3Fh / AH=40h / AH=42h (whence 0=SET 1=CUR 2=END) */
    u16  (*close)(u16 handle);
    u16  (*read)(u16 handle, void *buf, u32 len, u32 *got);
    u16  (*write)(u16 handle, const void *buf, u32 len, u32 *put);
    u16  (*seek)(u16 handle, i32 off, u8 whence, u32 *newpos);
    /* AH=41h / AH=39h / AH=3Ah / AH=43h */
    u16  (*unlink)(const char *path);
    u16  (*mkdir)(const char *path);
    u16  (*rmdir)(const char *path);
    u16  (*rename)(const char *oldp, const char *newp);
    u16  (*attr_get)(const char *path, u8 *attr);
    u16  (*attr_set)(const char *path, u8 attr);
    /* AH=3Bh / AH=47h */
    u16  (*chdir)(const char *path);
    u16  (*getcwd)(char *buf, u32 max);
    /* AH=19h (0=A:) / AH=0Eh (returns number of logical drives) */
    u8   (*get_drive)(void);
    u16  (*set_drive)(u8 drive);
    /* AH=4Eh/4Fh -- one find state per process, do not nest */
    u16  (*find_first)(const char *pattern, u8 attr_mask, dosapi_findinfo *out);
    u16  (*find_next)(dosapi_findinfo *out);
    /* resolve an 8.3 path to its long name: out = "" when the entry only has an
     * 8.3 name, 0x02 when the path does not exist */
    u16  (*longname)(const char *path, char *out, u32 max);
    /* AH=2Ah (year_dos = year-1980) / AH=2Ch / INTERRUPT 1Ah AH=00h */
    void (*get_date)(u8 *year_dos, u8 *month, u8 *day);
    void (*get_time)(u8 *hour, u8 *minute, u8 *second, u8 *centisecond);
    u32  (*get_ticks)(void);                    /* 55 ms BIOS ticks */

    /* INT 21h AH=4Bh: run a 16-bit .COM/.EXE synchronously (downcall).
     * Blocks until the child exits; 0 on success, 2 not found, 0x0B bad. */
    u16  (*exec16)(const char *prog, const char *args, i16 *exit_code);

    /* image drives (UEFI-DOS extension): drive 0 = A: */
    u16  (*mount)(u8 drive, const char *img_path);
    u16  (*unmount)(u8 drive);
    int  (*fs_type)(u8 drive);                  /* 12/16/32, 0 = absent */

    /* 1.02: appended at the end so no existing offset moves.
     * CPU identity and live clock.  Returns 0 on success.  base_mhz is the
     * rated (non-turbo) clock, cur_mhz the clock the core is running at right
     * now, read from IA32_PERF_STATUS; either may be 0 when unavailable. */
    i32 (*cpu_info)(u16 *family, u16 *model, u16 *stepping,
                    u32 *base_mhz, u32 *cur_mhz);

    /* 1.03 (1.18.0): the emulated NE2000 card (emu/nic.c).  A native program
     * gets the same Ethernet frames the INT 7Fh packet driver hands a 16-bit
     * guest, with no ring bookkeeping of its own:
     *   net_send(frame, len)      transmit one frame (14..1514 bytes), 0 = ok
     *   net_recv(buf, max)        pop one received frame, 0 = ring empty
     *   net_info(tx, rx, drop, pending)
     *   net_reset()               reinitialise the card and its counters
     * The card is wired to a virtual LAN (10.0.2.0/24, gateway .2) that answers
     * ARP, ICMP echo and UDP port 7; see docs/network.md. */
    u16  (*net_send)(const void *frame, u16 len);
    u16  (*net_recv)(void *buf, u16 max);
    void (*net_info)(u16 *tx_frames, u16 *rx_frames, u16 *dropped, u16 *pending);
    u16  (*net_reset)(void);

    /* 1.04 (1.22.0): the card's own address.  Copies 6 bytes into `mac` and
     * returns 0; returns 1 when the card has not been reset yet.  A stack that
     * invents a MAC works against the emulated card (it accepts any source
     * address) and fails against real silicon: the peer answers the address
     * that was in the request, and the NIC drops a frame addressed to somebody
     * else.  Ask instead of guessing. */
    u16  (*net_mac)(void *mac);

    /* 1.05 (1.23.0): which medium the card is on, as
     *     bit 0     : 1 = physical wire, 0 = the LAN inside the emulator
     *     bit 1     : 1 = the medium says the link is up
     *     bits 8-13 : how far opening the firmware NIC got -- 5 = opened,
     *                 2 = the firmware publishes no EFI_SIMPLE_NETWORK, 1 = no
     *                 boot services (host build).  See plat_net_stage().
     * A test that reports "network OK" from inside the emulator's own LAN has
     * proved the emulator, not the cable; this is what lets a guest say which
     * one it is looking at. */
    u16  (*net_media)(void);

    /* 1.06 (1.27.0): wait for one keystroke.  Returns the ASCII code (0 for an
     * extended key) and writes the BIOS scan code through `scan` (may be NULL).
     * A native program could write to the screen but not ask a question, which
     * makes a browser, a pager or any menu impossible: this is the missing half
     * of the console.  The key comes from the same BIOS buffer INT 16h reads,
     * so a native app and a 16-bit guest see one keyboard. */
    u16  (*getkey)(u8 *scan);

    /* 1.07 (1.28.0): a pixel framebuffer a native program can own.  A native
     * program could only write text; this hands it the pixels.
     *
     *     if (api->svc->gfx_begin(640, 350) == 0) {
     *         u8 *fb = api->svc->gfx_frame();          -- w*h bytes, 8 bit
     *         fb[y * 640 + x] = colour;                -- palette 0..15
     *         api->svc->gfx_flip();                    -- present it
     *     }
     *     api->svc->gfx_end();                         -- back to text
     *
     * Colours are the sixteen EGA/VGA ones, so the same picture looks the same
     * in the harness dump, on the panel and in a screendump.  Sizes are limited
     * to 640x480 (see dapi_gfx_begin); 0 = ok. */
    u16  (*gfx_begin)(u16 w, u16 h);
    void *(*gfx_frame)(void);
    void (*gfx_flip)(void);
    u16  (*gfx_end)(void);
} dosapi_services;

/* What an EFI application finds under UEFIDOS_API_GUID. */
typedef struct dosapi_exports {
    u32  version;           /* DOSAPI_VERSION */
    u32  pointer_size;      /* sizeof(void *) of the provider (4 or 8) */
    const dosapi_services *svc;
} dosapi_exports;

extern const dosapi_services g_dosapi;
extern const dosapi_exports  g_dosapi_exports;

#endif
