/*
 * UEFI-DOS -- platform abstraction.
 *
 * Implemented twice: src/uefi/efi_plat.c (real firmware) and
 * src/host/host_plat.c (Windows console + image file, for fast tests).
 */
#ifndef UEFIDOS_PLAT_H
#define UEFIDOS_PLAT_H

#include "uefidos.h"

typedef struct blockdev {
    u32  blk_size;      /* 512 for FAT */
    u64  nblocks;
    int  read_only;     /* 1 = media/volume is write protected */
    int  (*read)(struct blockdev *bd, u64 lba, void *buf, u32 count);
    int  (*write)(struct blockdev *bd, u64 lba, const void *buf, u32 count);
    void *ctx;
} blockdev;

int  plat_init(void *sys_table, void *image_handle);
void plat_putc(char c);
void plat_puts(const char *s);
void plat_putmem(const char *buf, u32 len);
/* serial-console diagnostics: keeps working while the display is a raw
 * framebuffer (ConOut is not readable then) */
void plat_serial_puts(const char *s);
void plat_serial_hex(const char *tag, u64 v);
int  plat_kbd_poll(void);        /* -1 = no key, else CP437 code */
int  plat_kbd_scan(void);        /* last scan code seen (0 if none) */
/* Pointing device, polled by the emulated INT 33h driver.  Returns 1 when the
 * device reported new movement or a button transition; dx/dy are relative
 * mickeys and *buttons holds the current state (bit0 left, bit1 right,
 * bit2 middle).  Returns 0 and leaves the outputs alone when there is no
 * pointing device or nothing happened. */
int  plat_mouse_poll(int *dx, int *dy, int *buttons);
/* 1 when the firmware/host actually has a pointing device. */
int  plat_mouse_present(void);
/* one line naming the pointing-device protocols the firmware published */
void plat_mouse_report(void);
/* Per-device diagnostic lines for the shell's MOUSE command. */
void plat_mouse_detail(void);
/* CPU identity, live clock and package temperature.  Both return 0 on
 * success.  plat_cpu_describe() writes an ASCIIZ line; plat_cpu_temp_c10()
 * yields tenths of a degree C plus TjMax and a source code (0 = no sensor,
 * 1 = package DTS, 2 = per-core DTS). */
int  plat_cpu_describe(char *buf, int max);
int  plat_cpu_temp_c10(int *c10, int *tjmax10, int *src);
int  plat_cpu_numbers(int *fam, int *mod, int *stp, int *base_mhz, int *cur_mhz);
void plat_shutdown(void);
u64  plat_ticks_ms(void);
void plat_sleep_ms(u32 ms);
/* which clock plat_ticks_ms() ended up using: 1 = CPU timestamp counter,
 * 0 = the firmware RTC fallback (whole seconds; see the CLOCK command) */
int  plat_clock_source(void);
u64  plat_clock_units_per_ms(void);
/* Let the firmware run its own events (USB/PS2 polling, console timers) for a
 * moment.  A UEFI application that never calls back into Boot Services keeps
 * those callbacks parked, so freshly pressed keys and mouse packets stay in the
 * driver's queue and never reach the emulated machine. */
void plat_pump_events(void);
void plat_get_date(int *y, int *m, int *d);
void plat_get_time(int *h, int *mi, int *s);
/* Same clock as plat_get_time, plus the sub-second part in milliseconds, so a
 * caller can build a monotonic timestamp (INT 21h AH=2Ch needs hundredths). */
void plat_get_time_ms(int *h, int *mi, int *s, int *ms);
u64  plat_timer_units_per_ms(void); /* 0 = not calibrated yet */
int  plat_abi_selftest(u32 *year_out); /* 0 = ABI/services OK */
int  plat_boot_blockdev(blockdev *bd);  /* block device holding the OS image */
/* Every block device the firmware exposes (USB sticks, extra disks, other
 * partitions), the boot volume first.  Returns how many were filled in, or 0.
 * `labels` receives a short description per device ("BOOT", "USB", "SATA"). */
int  plat_enum_blockdevs(blockdev *out, int max, char labels[][12]);
void *plat_alloc(u32 size);
void plat_free(void *p);
/* Executable memory for native (PE) images: the returned block must be
 * readable, writable and executable.  plat_free_code takes the same size. */
void *plat_alloc_code(u32 size);
void plat_free_code(void *p, u32 size);
/* ---- physical wire (firmware NIC) -------------------------------------- *
 * The emulated NE2000 becomes a real card when the firmware publishes an
 * EFI_SIMPLE_NETWORK_PROTOCOL: plat_net_present() opens it once (Start +
 * Initialize + receive filters), and frames then travel to and from the
 * physical LAN instead of the in-emulator virtual LAN.  Ethernet frames are
 * handed over whole, 14-byte header included, exactly as SNP wants them.
 *
 *   plat_net_present()  -> 1 when a firmware NIC was opened
 *   plat_net_link()     -> 1 when the medium says the link is up
 *   plat_net_mac(mac6)  -> 1 when `mac6` was filled with the card MAC
 *   plat_net_send()     -> 0 on success, -1 on error
 *   plat_net_recv()     -> frame length, 0 = nothing waiting, -1 = error
 *   plat_net_stage()    -> how far the open got (see below)
 *   plat_net_status(w)  -> EFI_STATUS of Start (w=0) / Initialize (w=1)
 * Both directions are polled; there is no interrupt path.  The host build
 * reports no wire by default (the virtual LAN stays in charge) but can present
 * a synthetic one with UEFIDOS_WIRE=1, which is how the bridge itself gets
 * tested without hardware.
 *
 * plat_net_stage() exists because "no network on real hardware" is otherwise
 * indistinguishable from "the machine has no card": 1 = no boot services,
 * 2 = the firmware publishes no EFI_SIMPLE_NETWORK instance (no NIC driver, or
 * a NIC whose driver is not SNP), 3 = instance found but Start/Initialize/
 * Transmit/Receive/Mode missing, 4 = hardware address shorter than 6 bytes,
 * 5 = opened (Start + Initialize + filters done).  0 = not tried yet. */
int  plat_net_present(void);
int  plat_net_link(void);
/* every network interface the firmware publishes: count, then per index its
 * MAC, whether media is present, and whether this run is using it */
int plat_net_ifaces(void);
int plat_net_iface(int idx, u8 *mac6, int *media, int *chosen);
int  plat_net_mac(u8 *mac6);
int  plat_net_send(const void *frame, int len);
int  plat_net_recv(void *buf, int max);
int  plat_net_stage(void);
u32  plat_net_status(int which);
/* Mode->State (1 = started, 2 = initialized) and the diagnosis for a NIC that
 * opened and then refuses to transmit: plat_net_status(2) is the EFI_STATUS of
 * the last Transmit(), plat_net_status(3) of the last Receive(). */
int  plat_net_state(void);
u32  plat_net_mode(int which);   /* 0 MediaHeaderSize 1 MaxPacket 2 IfType 3 Filter 4 State 5 HwAddrSize */
void plat_banner(const char *s);        /* serial/mirror output hook */
void plat_video_show(const u8 *vram);   /* render emulated 80x25 text screen */
/* Graphics mode support (INT 10h mode 13h / VESA linear framebuffer).
 * plat_video_gfx_begin is called when a graphics mode is selected (w x h,
 * 8 bits per pixel); frames then arrive through plat_video_gfx_show.
 * plat_video_text switches back to the 80x25 text mirror. */
int  plat_video_gfx_begin(int w, int h);
void plat_video_gfx_show(const u8 *fb, int w, int h, const u8 *dac);
/* Incremental repaint.  rows[y] == 0 means guest row y did not change;
 * otherwise only the guest pixels lo[y] .. hi[y] (exclusive) have to be
 * written.  all != 0 forces a whole frame.  A Windows 1.x screen changes a
 * dozen rows by a dozen columns when the pointer moves, so repainting only
 * that instead of 640x200 scaled pixels is what keeps the display quick. */
void plat_video_gfx_show_dirty(const u8 *fb, int w, int h, const u8 *dac,
                               const u8 *rows, const u16 *lo, const u16 *hi, int all);
/* 2x2 box smoothing of the upscaled picture.  Windows 2.03's EGA driver
 * paints light grey as a 50% dither; at 4x upscale on a modern panel that
 * dither reads as stripes, while a real EGA monitor blurred it into grey.
 * SMOOTH=ON (CONFIG.SYS) or the shell command SMOOTH turns the average back
 * on; the default is off, so text stays pixel-sharp. */
void plat_gfx_smooth(int on);
int  plat_gfx_smooth_get(void);
/* Tell the smoothing code about a rectangle of the next flush that must stay
 * pixel-sharp.  The mouse pointer is drawn in paper colours, so an averaging
 * rule turns the arrow into a faint blob (or erases it outright) -- this is
 * how it survives SMOOTH.  One shot: the platform forgets it after the flush,
 * so a caller that has nothing to protect passes a zero-sized rectangle. */
void plat_gfx_keep_rect(int x, int y, int w, int h);
void plat_video_text(void);

/* 8x8 bitmap font (printable ASCII 0x20..0x7E) used by the INT 10h text
 * services while a CGA graphics mode (4/5/6) owns the screen.  Public
 * domain, see src/common/font8x8.c. */
extern const u8 g_font8x8[95][8];

extern int g_plat_shutdown_requested;

#endif
