/*
 * UEFI-DOS -- 8086 real-mode emulator.
 *
 * A compact interpreter for the 8086/80186 instruction set with the pieces
 * of 386 real mode that 16-bit DOS programs actually rely on.  The CPU sees
 * 1 MiB of RAM, a populated BIOS data area, an IVT where INT 21h/10h/16h are
 * wired to UEFI-DOS kernel services and everything else points at an IRET
 * stub (so program-installed interrupt handlers behave like real hardware).
 */
#include "uefidos.h"
#include "emu/emu.h"
#include "kernel/dos.h"
#include "emu/nic.h"
#include "plat.h"

#ifdef UEFIDOS_HOST
#include <stdlib.h>
#include <stdio.h>
#endif

#define MEM_MASK (EMU_RAM_SIZE - 1u)

static int hooked_int(int n);

/* ------------------------------------------------------------------ */
/* I/O ports                                                           */
/* ------------------------------------------------------------------ */
/* Text-mode DOS programs poll the video status register and poke CRTC /
 * CGA registers; a retrace bit that never changes hangs them forever, so
 * the status port alternates.  Everything else reads back as 0. */
#ifdef UEFIDOS_HOST
/* Diagnostics for the hardware-interrupt guard.  UEFIDOS_IRQ_OLDGUARD=1 puts
 * back the old "any IRET ends the interrupt" rule so the two behaviours can be
 * compared; UEFIDOS_TRACE_IRQ reports how often a tick had to be held back
 * because the guest handler was still open. */
static int g_irq_oldguard = -1;
static int irq_oldguard(void)
{
    if (g_irq_oldguard < 0) g_irq_oldguard = getenv("UEFIDOS_IRQ_OLDGUARD") ? 1 : 0;
    return g_irq_oldguard;
}
#endif
static u16 g_crtc_idx = 0;
static u8  g_crtc_reg[32];

/* attribute-controller palette register: EGA colour N is a 6-bit index into the
 * standard 64-colour table (defined next to the VGA default palette far below,
 * because the port layer above has to be able to call it) */
static void emu_ega_palette_reg(Emu *e, int idx, u8 color);
static void emu_ega_palette(Emu *e);

/* ---- EGA / VGA planar memory ---------------------------------------------
 * Modes 0Dh..12h do not paint a linear bitmap at A0000.  Four bit planes sit
 * behind that same aperture, and a store lands only in the planes whose bit is
 * set in the sequencer's map mask (3C5 index 2).  Nothing modelled that before
 * 1.15.0, so a guest in an EGA mode wrote into plain RAM, the four planes
 * overwrote each other, the mode set was treated as "unknown" and the screen
 * stayed black -- which is exactly what Windows 2.03 did after its splash:
 * its MS-DOS Executive was running and drawing a perfectly good desktop into
 * memory that nobody displayed (the dump at A0000 shows the file list). */
#define EGA_PLANE_SIZE 0x10000u
static u8  g_ega_plane[4][EGA_PLANE_SIZE];
static int g_ega_on;              /* an EGA graphics mode is current        */
static u8  g_ega_map_mask = 0x0F; /* 3C5 index 2: write enable per plane     */
static u8  g_ega_read_map;        /* 3CF index 4: plane a read returns       */
static u8  g_ega_gc_mode;         /* 3CF index 5: write mode 0/1/2/3 bits    */
static u8  g_ega_bitmask = 0xFF;  /* 3CF index 8: AND mask applied to value  */
static u8  g_ega_seq_idx, g_ega_gc_idx, g_ega_attr_idx, g_ega_attr_flip;
static u8  g_ega_ac[17];      /* attribute palette 0..15 plus the mode byte */
#ifdef UEFIDOS_HOST
static u32 g_ega_ac_writes, g_ega_status_reads;
#endif
static u8  g_ega_sr[8];
static u8  g_ega_gc[16];
static u8  g_ega_out[640 * 480];  /* rendered palette indices, read by flush */

/* The EGA write pipeline, in the order the hardware applies it: data rotate,
 * then the ALU function, then the bit mask, per plane, with the set/reset unit
 * able to override the data for the planes it is enabled on.  The four latches
 * are loaded by every CPU read of the aperture, which is what write mode 1 --
 * the blitter Windows uses to copy a bitmap -- replays into the planes. */
static u8 g_ega_latch[4];

#ifdef UEFIDOS_HOST
/* Where does the guest actually store?  A 640x350 16-colour screen is 28000
 * bytes with an 80-byte scan line; if the driver used a different geometry the
 * histogram below says so immediately. */
static u32 g_ega_writes, g_ega_minoff = 0xFFFFFFFFu, g_ega_maxoff;
static u16 g_ega_rowhit[400];
static u32 g_ega_maskhist[256];   /* writes per bit-mask value */
static u32 g_ega_modehist[4];     /* writes per write mode */
static void ega_hist_note2(void)
{
    g_ega_maskhist[g_ega_bitmask]++;
    g_ega_modehist[g_ega_gc_mode & 3]++;
}
static void ega_hist_note(u32 off)
{
    g_ega_writes++;
    if (off < g_ega_minoff) g_ega_minoff = off;
    if (off > g_ega_maxoff) g_ega_maxoff = off;
    if (off / 80u < 400u) g_ega_rowhit[off / 80u]++;
    ega_hist_note2();
}
#else
static void ega_hist_note(u32 off) { (void)off; }
#endif

static void ega_write_byte(u32 off, u8 v)
{
    ega_hist_note(off);
#ifdef UEFIDOS_HOST
    /* UEFIDOS_TRACE_EGA=<n>: the first n planar stores with the whole register
     * state that decides them.  Guessing which write mode a driver uses has
     * cost several rounds; this prints it instead. */
    {
        static long want = -1, done = 0, skip = 0, seen = 0, diff = -1;
        if (want < 0) {
            const char *e = getenv("UEFIDOS_TRACE_EGA");
            const char *k = getenv("UEFIDOS_TRACE_EGA_SKIP");
            want = e ? atol(e) : 0;
            skip = k ? atol(k) : 0;
            diff = getenv("UEFIDOS_TRACE_EGA_DIFF") ? 1 : 0;
        }
        if (want > 0) {
            /* UEFIDOS_TRACE_EGA_DIFF=1: hide the desktop dither fill (value 86,
             * write mode 0, mask FF, map mask F) so the first lines printed are
             * the driver drawing glyphs -- the fill loop alone is 32k stores. */
            int show = 1;
            if (diff && v == 0x86 && (g_ega_gc_mode & 3) == 0 &&
                g_ega_bitmask == 0xFF && g_ega_map_mask == 0x0F) show = 0;
            if (show) seen++;
            if (show && seen > skip && done < want) {
            done++;
            fprintf(stderr, "[ega] w %04lX v=%02X wm=%d bm=%02X mm=%X "
                            "sr0=%02X sr1=%02X gc3=%02X lat=%02X%02X%02X%02X\n",
                    (unsigned long)(off & 0xFFFFu), v, g_ega_gc_mode & 3,
                    g_ega_bitmask, g_ega_map_mask, g_ega_gc[0], g_ega_gc[1],
                    g_ega_gc[3], g_ega_latch[0], g_ega_latch[1],
                    g_ega_latch[2], g_ega_latch[3]);
            }
        }
    }
#endif
    u32 o = off & (EGA_PLANE_SIZE - 1u);
    int wm = g_ega_gc_mode & 3;
    u8 rot = (u8)(g_ega_gc[3] & 7);
    u8 fn = (u8)((g_ega_gc[3] >> 3) & 3);
    u8 set_reset = (u8)(g_ega_gc[0] & 0x0F);
    u8 enable_sr = (u8)(g_ega_gc[1] & 0x0F);
    u8 data = v;
    u8 mask = g_ega_bitmask;
    if (rot) data = (u8)((data >> rot) | (data << (8 - rot)));
    for (int p = 0; p < 4; p++) {
        u8 src, cur, res;
        if (!(g_ega_map_mask & (1u << p))) continue;
        cur = g_ega_plane[p][o];
        if (wm == 1) {
            /* latch copy: the blitter's fast path -- the mask still decides
             * which pixels of the destination are replaced */
            res = g_ega_latch[p];
        } else {
            if (wm == 2) {
                /* the data byte's low nibble IS the colour: one bit per plane,
                 * and the bit mask carves the glyph out of it */
                src = (u8)((v & (1u << p)) ? 0xFF : 0x00);
            } else if (wm == 3 || (enable_sr & (1u << p))) {
                src = (u8)((set_reset & (1u << p)) ? 0xFF : 0x00);
            } else {
                src = data;
            }
            switch (fn) {
            case 1: res = (u8)(src & cur); break;   /* AND */
            case 2: res = (u8)(src | cur); break;   /* OR  */
            case 3: res = (u8)(src ^ cur); break;   /* XOR */
            default: res = src; break;              /* replace */
            }
        }
        /* The bit mask selects which PIXELS of the destination this access
         * touches; the others keep their old value.  Applying it to the data
         * instead (as an AND) turned every masked pixel black. */
        g_ega_plane[p][o] = (u8)((cur & (u8)~mask) | (res & mask));
    }
}

/* A CPU read of the aperture loads all four latches and returns the plane the
 * read-map register selects. */
static u8 ega_read_byte(u32 off)
{
    u32 o = off & (EGA_PLANE_SIZE - 1u);
    for (int p = 0; p < 4; p++) g_ega_latch[p] = g_ega_plane[p][o];
    return g_ega_plane[g_ega_read_map & 3][o];
}

#ifdef UEFIDOS_HOST
/* UEFIDOS_DUMP_EGA=<path>: write the four planes out at the end of a run so a
 * rendered picture can be compared against what each plane really holds. */
static void ega_dump_planes(void)
{
    const char *p = getenv("UEFIDOS_DUMP_EGA");
    if (!p || !*p) return;
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fwrite(g_ega_plane, 1, sizeof(g_ega_plane), f);
    fclose(f);
    fprintf(stderr, "[ega] planes -> %s (map_mask=%02X gc_mode=%02X bitmask=%02X read_map=%u"
            " sr04=%02X sr01=%02X gc00=%02X gc01=%02X gc03=%02X gc06=%02X)\n",
            p, (unsigned)g_ega_map_mask, (unsigned)g_ega_gc_mode,
            (unsigned)g_ega_bitmask, (unsigned)g_ega_read_map,
            (unsigned)g_ega_sr[4], (unsigned)g_ega_sr[1],
            (unsigned)g_ega_gc[0], (unsigned)g_ega_gc[1],
            (unsigned)g_ega_gc[3], (unsigned)g_ega_gc[6]);
}
#endif

static unsigned long g_io_ticks = 0;

/* Where SS came from: a fatal exit inside module code while SS points at the
 * wrong segment is only explicable if we can see who loaded SS last.  The ring
 * has to be long enough to survive the timer ISR's two switches per tick. */
#define SS_RING_N 96
/* Set to 1 in a throwaway build to mirror every SS load to the serial console.
 * The guest switches SS ~40 times a second (two per timer tick plus module
 * entries), so a run leaves a readable log of exactly where a bogus segment
 * came from; it must stay 0 in a normal build because it floods the console
 * that the boot smoke test reads. */
#ifndef UEFIDOS_SS_LOG
#define UEFIDOS_SS_LOG 0
#endif
struct SsRec { u16 old_ss, new_ss, cs, ip, sp, ret_ip, ret_cs, bp; };
static struct SsRec g_ss_ring[SS_RING_N];
static unsigned g_ss_pos, g_ss_cnt;
static void ss_note(u16 old_ss, u16 new_ss, u16 cs, u16 ip, u16 sp, u16 ret_ip, u16 ret_cs, u16 bp)
{
    struct SsRec *r = &g_ss_ring[g_ss_pos % SS_RING_N];
    r->old_ss = old_ss; r->new_ss = new_ss; r->cs = cs; r->ip = ip; r->sp = sp;
    r->ret_ip = ret_ip; r->ret_cs = ret_cs; r->bp = bp;
    g_ss_pos++;
    if (g_ss_cnt < SS_RING_N) g_ss_cnt++;
#if UEFIDOS_SS_LOG
    {
        static const char hexd[] = "0123456789ABCDEF";
        char b[40];
        char *p = b;
        *p++ = '#'; *p++ = '#';
        *p++ = hexd[(old_ss >> 12) & 15]; *p++ = hexd[(old_ss >> 8) & 15];
        *p++ = hexd[(old_ss >> 4) & 15]; *p++ = hexd[old_ss & 15];
        *p++ = '-'; *p++ = '>';
        *p++ = hexd[(new_ss >> 12) & 15]; *p++ = hexd[(new_ss >> 8) & 15];
        *p++ = hexd[(new_ss >> 4) & 15]; *p++ = hexd[new_ss & 15];
        *p++ = ' ';
        *p++ = hexd[(cs >> 12) & 15]; *p++ = hexd[(cs >> 8) & 15];
        *p++ = hexd[(cs >> 4) & 15]; *p++ = hexd[cs & 15];
        *p++ = ':';
        *p++ = hexd[(ip >> 12) & 15]; *p++ = hexd[(ip >> 8) & 15];
        *p++ = hexd[(ip >> 4) & 15]; *p++ = hexd[ip & 15];
        *p++ = ' ';
        *p++ = 's'; *p++ = 'p'; *p++ = '=';
        *p++ = hexd[(sp >> 12) & 15]; *p++ = hexd[(sp >> 8) & 15];
        *p++ = hexd[(sp >> 4) & 15]; *p++ = hexd[sp & 15];
        *p++ = ' ';
        *p++ = 'c'; *p++ = 'a'; *p++ = 'l'; *p++ = 'l'; *p++ = '=';
        *p++ = hexd[(ret_cs >> 12) & 15]; *p++ = hexd[(ret_cs >> 8) & 15];
        *p++ = hexd[(ret_cs >> 4) & 15]; *p++ = hexd[ret_cs & 15];
        *p++ = ':';
        *p++ = hexd[(ret_ip >> 12) & 15]; *p++ = hexd[(ret_ip >> 8) & 15];
        *p++ = hexd[(ret_ip >> 4) & 15]; *p++ = hexd[ret_ip & 15];
        *p++ = '\n';
        *p = 0;
        plat_serial_puts(b);
    }
#endif
}
/* keyboard-controller state for the A20 gate (port 64h command D1h) */
static int g_kbc_pending_out = 0;

/* ---- Microsoft/Logitech bus mouse (base 23Ch) ---------------------- *
 * Windows 1.x cannot use INT 33h: its mouse driver talks to the card it
 * was linked against.  This models the Logitech/Microsoft "standard bus
 * mouse" register map -- the 8255-style card both drivers support -- and
 * follows real hardware (86Box src/device/mouse_bus.c, lt_read/lt_write):
 *
 *   23Ch  DATA       read: position nibble selected by the control
 *                    register (X/Y low/high), low nibble cleared by read
 *   23Dh  SIGNATURE  write latches a byte, read returns it
 *   23Eh  CONTROL    write: 90h/0B0h/0D0h/0F0h select the nibble, bit 7
 *                    holds the counters, bit 4 disables the IRQ, 00h
 *                    closes a packet;  read: the register itself, whose
 *                    low four bits the card sets as it answers
 *   23Fh  CONFIG     write: 8255 mode set, 91h = "device active"
 *
 * Windows 1.01's MOUSE.DRV only tests the signature:
 *
 *     mov dx,23Ch / mov al,91h / out 23Fh,al / mov al,5Ah / out 23Dh,al
 *     in  al,23Dh / cmp al,5Ah / je found
 *
 * Windows 1.04's MOUSE.DRV (file offset 70Bh, loaded at cs:010Bh) tests
 * more: after latching 0A5h into the signature port it reads the CONTROL
 * port 10000 times and rejects the card when no two reads differ --
 *
 *     out 23Fh,91h / out 23Dh,0A5h / in 23Dh == 0A5h
 *     mov cx,2710h / xor bh,bh
 *   again: in al,23Eh / xor al,ah / or ah,bh / mov ah,al / loop again
 *     or bh,bh / jz reject
 *
 * so the control port must read back through its own latch: the real
 * card returns the register and then sets its low four bits, which makes
 * the first read 0Eh and every later one 0Fh.  Echoing the last written
 * selector -- what this port used to do -- gave 1.04 the same byte every
 * time, so it dropped the mouse: no pointer and no clicks.
 *
 * Once accepted the driver arms IRQ5 (INT 0Dh) and expects an interrupt
 * per packet, so the card keeps the registers plus a position counter fed
 * from the host pointer. */
static u8 g_bus_latch;      /* 23Dh: signature/latch (5Ah after a reset) */
static u8 g_bus_cmd;        /* 23Eh: control register as written, | 0Fh */

/* Is an x87 reported to software?  It is emulated in software (step_fpu), so
 * the answer is yes unless UEFIDOS_NOFPU is set in the environment, which
 * lets a test drive a "no coprocessor" machine without recompiling. */
/* Host-only: print the mouse pipeline (what the host sent, what the card got,
 * when IRQ5 fired) so "the pointer moves but clicks do nothing" can be traced
 * without the very slow full port trace. */
#ifdef UEFIDOS_HOST
#ifdef UEFIDOS_HOST
/* UEFIDOS_TRACE_KBD=1: report every port-60h read and every IRQ1 delivery, so
 * the make/break pair can be seen arriving at the guest's own handler. */
static int trace_kbd_env(void)
{
    static int v = -1;
    if (v < 0) v = getenv("UEFIDOS_TRACE_KBD") ? 1 : 0;
    return v;
}
#endif
static int trace_mouse_env(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("UEFIDOS_TRACE_MOUSE") ? 1 : 0;
    return cached;
}
#endif

static int fpu_reported(void)
{
    static int cached = -1;
    if (cached < 0) {
#ifdef UEFIDOS_HOST
        cached = getenv("UEFIDOS_NOFPU") ? 0 : 1;
#else
        cached = 1;
#endif
    }
    return cached;
}

/* Which machine the ROM claims to be.  Two places describe it and they have to
 * agree: the model byte at F000:FFFE (FFh PC, FEh XT, FBh XT-286, FCh AT) plus
 * the ROM date at F000:FFF5, and bits 14-15 of the BIOS equipment word (00b
 * "8086/8088 based", 01b "80286 based", 10b "80386 based").
 *
 * The old code published an IBM XT identity -- but this emulator runs 80286
 * protected mode, the 386 instruction set and DPMI, so a program that trusts
 * those bytes is being told about hardware it is not running on.  Windows 2.x
 * reads them during its real-mode init.  Default is a 286 AT; UEFIDOS_MACHINE
 * (host only) picks another identity for A/B runs. */
#define MACHINE_KIND_XT   0
#define MACHINE_KIND_AT   1
#define MACHINE_KIND_386  2

static int machine_kind(void)
{
    static int cached = -1;
    if (cached < 0) {
        cached = MACHINE_KIND_AT;
#ifdef UEFIDOS_HOST
        {
            const char *s = getenv("UEFIDOS_MACHINE");
            if (s && *s) {
                if (s[0] == 'x' || s[0] == 'X' || s[0] == '8') cached = MACHINE_KIND_XT;
                else if (s[0] == '3') cached = MACHINE_KIND_386;
                else cached = MACHINE_KIND_AT;
            }
        }
#endif
    }
    return cached;
}

static const char *machine_rom_date(void)
{
    /* IBM PC 11/08/82, IBM PC/AT 11/15/85 (a 386 box reports the AT date too,
     * which is what every clone BIOS did). */
    return machine_kind() == MACHINE_KIND_XT ? "11/08/82" : "11/15/85";
}

static u8 machine_model_byte(void)
{
    switch (machine_kind()) {
    case MACHINE_KIND_XT:  return 0xFE;   /* IBM PC/XT */
    case MACHINE_KIND_386: return 0xF8;   /* PS/2 model 80 style 386 */
    default:               return 0xFC;   /* IBM PC/AT (80286) */
    }
}

/* bits 14-15 of the equipment word: the CPU family the machine is built on */
static u16 machine_equip_model_bits(void)
{
    switch (machine_kind()) {
    case MACHINE_KIND_XT:  return 0x0000;  /* 8086/8088 based */
    case MACHINE_KIND_386: return 0x8000;  /* 80386 based   */
    default:               return 0x4000;  /* 80286 based   */
    }
}

static u8 g_bus_read;       /* 23Eh: value the next read of it returns */
static u8 g_bus_ctrl;       /* 23Fh: config register (nonzero = enabled) */
static int g_bus_dx, g_bus_dy;  /* motion counters the card reports (signed 8 bit) */
static int g_bus_acc_x, g_bus_acc_y;    /* host-delta remainders (< 16 / < 10) */

#ifdef UEFIDOS_HOST
/* UEFIDOS_TRACE_PORT=1: log every bus-mouse register access, so the driver's
 * protocol can be observed instead of guessed. */
/* Host-only counters for the bus-mouse card: how many times the guest touched
 * each of the four ports and how many IRQ5s we actually delivered.  Printed at
 * exit when UEFIDOS_TRACE_MOUSE is set, so a run can be measured without the
 * (very slow) full port trace. */
static unsigned long g_card_in[4], g_card_out[4], g_card_irq;

static void bus_trace(Emu *e, const char *dir, u16 port, int val)
{
    static int on = -1;
    if (on < 0) on = getenv("UEFIDOS_TRACE_PORT") ? 1 : 0;
    if (!on) return;
    fprintf(stderr, "[port] %s %03X = %02X at %04X:%04X ax=%04X\n",
            dir, port, val & 0xFF, e->cs, (u16)e->eip, e->ax);
}
#else
/* Host-only counters for the bus-mouse card: how many times the guest touched
 * each of the four ports and how many IRQ5s we actually delivered.  Printed at
 * exit when UEFIDOS_TRACE_MOUSE is set, so a run can be measured without the
 * (very slow) full port trace. */
static unsigned long g_card_in[4], g_card_out[4], g_card_irq;

static void bus_trace(Emu *e, const char *dir, u16 port, int val)
{ (void)e; (void)dir; (void)port; (void)val; }
#endif

/* Host counts (PS/2 counts) per count the card reports.  Windows 1.x scales a
 * reported mouse count up when it moves the pointer, so the card has to divide
 * the host delta; the remainder is carried across packets.  UEFIDOS_MOUSE_SCALE
 * takes "n" or "nx,ny" for host-side calibration. */
static int bus_scale(int axis)
{
    static int sx = -1, sy = -1;
    if (sx < 0) {
        /* Windows 1.x moves the CGA pointer two pixels per reported count in
         * both axes (measured: 60 counts -> +122 px, 40 counts -> +80 px), so
         * reporting every host count crosses the 640-pixel screen in ~320
         * counts, which users report as far too fast (the pointer overshoots
         * every menu and button).  The default therefore reports one count per
         * TWO host counts: half speed, ~1 pixel of CGA travel per PS/2 count,
         * which is close to what a real InPort card plus Windows 1.x felt like.
         * CONFIG.SYS MOUSESPEED=n overrides it: n is the number of host counts
         * per reported count (1 = fastest, 2 = default, 4 = fine control). */
        sx = 2;
        sy = 2;
        if (g_mouse_speed > 0) {
            sx = g_mouse_speed;
            sy = g_mouse_speed;
        }
#ifdef UEFIDOS_HOST
        {
            const char *s = getenv("UEFIDOS_MOUSE_SCALE");
            if (s && *s) {
                int vx = atoi(s);
                int vy = vx;
                const char *c = strchr(s, ',');
                if (c) vy = atoi(c + 1);
                if (vx < 1) vx = 1;
                if (vy < 1) vy = 1;
                sx = vx;
                sy = vy;
            }
        }
#endif
    }
    return axis ? sy : sx;
}

/* Emulated instructions per BIOS timer tick.  Real hardware ticks 18.2 times a
 * second whatever the CPU speed, so the step period is continuously adjusted to
 * keep that rate against the wall clock (see timer_pace()).  The trigger stays
 * step-based -- an interrupt must land between two instructions -- but the
 * period is no longer a fixed 16384 steps, because a fixed period makes guest
 * time run at whatever speed the emulator happens to execute: the UEFI build
 * runs the guest roughly four times faster than an original PC, so Windows' 500
 * ms double-click window elapsed between two presses a human made 200 ms apart
 * and double-clicking an icon did nothing.  UEFIDOS_TICK_STEPS=n (host only)
 * still forces a fixed period for reproducible debugging runs. */
static u64 g_tick_period = 0x4000u;
static u64 g_pace_steps;
static u32 g_pace_ms;
static int g_tick_fixed = -1;

static int timer_fixed(void)
{
    if (g_tick_fixed < 0) {
        g_tick_fixed = 0;
#ifdef UEFIDOS_HOST
        {
            const char *s = getenv("UEFIDOS_TICK_STEPS");
            if (s && *s) {
                long v = atol(s);
                if (v >= 64) {
                    g_tick_period = (u64)v;
                    g_tick_fixed = 1;
                }
            }
        }
#endif
    }
    return g_tick_fixed;
}

static u64 timer_period_steps(void)
{
    return g_tick_period;
}

/* Keep the tick close to 18.2 Hz of wall-clock time by measuring how many steps
 * the emulator really gets through and resizing the period accordingly.  Called
 * from the same 1-in-1024-step sample that already asks the platform for the
 * time, so it costs nothing extra. */
static void timer_pace(u64 total, u32 now_ms)
{
    u32 elapsed;
    u64 dsteps, per;
    if (timer_fixed()) return;
    if (g_pace_ms == 0) {
        g_pace_ms = now_ms;
        g_pace_steps = total;
        return;
    }
    elapsed = (u32)(now_ms - g_pace_ms);
    if (elapsed < 125) return;
    dsteps = total - g_pace_steps;
    g_pace_ms = now_ms;
    g_pace_steps = total;
    if (!dsteps) return;
    per = (dsteps * 55u) / (u64)elapsed;         /* a tick is 1000/18.2 ms */
    if (per < 512u) per = 512u;
    if (per > 0x400000u) per = 0x400000u;
    g_tick_period = (g_tick_period + 3u * per) / 4u;
    if (g_tick_period < 512u) g_tick_period = 512u;
}

/* ---- 8253 programmable interval timer, channel 0 (readable) --------- *
 * Guest time.  Until now the only clock a guest could read was the BIOS tick
 * counter at 0040:006C: 55 ms of resolution, and its rate is whatever the
 * wall-clock pacer talked the tick period into (see timer_pace), so a program
 * that times itself got a number that moved with the pacing loop rather than
 * with the machine -- a benchmark built on the tick swung by 20x between runs.
 * Channel 0 is a free-running down counter clocked at 1.193182 MHz that reloads
 * every 65536 counts; a guest latches it (out 43h,0) and then reads the low and
 * the high byte (in 40h twice), which is what DOS benchmarks, profilers and
 * games have always done.
 *
 * The counter is derived from the platform clock (plat_ticks_ms) rather than
 * from the step counter: the pacer's steps-per-tick estimate is a feedback loop
 * that needs a moment to settle after the instruction mix changes, and anything
 * that measures time with it inherits that loop's wobble.  One 65536-count
 * reload is 54.9 ms, i.e. the BIOS tick rate, so the guest still sees the timer
 * and the PIT as the same clock.
 *
 * Only the read side exists.  A programmed reload value or mode is accepted and
 * ignored, because the counter is already channel 0 at its BIOS-programmed
 * rate; channel 2 (the speaker) is not emulated, so PC-speaker sound still does
 * nothing. */
static u16 g_pit_value;         /* channel 0 counter, as of the last sample */
static u64 g_pit_ms_base;       /* plat_ticks_ms() the counter was zeroed at */
static u16 g_pit_latch;         /* latched count, for the two-byte read */
static int g_pit_lo_next;

/* Counter value now, in the 65536 .. 0 range a running channel 0 shows. */
static u16 pit_count_now(void)
{
    return g_pit_value;
}

/* Refresh the counter from the platform clock.  Called from the same
 * 1-in-1024-step sample that already asks the platform for the time. */
static void pit_sample(u32 now_ms)
{
    u64 counts;
    u32 d;
    if (!g_pit_ms_base) {
        g_pit_ms_base = now_ms;
        g_pit_value = 0;
        return;
    }
    d = (u32)(now_ms - (u32)g_pit_ms_base);
    counts = ((u64)d * 1193182u) / 1000u;      /* 1.193182 MHz of guest time */
    g_pit_value = (u16)((65536u - (counts & 0xFFFFu)) & 0xFFFFu);
}

/* ---- extended memory: an 8 GB pool, committed one page at a time ----- *
 *
 * A 16-bit machine cannot address 8 GB and never will: real-mode segment:offset
 * tops out at 1 MB (+64 KB of high memory once the A20 gate is open), and a
 * 286 in protected mode at 16 MB.  What a program CAN have is 8 GB of *extended
 * memory* reached through a window and through block moves -- which is exactly
 * what the XMS specification exists for, and what this pool is.
 *
 * The pool is sparse.  Claiming all 8 GB costs one pointer table (1 MB of u8*
 * for 131072 pages of 64 KB) and nothing else: a page is handed over by the
 * firmware the first time a guest really writes to it.  A program that allocates
 * 8 GB and touches 40 MB pays for 40 MB, which is why the shell's MEM8 command
 * can walk the whole pool on a 16 GB laptop without swapping.
 *
 * Three consumers:
 *   - the XMS driver (INT 2Fh AX=4310h) for programs that speak the standard,
 *   - the window API (INT E0h AH=FDh AL=10h..13h) for programs that would rather
 *     pass a 32-bit offset than an EMB structure,
 *   - the UEFI-DOS shell itself (MEM8), which runs outside the emulated CPU and
 *     therefore demonstrates the pool with no emulated program at all.
 */
#define XMS_PAGE_SHIFT   16
#define XMS_PAGE_SIZE    (1u << XMS_PAGE_SHIFT)
#define XMS_MAX_PAGES    131072u            /* 8 GB of address space */
#define XMS_MAX_HANDLES  16
#define XMS_WIN_BYTES    65536u             /* one segment's worth */

typedef struct {
    u64 base;                               /* byte offset in the pool */
    u32 size;                               /* bytes */
    u16 locks;                              /* XMS lock count */
    u8  used;
} xms_block;

static u8 **g_xms_tab;                      /* page table, NULL = uncommitted */
static u32  g_xms_pages;                    /* address space, in 64 KB pages */
static u64  g_xms_top;                      /* first free byte (33 bits!) */
static u32  g_xms_commit;                   /* pages actually backed by memory */
static xms_block g_xms_blk[XMS_MAX_HANDLES];
static int  g_xms_hma;                      /* HMA handed out (XMS function 01h) */
static u16  g_xms_win_seg;                  /* mapped window's guest segment */
static u64  g_xms_win_off;                  /* pool offset visible in it */

static void xms_init(u32 megabytes)
{
    u32 pages;
    if (g_xms_tab) return;
    if (megabytes < 1u) megabytes = 1u;
    /* 8 GB of address space is 2^33 bytes, which does not fit a u32: count in
     * pages (16 per megabyte) so nothing overflows */
    if (megabytes > XMS_MAX_PAGES / 16u) megabytes = XMS_MAX_PAGES / 16u;
    pages = megabytes * (1024u * 1024u / XMS_PAGE_SIZE);
    if (!pages) return;
    g_xms_tab = (u8 **)plat_alloc(pages * (u32)sizeof(u8 *));
    if (!g_xms_tab) return;
    memset(g_xms_tab, 0, (u32)pages * sizeof(u8 *));
    g_xms_pages = pages;
    g_xms_top = 0;
    g_xms_commit = 0;
    g_xms_hma = 0;
    g_xms_win_seg = 0;
    g_xms_win_off = 0;
    memset(g_xms_blk, 0, sizeof(g_xms_blk));
}

/* The pool is created on first use: the shell's MEM8 command runs outside the
 * emulated CPU and can be the very first thing to touch it. */
static void xms_ensure(void)
{
    if (!g_xms_tab) xms_init(UEFIDOS_XMS_MB);
}

u32 emu_xms_total_kb(void)     { xms_ensure(); return g_xms_pages * (XMS_PAGE_SIZE / 1024u); }
u32 emu_xms_committed_kb(void) { return g_xms_commit * (XMS_PAGE_SIZE / 1024u); }
u32 emu_xms_free_kb(void)
{
    u32 total, used;
    xms_ensure();
    total = emu_xms_total_kb();
    used = (u32)(g_xms_top / 1024u) + (g_xms_hma ? 64u : 0u);
    return used <= total ? total - used : 0u;
}
int emu_xms_hma_claimed(void)  { return g_xms_hma; }

/* Page 'idx', created (zero-filled) on demand when create != 0. */
static u8 *xms_page(u32 idx, int create)
{
    if (!g_xms_tab || idx >= g_xms_pages) return NULL;
    if (!g_xms_tab[idx] && create) {
        g_xms_tab[idx] = (u8 *)plat_alloc(XMS_PAGE_SIZE);
        if (!g_xms_tab[idx]) return NULL;
        memset(g_xms_tab[idx], 0, XMS_PAGE_SIZE);
        g_xms_commit++;
    }
    return g_xms_tab[idx];
}

u8 emu_xms_rb(u64 off)
{
    u8 *pg = xms_page((u32)(off >> XMS_PAGE_SHIFT), 0);
    return pg ? pg[(u32)(off & (XMS_PAGE_SIZE - 1u))] : 0x00;
}

void emu_xms_wb(u64 off, u8 v)
{
    u8 *pg = xms_page((u32)(off >> XMS_PAGE_SHIFT), 1);
    if (pg) pg[(u32)(off & (XMS_PAGE_SIZE - 1u))] = v;
}

/* Bulk read/write for code running outside the emulated CPU (the shell).
 * Copies page by page straight into the backing pages, so a 4 KB chunk is one
 * memcpy and not 4096 single-byte calls. */
u32 emu_xms_write(u64 off, const void *src, u32 len)
{
    const u8 *s = (const u8 *)src;
    u32 i = 0;
    while (i < len) {
        u32 page = (u32)((off + i) >> XMS_PAGE_SHIFT);
        u32 inpage = (u32)((off + i) & (XMS_PAGE_SIZE - 1u));
        u32 chunk = XMS_PAGE_SIZE - inpage;
        u8 *pg;
        if (chunk > len - i) chunk = len - i;
        pg = xms_page(page, 1);
        if (!pg) return i;
        memcpy(pg + inpage, s + i, chunk);
        i += chunk;
    }
    return i;
}

u32 emu_xms_read(u64 off, void *dst, u32 len)
{
    u8 *d = (u8 *)dst;
    u32 i = 0;
    while (i < len) {
        u32 page = (u32)((off + i) >> XMS_PAGE_SHIFT);
        u32 inpage = (u32)((off + i) & (XMS_PAGE_SIZE - 1u));
        u32 chunk = XMS_PAGE_SIZE - inpage;
        const u8 *pg;
        if (chunk > len - i) chunk = len - i;
        pg = xms_page(page, 0);
        if (!pg) memset(d + i, 0, chunk);
        else memcpy(d + i, pg + inpage, chunk);
        i += chunk;
    }
    return i;
}

/* Copy between the pool and guest memory.  'ext' picks the pool side: pool
 * addresses are 32-bit byte offsets, guest addresses are seg:32-bit-offset. */
u32 emu_xms_copy(Emu *e, u64 dst_pool, u16 dst_seg, u32 dst_off, int dst_ext,
                 u64 src_pool, u16 src_seg, u32 src_off, int src_ext, u32 len)
{
    u32 i;
    for (i = 0; i < len; i++) {
        u8 v = src_ext ? emu_xms_rb(src_pool + i)
                       : emu_rb32(e, src_seg, src_off + i);
        if (dst_ext) emu_xms_wb(dst_pool + i, v);
        else emu_wb32(e, dst_seg, dst_off + i, v);
    }
    return len;
}

/* Allocate 'kb' kilobytes from the pool; returns a 1-based handle or 0. */
int emu_xms_alloc(u32 kb, u16 *handle)
{
    u64 bytes64;
    u32 bytes;
    int i;
    xms_ensure();
    if (!g_xms_tab || !kb) return 0;
    bytes64 = (u64)kb * 1024u;
    /* an XMS block is at most 4 GB-64 KB (the 32-bit size field), so an 8 GB
     * pool needs two blocks -- which is exactly what XMS 3.0 allows */
    if (bytes64 > 0xFFFF0000ull) return 0;
    if (bytes64 > (u64)emu_xms_free_kb() * 1024u) return 0;
    if (g_xms_top + bytes64 > (u64)g_xms_pages * XMS_PAGE_SIZE) return 0;
    bytes = (u32)bytes64;
    for (i = 1; i < XMS_MAX_HANDLES; i++) {
        if (!g_xms_blk[i].used) {
            g_xms_blk[i].used = 1;
            g_xms_blk[i].base = g_xms_top;
            g_xms_blk[i].size = bytes;
            g_xms_blk[i].locks = 0;
            g_xms_top += bytes;
            if (handle) *handle = (u16)i;
            return 1;
        }
    }
    return 0;
}

int emu_xms_free(u16 handle)
{
    xms_block *b;
    if (!handle || handle >= XMS_MAX_HANDLES) return 0;
    b = &g_xms_blk[handle];
    if (!b->used) return 0;
    /* a freed block's pages are simply orphaned; reuse afterwards is first-fit
     * from the top, which keeps an 8 GB pool cheap to manage */
    b->used = 0;
    b->size = 0;
    b->locks = 0;
    return 1;
}

int emu_xms_block(u16 handle, u64 *base, u32 *size)
{
    if (!handle || handle >= XMS_MAX_HANDLES || !g_xms_blk[handle].used) return 0;
    if (base) *base = g_xms_blk[handle].base;
    if (size) *size = g_xms_blk[handle].size;
    return 1;
}

/* Map a 64 KB pool window at guest segment 'seg'.  The window becomes ordinary
 * RAM in the emulated address space, so a program addresses it with its normal
 * 16-bit offsets and no emulator hook is needed on the memory hot path. */
int emu_xms_window(Emu *e, u16 seg, u64 pool_off)
{
    u8 *lin;
    u32 i;
    if (!e || !seg) return 0;
    if (pool_off + XMS_WIN_BYTES > (u64)g_xms_pages * XMS_PAGE_SIZE) return 0;
    lin = e->mem + (u32)seg * 16u;
    if ((u32)seg * 16u + XMS_WIN_BYTES > e->ram_size) return 0;
    /* pull the old window's contents back into the pool first */
    if (g_xms_win_seg) {
        u8 *old = e->mem + (u32)g_xms_win_seg * 16u;
        for (i = 0; i < XMS_WIN_BYTES; i++) emu_xms_wb(g_xms_win_off + i, old[i]);
    }
    for (i = 0; i < XMS_WIN_BYTES; i++) lin[i] = emu_xms_rb(pool_off + i);
    g_xms_win_seg = seg;
    g_xms_win_off = pool_off;
    return 1;
}

u16 emu_xms_window_seg(void) { return g_xms_win_seg; }
u32 emu_xms_window_off(void) { return (u32)g_xms_win_off; }

/* Flush the window back into the pool (called when the guest unmaps it). */
void emu_xms_window_close(Emu *e)
{
    if (!e || !g_xms_win_seg) return;
    {
        u32 i;
        u8 *lin = e->mem + (u32)g_xms_win_seg * 16u;
        for (i = 0; i < XMS_WIN_BYTES; i++) emu_xms_wb(g_xms_win_off + i, lin[i]);
    }
    g_xms_win_seg = 0;
    g_xms_win_off = 0;
}

/* HMA claim/release (XMS functions 01h / 02h).  The high memory area is the
 * 64 KB-16 that real mode reaches at FFFF:0010 once A20 is open; it lives in the
 * emulated RAM image, so claiming it is just permission to use addresses over
 * 100000h. */
int emu_xms_hma_claim(void)
{
    if (g_xms_hma) return 0;
    g_xms_hma = 1;
    return 1;
}

u8 emu_xms_free_handles(void)
{
    u8 n = 0;
    for (int i = 1; i < XMS_MAX_HANDLES; i++) if (!g_xms_blk[i].used) n++;
    return n;
}

int emu_xms_hma_release(void)
{
    if (!g_xms_hma) return 0;
    g_xms_hma = 0;
    return 1;
}

/* ---- 8259A programmable interrupt controller (master only) --------- *
 * Windows' timer ISR asks the controller WHICH interrupt is in service:
 *
 *     push ax / mov al,0Bh / out 20h,al / in al,20h / ...
 *
 * (OCW3 with bit 0 set selects the in-service register).  On real hardware
 * that read always returns at least the IRQ being serviced -- the timer's own
 * bit -- and Windows takes a different path when it reads zero.  Returning a
 * hard 0 made it run code the hardware never lets it run, which is one of the
 * ways the desktop ended up with a corrupted module stack ("FatalExit code =
 * stack overflow" a few minutes in).  This keeps the request / in-service /
 * mask registers, sets the in-service bit when an interrupt is delivered and
 * clears it on EOI (out 20h,20h).  Delivered interrupts are not gated on the
 * mask register: our own timer, keyboard and mouse sources already decide
 * that, and a stale mask would silently stop them. */
static u8 g_pic_irr;        /* interrupt request register */
static u8 g_pic_isr;        /* in-service register */
static u8 g_pic_imr = 0xB8; /* interrupt mask register: IRQ0/1/2/6 open, as a PC BIOS leaves it */
static u8 g_pic_ocw3;       /* last OCW3: bit 0 selects ISR instead of IRR */

/* Video register traffic, counted so a display-driver personality problem can
 * be told apart from an emulation problem: a driver that never reads the
 * CRTC/sequencer/graphics-controller registers cannot be judging the card by
 * what they contain.  Order: 3C0 3C1 3C4 3C5 3CE 3CF 3D4 3D5 3DA 3BA. */
static unsigned long g_vreg_in[10], g_vreg_out[10];

static int vreg_slot(u16 port)
{
    switch (port) {
    case 0x3C0: return 0;
    case 0x3C1: return 1;
    case 0x3C4: return 2;
    case 0x3C5: return 3;
    case 0x3CE: return 4;
    case 0x3CF: return 5;
    case 0x3D4: return 6;
    case 0x3D5: return 7;
    case 0x3DA: return 8;
    case 0x3BA: return 9;
    default:    return -1;
    }
}

u16 emu_in_port(Emu *e, u16 port)
{
    g_io_ticks++;
    {
        u16 nic_val = 0;
        if (nic_in_port(port, &nic_val)) return nic_val;
    }
    {
        int vs = vreg_slot(port);
        if (vs >= 0) g_vreg_in[vs]++;
    }
    switch (port) {
    case 0x20:      /* PIC: OCW3 read register selected by g_pic_ocw3 */
        return (u16)((g_pic_ocw3 & 0x01) ? g_pic_isr : g_pic_irr);
    case 0x21:      /* PIC mask register (IMR) */
        return g_pic_imr;
    case 0x3DA:     /* VGA/EGA input status 1: alternate retrace bits */
        /* Reading this port resets the attribute controller's address/data
         * flip-flop, which is how every driver starts a palette write. */
        g_ega_attr_flip = 0;
#ifdef UEFIDOS_HOST
        g_ega_status_reads++;
#endif
        return (u16)((g_io_ticks & 1) ? 0x09 : 0x00);
    case 0x3C4: return g_ega_seq_idx;               /* sequencer address     */
    case 0x3C5: return g_ega_sr[g_ega_seq_idx & 7];
    case 0x3CE: return g_ega_gc_idx;                /* graphics controller   */
    case 0x3CF: return g_ega_gc[g_ega_gc_idx & 15];
    case 0x3C0: case 0x3C1:
        /* The attribute controller has no real "read" on a stock EGA, but the
         * index/data flip-flop does decide what comes back: with a data cycle
         * armed the palette register answers, otherwise the index register.
         * Answering a hard zero made drivers that probe the card believe the
         * palette was all black. */
        {
            u8 v;
            if (g_ega_attr_flip) {
                u8 ix = (u8)(g_ega_attr_idx & 0x1F);
                v = (ix < 16) ? g_ega_ac[ix] : g_ega_ac[16];
                g_ega_attr_flip = 0;
            } else {
                v = g_ega_attr_idx;
                g_ega_attr_flip = 1;
            }
            return v;
        }
    case 0x3D4: return g_crtc_idx;
    case 0x3D5: return g_crtc_reg[g_crtc_idx & 31];
    case 0x3C8: return e->pal_index;
    case 0x3C9: {
        u16 idx = (u16)(e->pal_read_index + e->pal_read_phase / 3);
        u8 v = e->dac[(idx & 0xFF) * 3 + (e->pal_read_phase % 3)];
        e->pal_read_phase = (u8)((e->pal_read_phase + 1) % 768);
        return v;
    }
    case 0x60: {                /* keyboard data port: last scan code */
        u16 v = 0;
        if (e->kbd_out_valid) {
            v = e->kbd_irq_scan;
            e->kbd_out_valid = 0;
#ifdef UEFIDOS_HOST
            if (trace_kbd_env())
                fprintf(stderr, "[kbd] port60 read %02X (%s) at %04X:%04X\n", v,
                        (v & 0x80) ? "break" : "make", e->cs, e->ip);
#endif
        }
        return v;
    }
    case 0x40: {                /* PIT channel 0 counter: low byte, then high */
        u8 v = g_pit_lo_next ? (u8)(g_pit_latch >> 8) : (u8)(g_pit_latch & 0xFF);
        g_pit_lo_next = !g_pit_lo_next;
        return v;
    }
    case 0x43: return 0;        /* write-only on the real part */
    case 0x61: return 0x20;     /* timer gate / speaker off */
    case 0x92: return (u16)(e->a20_on ? 0x02 : 0x00); /* system control port A */
    case 0x64:                  /* keyboard controller status */
        return (u16)(0x14 | (e->kbd_out_valid ? 0x01 : 0x00));
    /* ---- Microsoft bus mouse (InPort) ---- */
    case 0x23C: {               /* data: nibble picked by the last command */
        g_card_in[0]++;
        u8 v = 0;
        if (g_bus_ctrl) {
            /* The card reports movement counters, not a position: the driver
             * sign-extends the 8-bit value it assembles from the two nibbles,
             * so each packet is a signed delta since the last one. */
            int x = g_bus_dx, y = g_bus_dy;
            switch (g_bus_cmd & 0xF0) {
            case 0x90: v = (u8)(x & 0x0F); break;
            case 0xB0: v = (u8)((x >> 4) & 0x0F); break;
            case 0xD0: v = (u8)(y & 0x0F); break;
            case 0xF0:
                /* The Y-high read is the only one MOUSE.DRV takes without
                 * masking, so this is where the card's switch bits live: the
                 * driver shifts the byte left by four (so AH = this byte's high
                 * nibble), does `not ax`, then `mov dl,ah / shr dl,3 / and dx,1`
                 * for the left button and `mov al,ah / and ax,2` for the right
                 * one.  Both switches are therefore ACTIVE LOW -- bit 7 = left
                 * released, bit 6 = middle released, bit 5 = right released --
                 * and an idle card reads 0xE0 here.  Returning 0x00 made Windows
                 * see both buttons held down for ever, so no click ever
                 * arrived. */
                v = (u8)(((y >> 4) & 0x0F) | 0xE0);
                if (e->mouse_buttons & 0x01) v = (u8)(v & ~0x80);   /* left down */
                if (e->mouse_buttons & 0x04) v = (u8)(v & ~0x40);   /* middle down */
                if (e->mouse_buttons & 0x02) v = (u8)(v & ~0x20);   /* right down */
                break;
            default:
                /* Packet end (selector 00h): the driver does not read data
                 * here, it only uses this write to restart the packet. */
                v = 0;
                break;
            }
        }
        bus_trace(e, "in ", 0x23C, v);
        return v;
    }
    case 0x23D: g_card_in[1]++; bus_trace(e, "in ", 0x23D, g_bus_latch); return g_bus_latch;
    case 0x23E: {               /* control register read-back */
        g_card_in[2]++;
        /* The card answers with the register it holds and then forces its
         * low four bits to 1: bit 0 is the interrupt latch, so the first
         * read after the enable returns 0Eh (no interrupt pending) and
         * every read after that 0Fh (interrupt latched, which is what the
         * card reports once it has been touched).  Windows 1.04's driver
         * needs exactly this change of value -- see the block above.
         *
         * Windows 2.10's MOUSE.DRV probes the same register differently: it
         * reads it in a tight loop across three timer ticks, ORs the low
         * nibbles together and looks the result up in a nine-entry table
         * (file offset 0x20b of MOUSE.DRV, cs:[0x659+2*n]); nibble 0..8 is a
         * "card found", anything above gives up and the guest ends up with no
         * mouse driver at all.  0Fh is the last value it refuses, which is why
         * 2.10 keeps the pointer out of Windows' hands.  The real hardware's
         * latch is therefore left as it is here (1.x depends on it) and the
         * alternative nibble is reachable through UEFIDOS_CARD_STAT, a
         * host-only calibration hook for that work. */
        u8 v = g_bus_read;
        g_bus_read = (u8)(g_bus_read | 0x0F);
#ifdef UEFIDOS_HOST
        {
            static int ov = -2;
            if (ov == -2) {
                const char *s = getenv("UEFIDOS_CARD_STAT");
                ov = s ? (int)strtol(s, 0, 16) : -1;
            }
            if (ov >= 0) v = (u8)((g_bus_read & 0xF0) | ((u8)ov & 0x0F));
        }
#endif
        bus_trace(e, "in ", 0x23E, v);
        return v;
    }
    case 0x23F: g_card_in[3]++; bus_trace(e, "in ", 0x23F, g_bus_ctrl); return g_bus_ctrl;
    default: return 0;
    }
}

void emu_out_port(Emu *e, u16 port, u16 val)
{
    {
        int vs = vreg_slot(port);
        if (vs >= 0) g_vreg_out[vs]++;
    }
    if (nic_out_port(port, val)) return;
    switch (port) {
    case 0x20:      /* PIC: OCW1 (mask) / OCW3 (read select) / EOI */
        if (val & 0x10) {
            g_pic_imr = (u8)(val & 0xFF);
        } else if (val & 0x08) {
            g_pic_ocw3 = (u8)(val & 0x07);
        } else if ((val & 0xFF) == 0x20) {
            int i;
            for (i = 0; i < 8; i++) {
                if (g_pic_isr & (1u << i)) {
                    g_pic_isr = (u8)(g_pic_isr & ~(1u << i));
                    break;
                }
            }
        }
        break;
    case 0x21:      /* PIC mask register */
        g_pic_imr = (u8)(val & 0xFF);
        break;
    case 0x43:      /* PIT command: 00h = latch channel 0 (mode/reload ignored) */
        if ((val & 0xC0) == 0x00) {
            g_pit_latch = pit_count_now();
            g_pit_lo_next = 0;
        }
        break;
    case 0x3C4: g_ega_seq_idx = (u8)(val & 7); break;
    case 0x3C5:
        g_ega_sr[g_ega_seq_idx & 7] = (u8)val;
        if ((g_ega_seq_idx & 7) == 2) g_ega_map_mask = (u8)(val & 0x0F);
        break;
    case 0x3CE: g_ega_gc_idx = (u8)(val & 15); break;
    case 0x3CF:
        g_ega_gc[g_ega_gc_idx & 15] = (u8)val;
        switch (g_ega_gc_idx & 15) {
        case 4: g_ega_read_map = (u8)(val & 0x03); break;
        case 5: g_ega_gc_mode = (u8)val; break;
        case 8: g_ega_bitmask = (u8)val; break;
        default: break;
        }
        break;
    case 0x3C0:
        /* The attribute port carries an index and then data; a flip-flop in the
         * card decides which one it is (reading 3DA clears it as well). */
        if (!g_ega_attr_flip) {
            g_ega_attr_idx = (u8)(val & 0x1F);
        } else {
            u8 ix = (u8)(g_ega_attr_idx & 0x1F);
#ifdef UEFIDOS_HOST
            g_ega_ac_writes++;
#endif
            if (ix < 16) {
                g_ega_ac[ix] = (u8)(val & 0x3F);
                /* bit 5 of the index selects the upper palette bank; only the
                 * low bank drives the sixteen colours on screen here */
                if (!(g_ega_attr_idx & 0x20))
                    emu_ega_palette_reg(e, ix, (u8)(val & 0x3F));
            } else if (ix == 0x10) {
                g_ega_ac[16] = val;
            }
        }
        g_ega_attr_flip ^= 1;
        break;
    case 0x3D4: g_crtc_idx = (u16)(val & 0x1F); break;
    case 0x3D5: g_crtc_reg[g_crtc_idx & 31] = (u8)val; break;
    case 0x3C7: e->pal_read_index = (u16)(val & 0xFF); e->pal_read_phase = 0; break;
    case 0x3C8: e->pal_index = (u16)(val & 0xFF); e->pal_phase = 0; break;
    case 0x3C9:
        e->dac[(e->pal_index & 0xFF) * 3 + (e->pal_phase % 3)] = (u8)(val & 0x3F);
        e->pal_phase = (u8)((e->pal_phase + 1) % 3);
        if (e->pal_phase == 0) e->pal_index = (u16)((e->pal_index + 1) & 0xFF);
        break;
    case 0x3D8:     /* CGA mode control: intensity bit for the 4-colour modes */
        if (e->gfx_kind) {
            e->cga_int = (u8)((val & 0x10) ? 1 : 0);
            emu_cga_palette(e);
        }
        break;
    case 0x3D9:     /* CGA colour select: palette bit 5, background 0..15 */
        if (e->gfx_kind) {
            e->cga_pal = (u8)((val >> 5) & 1);
            e->cga_bg = (u8)(val & 0x0F);
            emu_cga_palette(e);
        }
        break;
    case 0x92:      /* System Control Port A: bit 1 = A20 enable */
        e->a20_on = (val & 0x02) ? 1 : 0;
        break;
    case 0x64:      /* keyboard controller command port */
        if (val == 0xDD) e->a20_on = 1;
        else if (val == 0xDF) e->a20_on = 0;
        else if (val == 0xD1) g_kbc_pending_out = 1;
        break;
    /* ---- Microsoft bus mouse (InPort) ---- */
    case 0x23D:     /* signature/latch, written back by the probe */
        g_card_out[1]++;
        g_bus_latch = (u8)val;
        bus_trace(e, "out", 0x23D, val);
        break;
    case 0x23E:     /* control: 90h/0B0h = X low/high, 0D0h/0F0h = Y low/high */
        g_card_out[2]++;
        /* The register keeps the written selector in bits 6-7 (and the hold
         * counter in bit 7) and reads back with its low four bits set, so
         * the driver sees 0Fh -- except for the very first read after the
         * card was enabled, which the config write below seeds with 0Eh.
         * Bit 4 is DISABLE_IRQ on the real card; a cleared bit 4 is what
         * makes the low interrupt bit flaky there, but a stable 0Fh is
         * what both our drivers cope with. */
        g_bus_cmd = (u8)(val | 0x0F);
        g_bus_read = (u8)(val | 0x0F);
        /* Selecting 00h is how MOUSE.DRV closes a packet (it writes 00h and
         * never reads), so this -- not a read -- is where the movement
         * counters restart.  Clearing them on a read that never happens made
         * every later interrupt report the same delta again, which Windows saw
         * as a permanent drag: menus never opened, clicks never landed. */
        if ((val & 0xF0) == 0x00) {
            g_bus_dx = 0;
            g_bus_dy = 0;
        }
        bus_trace(e, "out", 0x23E, val);
        break;
    case 0x23F:     /* config: 91h = 8255 mode set, which enables the card */
        g_card_out[3]++;
        g_bus_ctrl = (u8)val;
        if (val & 0x91) {
            /* "Device active" also clears the interrupt latch: the first
             * control read now reports 0Eh, the ones after it 0Fh. */
            g_bus_read = (u8)0x0E;
            g_bus_latch = 0x5A;
        }
        bus_trace(e, "out", 0x23F, val);
        break;
    case 0x60:      /* keyboard controller data port (output-port byte) */
        if (g_kbc_pending_out) {
            g_kbc_pending_out = 0;
            e->a20_on = (val & 0x02) ? 1 : 0;
        }
        break;
    default: break;
    }
}

#ifdef UEFIDOS_HOST
/* UEFIDOS_WATCH=<linear addr in hex>: log every byte write there together with
 * the instruction that did it.  Invaluable when a program dies on a corrupted
 * return address and you need the store that wrecked it. */
static long g_watch_lo = -2, g_watch_hi = -2;
static void watch_write(Emu *e, u32 a, u8 v)
{
    if (g_watch_lo == -2) {
        const char *w = getenv("UEFIDOS_WATCH");
        g_watch_lo = -1;
        g_watch_hi = -1;
        if (w && *w) {
            unsigned long lo = 0, hi = 0;
            if (sscanf(w, "%lx-%lx", &lo, &hi) == 2) { g_watch_lo = (long)lo; g_watch_hi = (long)hi; }
            else if (sscanf(w, "%lx", &lo) == 1) { g_watch_lo = (long)lo; g_watch_hi = (long)lo; }
        }
    }
    if (g_watch_lo < 0 || (long)a < g_watch_lo || (long)a > g_watch_hi) return;
    FILE *f = fopen("build/watch.txt", "a");
    if (!f) return;
    fprintf(f, "write %02X at %05lX from %04X:%04X  AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X SP=%04X DS=%04X ES=%04X SS=%04X  bytes %02X %02X %02X\n",
            v, (unsigned long)a, e->cs, e->ip, e->ax, e->bx, e->cx, e->dx,
            e->si, e->di, e->bp, e->sp, e->ds, e->es, e->ss,
            emu_rb(e, e->cs, e->ip), emu_rb(e, e->cs, (u16)(e->ip + 1)),
            emu_rb(e, e->cs, (u16)(e->ip + 2)));
    fclose(f);
}
#else
#define watch_write(e, a, v) ((void)0)
#endif

#ifdef UEFIDOS_HOST
static FILE *g_io_trace;
static int g_io_trace_on = -1;
static unsigned long g_io_n;
static void trace_io(u16 port, int is_in, u16 val)
{
    if (g_io_trace_on < 0) {
        g_io_trace_on = getenv("UEFIDOS_TRACE_PORTS") ? 1 : 0;
        if (g_io_trace_on) g_io_trace = fopen("build/port_trace.txt", "w");
    }
    if (!g_io_trace_on || !g_io_trace) return;
    g_io_n++;
    if (g_io_n <= 200 || (g_io_n % 500) == 0) {
        fprintf(g_io_trace, "%7lu %s %04X = %04X\n", g_io_n, is_in ? "IN " : "OUT", port, val);
        fflush(g_io_trace);
    }
}
#else
#define trace_io(port, is_in, val) ((void)0)
#endif

/* ------------------------------------------------------------------ */
/* BIOS keyboard buffer (0040:001A head, 0040:001C tail, 0040:001E data) */
/* ------------------------------------------------------------------ */
/* Programs compiled against real DOS libraries (Digital Mars, Turbo C)
 * test for a key by looking at these BIOS variables instead of calling
 * INT 16h, so the emulator has to fill in the buffer like the BIOS does. */
#define KBD_SEG     0x40
#define KBD_HEAD    0x1A
#define KBD_TAIL    0x1C
#define KBD_BUF     0x1E
#define KBD_BUF_LEN 30      /* 15 two-byte entries */

static int kbd_scan_of(int c)
{
    if (c >= 'a' && c <= 'z') c -= 32;
    switch (c) {
    case 0x1B: return 0x01;
    case '1': return 0x02; case '2': return 0x03; case '3': return 0x04;
    case '4': return 0x05; case '5': return 0x06; case '6': return 0x07;
    case '7': return 0x08; case '8': return 0x09; case '9': return 0x0A;
    case '0': return 0x0B; case '-': return 0x0C; case '=': return 0x0D;
    case 8:   return 0x0E; case 9:   return 0x0F;
    case 'Q': return 0x10; case 'W': return 0x11; case 'E': return 0x12;
    case 'R': return 0x13; case 'T': return 0x14; case 'Y': return 0x15;
    case 'U': return 0x16; case 'I': return 0x17; case 'O': return 0x18;
    case 'P': return 0x19; case '[': return 0x1A; case ']': return 0x1B;
    case 13:  return 0x1C;
    case 'A': return 0x1E; case 'S': return 0x1F; case 'D': return 0x20;
    case 'F': return 0x21; case 'G': return 0x22; case 'H': return 0x23;
    case 'J': return 0x24; case 'K': return 0x25; case 'L': return 0x26;
    case ';': return 0x27; case '\'': return 0x28; case '`': return 0x29;
    case '\\': return 0x2B;
    case 'Z': return 0x2C; case 'X': return 0x2D; case 'C': return 0x2E;
    case 'V': return 0x2F; case 'B': return 0x30; case 'N': return 0x31;
    case 'M': return 0x32; case ',': return 0x33; case '.': return 0x34;
    case '/': return 0x35; case ' ': return 0x39;
    default: return 0;
    }
}

static int kbd_count(Emu *e)
{
    int head = emu_rw(e, KBD_SEG, KBD_HEAD) - KBD_BUF;
    int tail = emu_rw(e, KBD_SEG, KBD_TAIL) - KBD_BUF;
    if (head < 0 || head > KBD_BUF_LEN - 2) head = 0;
    if (tail < 0 || tail > KBD_BUF_LEN - 2) tail = 0;
    return ((tail - head + KBD_BUF_LEN) % KBD_BUF_LEN) / 2;
}

/* Instruction budget for one DOS program on real firmware (no environment
 * variables there).  20 billion steps is ~5 hours at the ~1.1M instr/s the
 * UEFI build manages, i.e. effectively "no quota" for a user session, while a
 * program that spins forever still terminates instead of hanging the machine
 * until the power button. */
#define UEFIDOS_UEFI_STEP_LIMIT 20000000000ull

static u32 g_kbd_seq = 0;   /* bumped on every key delivery */
static u32 g_input_seq = 0; /* bumped on every key OR mouse event */

static void kbd_push(Emu *e, int scan, int ascii)
{
    int tail = emu_rw(e, KBD_SEG, KBD_TAIL) - KBD_BUF;
    if (tail < 0 || tail > KBD_BUF_LEN - 2) tail = 0;
    emu_wb(e, KBD_SEG, (u16)(KBD_BUF + tail), (u8)scan);
    emu_wb(e, KBD_SEG, (u16)(KBD_BUF + tail + 1), (u8)ascii);
    tail = (tail + 2) % KBD_BUF_LEN;
    emu_ww(e, KBD_SEG, KBD_TAIL, (u16)(KBD_BUF + tail));
    g_kbd_seq++;
    g_input_seq++;
}

static int kbd_pop(Emu *e, int *scan, int *ascii)
{
    int head = emu_rw(e, KBD_SEG, KBD_HEAD) - KBD_BUF;
    int tail = emu_rw(e, KBD_SEG, KBD_TAIL) - KBD_BUF;
    if (head < 0 || head > KBD_BUF_LEN - 2) head = 0;
    if (tail < 0 || tail > KBD_BUF_LEN - 2) tail = 0;
    if (head == tail) return 0;
    *scan = emu_rb(e, KBD_SEG, (u16)(KBD_BUF + head));
    *ascii = emu_rb(e, KBD_SEG, (u16)(KBD_BUF + head + 1));
    head = (head + 2) % KBD_BUF_LEN;
    emu_ww(e, KBD_SEG, KBD_HEAD, (u16)(KBD_BUF + head));
    return 1;
}

/* One byte for the hardware path.  Silently dropped when the FIFO is full: a
 * lost repeat is better than a wedged keyboard, and 8 entries is ten keys of
 * make+break. */
static void kbd_hw_queue(Emu *e, u8 sc)
{
    u8 nxt = (u8)((e->kbd_qt + 1) & 7);
    if (nxt == e->kbd_qh) return;
    e->kbd_q[e->kbd_qt] = sc;
    e->kbd_qt = nxt;
}

u16 g_i21_caller_cs = 0;
u16 g_i21_caller_ip = 0;

static int vector_is_ours(Emu *e, int n);

void emu_kbd_pump(Emu *e)
{
    int k, scan, asc;
    if (kbd_count(e) >= 15) return;
    k = plat_kbd_poll();
    if (k < 0) return;
    if (k & 0x100) { scan = k & 0xFF; asc = 0; }
    else { asc = k & 0xFF; scan = kbd_scan_of(asc); }
    /* A program that installed its own INT 9 handler (Windows 1.x/2.x keyboard
     * drivers) expects hardware-style delivery: latch the scan code for port
     * 60h and raise IRQ1 instead of writing into the BIOS buffer.
     *
     * The BREAK code is queued right behind the make code.  Firmware only ever
     * reports key presses (EFI_SIMPLE_TEXT_INPUT has no release event), so
     * without a synthetic break a driver that does typematic repeat -- which is
     * exactly what the Windows 1.x/2.x keyboard driver does -- sees the key as
     * held down for ever.  Symptom on real hardware: one press of the Down
     * arrow in Notepad scrolled many lines, because every repeat period
     * produced another cursor-down. */
    if (!vector_is_ours(e, 9)) {
        kbd_hw_queue(e, (u8)(scan & 0x7F));
        kbd_hw_queue(e, (u8)((scan & 0x7F) | 0x80));
        e->kbd_irq_pending = 1;
        return;
    }
    kbd_push(e, scan, asc);
}

int emu_kbd_peek(Emu *e)
{
    if (kbd_count(e) == 0) emu_kbd_pump(e);
    return kbd_count(e) > 0;
}

#ifdef UEFIDOS_HOST
static void dump_vram(Emu *e);   /* defined below: screen snapshot on a key wait */
#endif

/* The DOS API (api/dosapi.c) is reached from inside the emulator loop, but its
 * functions have no Emu pointer; the keyboard is the one service that needs
 * one. */
static Emu *g_emu_cur;

int emu_kbd_get_full(Emu *e, int *scan, int *ascii)
{    long guard = 0;
#ifdef UEFIDOS_HOST
    u32 start = plat_ticks_ms();    /* automated tests must not block forever */
    static long wait_ms = -1;
    static int guard_key = -2;
    if (wait_ms < 0) {
        const char *w = getenv("UEFIDOS_KBD_WAIT_MS");
        wait_ms = w ? atol(w) : 3000;
        if (wait_ms <= 0) wait_ms = 3000;
    }
    if (guard_key == -2) {
        /* Which key an unscripted wait reports.  ESC aborts most installers, so
         * menu-driven test runs set UEFIDOS_KBD_GUARD=ENTER and walk the
         * default path instead. */
        const char *g = getenv("UEFIDOS_KBD_GUARD");
        guard_key = 0x1B;
        if (g && *g) {
            if (!strcmp(g, "ENTER") || !strcmp(g, "CR")) guard_key = 0x0D;
            else if (!strcmp(g, "SPACE")) guard_key = 0x20;
            else if (!strcmp(g, "TAB")) guard_key = 0x09;
            else if (!strcmp(g, "ESC")) guard_key = 0x1B;
            else if (!strcmp(g, "UP")) guard_key = 0x100 | 0x48;
            else if (!strcmp(g, "DOWN")) guard_key = 0x100 | 0x50;
            else if (!strcmp(g, "RIGHT")) guard_key = 0x100 | 0x4D;
            else if (!strcmp(g, "LEFT")) guard_key = 0x100 | 0x4B;
            else guard_key = atoi(g);
        }
    }
#else
    const u32 wait_ms = 3000u;
    const int guard_key = 0x1B;
    /* Both are only read by the host-only block below; on the firmware build
       they exist just to keep this function's shape identical. */
    (void)wait_ms;
    (void)guard_key;
#endif
    /* repaint before blocking: a program that has just finished drawing and
     * then waits for a key would otherwise leave a half-painted frame on
     * screen (the flush used to happen only from do_int / the step loop) */
    emu_video_flush(e);
#ifdef UEFIDOS_HOST
    dump_vram(e);               /* the screen is complete: this is what a user sees */
#endif
    while (!kbd_pop(e, scan, ascii)) {
        emu_kbd_pump(e);
#ifdef UEFIDOS_HOST
        if ((u32)(plat_ticks_ms() - start) > (u32)wait_ms) {
            int k = guard_key;
            if (k & 0x100) { *scan = k & 0xFF; *ascii = 0; }
            else { *ascii = k & 0xFF; *scan = kbd_scan_of(*ascii); }
            return 1;
        }
#else
        if (++guard > 120000) { *scan = 0x01; *ascii = 27; return 1; }   /* safety net */
#endif
        plat_sleep_ms(2);
    }
    (void)guard;
    return 1;
}

/* DOS API 1.06: the console's read half.  Blocks like INT 16h AH=00 and reports
 * the same pair (ASCII in the low byte, 0 for an extended key; scan separately)
 * so a native program and a 16-bit guest see one keyboard. */
int emu_key_wait(int *scan)
{
    int sc = 0, asc = 0;
    if (!g_emu_cur) return 0;
    emu_kbd_get_full(g_emu_cur, &sc, &asc);
    if (scan) *scan = sc;
    return asc;
}

/* ------------------------------------------------------------------ */
/* memory helpers                                                      */
/* ------------------------------------------------------------------ */
/* emulated 80x25 colour text screen lives at 0xB8000; direct writes   */
/* mark it dirty so the host console can be refreshed.                 */
static int g_video_dirty = 0;

/* ---- incremental repaint bookkeeping -------------------------------------
 * Every VRAM byte written records the guest row and the pixel span it touched.
 * A flush then expands and blits only those rows and spans, instead of pushing
 * the whole 640x200 screen (scaled, 4 bytes per pixel) into the firmware
 * framebuffer.  A window drag or a pointer move changes a few hundred pixels,
 * so this is the difference between "responsive" and "slideshow". */
#define GFX_ROWS_MAX 800
static u8  g_row_dirty[GFX_ROWS_MAX];
static u16 g_row_lo[GFX_ROWS_MAX];
static u16 g_row_hi[GFX_ROWS_MAX];
static int g_dirty_all = 1;      /* the next repaint covers the whole frame */
static int g_ptr_shown;          /* software arrow baked into the frame */
static int g_ptr_x, g_ptr_y;


static void video_mark_span(int y, int x0, int x1)
{
    g_video_dirty = 1;
    if (y < 0 || y >= GFX_ROWS_MAX) { g_dirty_all = 1; return; }
    if (g_dirty_all) return;
    if (g_row_dirty[y]) {
        if (x0 < (int)g_row_lo[y]) g_row_lo[y] = (u16)x0;
        if (x1 > (int)g_row_hi[y]) g_row_hi[y] = (u16)x1;
    } else {
        g_row_dirty[y] = 1;
        g_row_lo[y] = (u16)x0;
        g_row_hi[y] = (u16)x1;
    }
}

/* Record one byte written at linear address a (non-VRAM writes just return). */
static void video_mark_addr(Emu *e, u32 a)
{
    if (g_ega_on && e->gfx_kind == 3 && a >= 0xA0000u && a < 0xB0000u) {
        /* Planar modes: the offset inside one plane gives the row and the
         * eight-pixel span, except for the banked 320/640x200 layouts where
         * even rows live in the first 8 KB bank and odd rows in the second. */
        u32 off = (a - 0xA0000u) & 0xFFFFu;
        int bpr = (int)(((int)e->gfx_w + 7) / 8);
        int y, x;
        if (bpr < 1) bpr = 1;
        if (e->video_mode == 0x0D || e->video_mode == 0x0E)
            y = (int)((off & 0x1FFFu) / (u32)bpr) * 2 + (int)((off >> 13) & 1u);
        else
            y = (int)(off / (u32)bpr);
        x = (int)(off % (u32)bpr) * 8;
        video_mark_span(y, x, x + 8);
        return;
    }
    if (e->gfx_kind && a >= 0xB8000u && a < 0xB8000u + 0x4000u) {
        /* CGA bitmap: two 8 KB fields of 80 bytes per row; even rows in the
         * first field, odd rows in the second (see cga_expand_rows). */
        u32 b = a - 0xB8000u;
        int bank = (int)((b >> 13) & 1u);
        u32 in_bank = b & 0x1FFFu;
        int ppb = (int)(e->gfx_w / 80u);          /* 8 pixels/byte at 640, 4 at 320 */
        if (ppb < 1) ppb = 1;
        int x0 = (int)(in_bank % 80u) * ppb;
        video_mark_span((int)(in_bank / 80u) * 2 + bank, x0, x0 + ppb);
        return;
    }
    if (a >= 0xA0000u && a < 0xA0000u + (u32)e->gfx_w * (u32)e->gfx_h) {
        u32 off = a - 0xA0000u;
        u32 w = (u32)e->gfx_w;
        int x = (int)(off % w);
        video_mark_span((int)(off / w), x, x + 1);
    }
}

#ifdef UEFIDOS_HOST
static void trace_vw(Emu *e, u32 rel, u8 v);
#else
#define trace_vw(e, rel, v) ((void)0)
#endif

/* ---- descriptor / segment resolution (386 phase) ------------------ */
static void parse_desc(const u8 *d, u32 *base, u32 *limit, u16 *attr)
{
    u32 l = (u32)d[0] | ((u32)d[1] << 8) | ((u32)(d[6] & 0x0F) << 16);
    u32 b = (u32)d[2] | ((u32)d[3] << 8) | ((u32)d[4] << 16) | ((u32)d[5] << 24);
    if (d[6] & 0x80) l = (l << 12) | 0xFFFu;          /* G: 4 KiB granularity */
    *base = b;
    *limit = l;
    *attr = (u16)((u16)d[5] | ((u16)d[6] << 8));
}

static int read_desc(Emu *e, u16 sel, u32 *base, u32 *limit, u16 *attr);

static int read_desc(Emu *e, u16 sel, u32 *base, u32 *limit, u16 *attr)
{
    u32 tbl = (sel & 4) ? DPMI_LDT_LIN : e->gdt_base;
    u32 idx = (u32)(sel >> 3) * 8u;
    u32 addr = (tbl + idx) & MEM_MASK;
    u8 d[8];
    int i;
    if (sel == 0) return 0;
    for (i = 0; i < 8; i++) d[i] = e->mem[(addr + (u32)i) & MEM_MASK];
    parse_desc(d, base, limit, attr);
    return 1;
}

/* Resolve a selector to its linear base (and limit).  Real mode is the
 * classic sel<<4; protected mode walks the descriptor table, with the segment
 * cache used only as a memo keyed on the selector value so a stale entry can
 * never produce a wrong base. */
static u32 seg_resolve(Emu *e, u16 sel, u32 *limit)
{
    int i;
    u32 b, l = 0xFFFFu;
    u16 a = 0;
    if (!(e->cr0 & CR0_PE)) {
        if (limit) *limit = 0xFFFFu;
        return (u32)sel << 4;
    }
    if (sel == 0) {
        if (limit) *limit = e->ram_size - 1u;
        return 0;
    }
    for (i = 0; i < 6; i++) {
        if (e->seg[i].valid && e->seg[i].sel == sel) {
            if (limit) *limit = e->seg[i].limit;
            return e->seg[i].base;
        }
    }
    if (read_desc(e, sel, &b, &l, &a)) {
        if (limit) *limit = l;
        return b;
    }
    if (limit) *limit = 0xFFFFu;
    return (u32)sel << 4;
}

/* Linear address of seg:off for an access of n bytes; enforces the segment
 * limit in protected mode (a violation latches e->pm_fault).
 *
 * In real mode the address wraps at 1 MB unless the A20 gate is enabled --
 * exactly like a PC whose A20 line is still masked.  DOS-era loaders depend on
 * this: EXEPACK's unpacker reads its compressed stream with DS:SI pairs such as
 * FF69:FFF4, which only alias the intended 0F684 when the 20th address bit is
 * dropped.  With a flat 16 MB real-mode memory model those reads return
 * garbage and the stub reports "Packed file is corrupt". */
static u32 lin_of(Emu *e, u16 sel, u32 off, u32 n)
{
    /* Real mode is the hot path: the base really is sel*16 with no limit check,
     * and seg_resolve() is a non-trivial function (descriptor cache + LDT
     * walk).  Skipping it here speeds up every instruction fetch and every
     * operand access in real-mode code, which is where DOS programs live. */
    if (!(e->cr0 & CR0_PE)) {
        u32 rlin = ((u32)sel << 4) + off;
        if (!e->a20_on) rlin &= 0xFFFFFu;
        return rlin & MEM_MASK;
    }
    u32 limit = 0xFFFFu;
    u32 base = seg_resolve(e, sel, &limit);
    if ((e->cr0 & CR0_PE) && ((u64)off + n - 1u) > (u64)limit) {
        e->pm_fault = 1;
        e->pm_fault_addr = base + off;
        return 0;
    }
    u32 lin = base + off;
    if (!(e->cr0 & CR0_PE) && !e->a20_on) lin &= 0xFFFFFu;
    return lin & MEM_MASK;
}

/* Real-mode address map of a plain 640 KB PC.
 *
 * Conventional memory ends at 9FFFFh.  The upper memory area (C0000h-EFFFFh)
 * is adapter ROM: writes are dropped and reads return FFh, so a program cannot
 * quietly keep data in a region that is not RAM on real hardware -- real-mode
 * Windows 1.x rebuilds the DOS arena itself and relies on that behaviour (it
 * puts a bootstrap MCB at segment FFFEh, which a real machine silently
 * discards).  The F0000h-FFFFFh window is UEFI-DOS's own service area (magic
 * vectors, SFT, SDA, DPB, PS/2 ROM identity bytes), so it stays writable.
 * Extended memory (>= 100000h) needs an XMS driver we do not provide, so it
 * reads as FFh too.
 *
 * Protected mode is deliberately exempt: DPMI's flat selectors resolve through
 * our own descriptors to the real backing store (the DPMI LDT/IDT/GDT live at
 * 0F00000h and the client may own megabytes). */
static int noram_lin(const Emu *e, u32 lin)
{
    if (e->cr0 & CR0_PE) return 0;
    /* the high memory area: 64 KB-16 above 1 MB, reachable in real mode through
     * FFFF:0010 once the A20 gate is open and XMS has handed the HMA out */
    if (lin >= 0x100000u) {
        if (lin < 0x110000u && emu_xms_hma_claimed() && e->a20_on) return 0;
        return 1;
    }
    return lin >= 0xC0000u && lin < 0xF0000u;
}

u8 emu_rb(Emu *e, u16 seg, u16 off)
{
    u32 a = lin_of(e, seg, off, 1);
    if (noram_lin(e, a)) return 0xFF;
    if (g_ega_on && e->gfx_kind == 3 && a >= 0xA0000u && a < 0xB0000u)
        return ega_read_byte(a - 0xA0000u);  /* the selected plane, not RAM */
    return e->mem[a];
}

/* 32-bit-offset variants used by 386 code paths */
u8 emu_rb32(Emu *e, u16 seg, u32 off)
{
    u32 a = lin_of(e, seg, off, 1);
    if (noram_lin(e, a)) return 0xFF;
    if (g_ega_on && e->gfx_kind == 3 && a >= 0xA0000u && a < 0xB0000u)
        return ega_read_byte(a - 0xA0000u);  /* the selected plane, not RAM */
    return e->mem[a];
}
#ifdef UEFIDOS_HOST
static void wwatch(Emu *e, u32 a, u8 v);     /* defined below; both write paths use it */
#endif

/* ---- emulated CPU clock control -----------------------------------------
 * The guest sees a CPU that runs as fast as the host interpreter allows.  A
 * program can ask for less (a "clock" knob, the mirror image of overclocking)
 * through INT E0h AL=22h; asking for more than 100 is clamped, because the
 * hardware ceiling is the host itself.  Throttling works by measuring the
 * free-running rate once and then sleeping off the excess. */
static int g_cpu_speed_pct = 100;
static u64 g_thr_steps;                 /* baseline step count            */
static u32 g_thr_ms;                    /* baseline host milliseconds     */
static u32 g_thr_ppm;                   /* measured steps per millisecond */

int emu_cpu_speed_set(int pct)
{
    if (pct < 5) pct = 5;
    if (pct > 100) pct = 100;           /* the host is the ceiling */
    g_cpu_speed_pct = pct;
    g_thr_ms = 0;                        /* re-baseline on the next tick */
    return g_cpu_speed_pct;
}
int emu_cpu_speed_get(void) { return g_cpu_speed_pct; }

static void cpu_throttle(u64 steps, u32 now_ms)
{
    /* At full speed the emulator must behave exactly as if this never
     * existed: the pacing tick also drives the mouse pump, and any extra work
     * or clock read here perturbs the pointer. */
    if (g_cpu_speed_pct >= 100) { g_thr_ms = 0; return; }
    if (!g_thr_ms) { g_thr_steps = steps; g_thr_ms = now_ms ? now_ms : 1; return; }
    u32 dms = now_ms - g_thr_ms;
    if (dms < 20) return;
    u64 dsteps = steps - g_thr_steps;
    u32 ppm = (u32)(dsteps / dms);
    if (ppm) g_thr_ppm = ppm;            /* only trusted at full speed... */
    if (g_cpu_speed_pct >= 100 || !g_thr_ppm) {
        g_thr_steps = steps; g_thr_ms = now_ms; return;
    }
    u64 allow = (u64)dms * g_thr_ppm / 100ull * (u64)g_cpu_speed_pct / 100ull;
    if (dsteps > allow) {
        u64 excess_ms = (dsteps - allow) * 1000ull / (u64)g_thr_ppm;
        if (excess_ms > 50) excess_ms = 50;
        if (excess_ms) plat_sleep_ms((u32)excess_ms);
        g_thr_steps = steps; g_thr_ms = plat_ticks_ms() & 0xFFFFFFFFu;
    } else if (dsteps < allow / 2) {
        g_thr_steps = steps; g_thr_ms = now_ms;
    }
}
void emu_wb32(Emu *e, u16 seg, u32 off, u8 v)
{
    u32 a = lin_of(e, seg, off, 1);
    if (e->pm_fault) return;
    if (noram_lin(e, a)) return;             /* ROM / absent RAM: write dropped */
#ifdef UEFIDOS_HOST
    wwatch(e, a, v);                         /* 32-bit-offset stores are guest stores too */
#endif
    watch_write(e, a, v);
    if (g_ega_on && e->gfx_kind == 3 && a >= 0xA0000u && a < 0xB0000u) {
        ega_write_byte(a - 0xA0000u, v);   /* planar store: map mask decides */
        if (e->gfx_w) video_mark_addr(e, a); else g_video_dirty = 1;
        return;
    }
    e->mem[a] = v;
    if (e->gfx_w) video_mark_addr(e, a);
    else if (a >= 0xB8000u && a < 0xB8000u + 80u * 25u * 2u) g_video_dirty = 1;
    if (a >= 0xB8000u && a < 0xB8000u + 80u * 25u * 2u) trace_vw(e, a - 0xB8000u, v);
}
u16 emu_rw32(Emu *e, u16 seg, u32 off)
{
    return (u16)(emu_rb32(e, seg, off) | ((u16)emu_rb32(e, seg, off + 1) << 8));
}
void emu_ww32(Emu *e, u16 seg, u32 off, u16 v)
{
    emu_wb32(e, seg, off, (u8)v);
    emu_wb32(e, seg, off + 1, (u8)(v >> 8));
}
u32 emu_rd32(Emu *e, u16 seg, u32 off)
{
    return (u32)emu_rw32(e, seg, off) | ((u32)emu_rw32(e, seg, off + 2) << 16);
}
void emu_wd32(Emu *e, u16 seg, u32 off, u32 v)
{
    emu_ww32(e, seg, off, (u16)v);
    emu_ww32(e, seg, off + 2, (u16)(v >> 16));
}
#ifdef UEFIDOS_HOST
static void trace_vw(Emu *e, u32 rel, u8 v)
{
    static FILE *f = NULL;
    static long left = -1;
    if (left < 0) {
        const char *s = getenv("UEFIDOS_TRACE_VRAM");
        left = s ? atol(s) : 0;
        if (left) f = fopen("build/vram_write.txt", "w");
    }
    if (!f || left <= 0) return;
    left--;
    fprintf(f, "off=%05X <- %02X '%c'  at %04X:%04X bytes %02X %02X %02X %02X  AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X ES=%04X\n",
            rel, v, (v >= 32 && v < 127) ? v : '.', e->cs, e->ip,
            emu_rb(e, e->cs, (u16)(e->ip - 1)), emu_rb(e, e->cs, e->ip),
            emu_rb(e, e->cs, (u16)(e->ip + 1)), emu_rb(e, e->cs, (u16)(e->ip + 2)),
            e->ax, e->bx, e->cx, e->dx, e->si, e->di, e->es);
    fflush(f);
}
#else
#define trace_vw(e, rel, v) ((void)0)
#endif

#ifdef UEFIDOS_HOST
/* UEFIDOS_TRACE_TICKW=1: report every guest write to the BIOS tick counter at
 * 0040:006C.  The emulator owns that location (it rewrites it every 4096 steps
 * from e->bios_ticks), so a guest that maintains its own count there gets its
 * value overwritten a few thousand instructions later.  Windows 1.x decides when
 * a second has passed from this variable, so "the clock applet never advances"
 * is exactly what that fight looks like from the outside. */
static int trace_tickw(void)
{
    static int on = -1;
    if (on < 0) on = getenv("UEFIDOS_TRACE_TICKW") ? 1 : 0;
    return on;
}

/* UEFIDOS_WATCH_WRITE=<hex linear>[:<len>] -- report every guest write into a
 * small window of memory together with the instruction that made it.  This is
 * how to answer "who was supposed to initialise this word?": point it at the
 * word and read the CS:IP of the writes (or find that there are none). */
static u32 g_ww_base;
static u32 g_ww_len = 2;
static int g_ww_on = -1;
static unsigned g_ww_count;

static void wwatch_init(void)
{
    const char *s = getenv("UEFIDOS_WATCH_WRITE");
    g_ww_on = 0;
    if (!s || !*s) return;
    g_ww_base = (u32)strtoul(s, NULL, 16);
    const char *c = strchr(s, ':');
    if (c) {
        u32 n = (u32)strtoul(c + 1, NULL, 16);
        if (n) g_ww_len = n;
    }
    g_ww_on = 1;
    fprintf(stderr, "[wwatch] watching writes to %05lX..%05lX\n",
            (unsigned long)g_ww_base, (unsigned long)(g_ww_base + g_ww_len - 1));
}

/* UEFIDOS_FORCE=<hex linear>:<hex word> -- keep forcing one word of guest memory
 * to a value.  Diagnostic only: it answers "would this cell change the outcome?"
 * without having to find the code that is supposed to write it. */
static void force_cell(Emu *e)
{
    static int on = -1;
    static u32 lin;
    static u16 val;
    if (on < 0) {
        const char *s = getenv("UEFIDOS_FORCE");
        on = 0;
        if (s && *s) {
            unsigned l = 0, v = 0;
            if (sscanf(s, "%x:%x", &l, &v) == 2) {
                lin = l;
                val = (u16)v;
                on = 1;
                fprintf(stderr, "[force] keeping %05lX at %04X\n",
                        (unsigned long)lin, (unsigned)val);
            }
        }
    }
    if (on <= 0) return;
    if (lin + 1 < e->ram_size) {
        e->mem[lin] = (u8)(val & 0xFF);
        e->mem[lin + 1] = (u8)(val >> 8);
    }
}

static void wwatch(Emu *e, u32 a, u8 v)
{
    if (g_ww_on < 0) wwatch_init();
    if (g_ww_on <= 0) return;
    if (a < g_ww_base || a >= g_ww_base + g_ww_len) return;
    if (g_ww_count < 64)
        fprintf(stderr, "[wwatch] write %02X to %05lX at %04X:%04X\n",
                (unsigned)v, (unsigned long)a, e->cs, e->ip);
    g_ww_count++;
}
#endif

void emu_wb(Emu *e, u16 seg, u16 off, u8 v)
{
    u32 a = lin_of(e, seg, off, 1);
    if (e->pm_fault) return;
    if (noram_lin(e, a)) return;             /* ROM / absent RAM: write dropped */
#ifdef UEFIDOS_HOST
    if ((a & 0xFFFFCu) == 0x46Cu && trace_tickw())
        fprintf(stderr, "[tickw] guest wrote %02X to 0040:%04X at %04X:%04X\n",
                (unsigned)v, (unsigned)off, e->cs, e->ip);
    wwatch(e, a, v);
#endif
    watch_write(e, a, v);
    if (g_ega_on && e->gfx_kind == 3 && a >= 0xA0000u && a < 0xB0000u) {
        ega_write_byte(a - 0xA0000u, v);   /* planar store: map mask decides */
        if (e->gfx_w) video_mark_addr(e, a); else g_video_dirty = 1;
        return;
    }
    e->mem[a] = v;
    if (e->gfx_w) video_mark_addr(e, a);
    else if (a >= 0xB8000u && a < 0xB8000u + 80u * 25u * 2u) g_video_dirty = 1;
    if (a >= 0xB8000u && a < 0xB8000u + 80u * 25u * 2u) trace_vw(e, a - 0xB8000u, v);
}
u16 emu_rw(Emu *e, u16 seg, u16 off)
{
    return (u16)(emu_rb(e, seg, off) | ((u16)emu_rb(e, seg, (u16)(off + 1)) << 8));
}
void emu_ww(Emu *e, u16 seg, u16 off, u16 v)
{
    emu_wb(e, seg, off, (u8)v);
    emu_wb(e, seg, (u16)(off + 1), (u8)(v >> 8));
}
u32 emu_rd(Emu *e, u16 seg, u16 off)
{
    return (u32)emu_rw(e, seg, off) | ((u32)emu_rw(e, seg, (u16)(off + 2)) << 16);
}
void emu_wd(Emu *e, u16 seg, u16 off, u32 v)
{
    emu_ww(e, seg, off, (u16)v);
    emu_ww(e, seg, (u16)(off + 2), (u16)(v >> 16));
}

/* The guest screen lives in emulated VRAM, so a program that paints with
 * INT 10h already updates it.  Console text streams through INT 21h can dirty
 * it hundreds of times per second, and every flush rewrites 25 rows, so the
 * mirror is throttled; the force flush at the end of emu_run catches up. */
static u32 g_last_flush_ms = 0;
/* frames actually presented since reset (CONFIG.SYS PERFLOG=ON reports it) */
static u64 g_flush_count = 0;
/* int g_perf_log: print "[perf] steps= ms= ips= frames=" to the serial port
 * every ~2M guest instructions.  Off by default (CONFIG.SYS PERFLOG=ON); it is
 * the only way to tell whether a slow program is slow because of the
 * emulator or because of its own drawing. */
int g_perf_log = 0;
/* The step ring is a 13-register record per instruction: invaluable for a
 * post-mortem trace, but it is not free, so it is off unless asked for:
 * CONFIG.SYS `RINGLOG=ON`, or -- on the host harness only -- the environment
 * variable UEFIDOS_RINGLOG=1 (see ring_trace_env() below). */
int g_ring_trace = 0;
#ifdef UEFIDOS_HOST
static int ring_trace_env(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("UEFIDOS_RINGLOG");
        cached = (v && (v[0] == '1' || v[0] == 'y' || v[0] == 'Y' || v[0] == 'o' || v[0] == 'O')) ? 1 : 0;
    }
    return cached;
}
#endif
#ifdef UEFIDOS_HOST
/* UEFIDOS_WATCH_LOWMEM=1: halt as soon as the interrupt vector table stops
 * looking like a vector table.  Writing to segment 0 means a program computed
 * its buffer from a pointer it should not trust; the ring dump that follows
 * names the instruction, which is the only way to see a guest-side `rep movs`
 * to a zero segment (DOS-call buffers are guarded separately, by
 * UEFIDOS_TRACE_LOWMEM in int21.c). */
static int lowmem_watch_env(void)
{
    static int cached = -1;
    if (cached < 0) cached = getenv("UEFIDOS_WATCH_LOWMEM") ? 1 : 0;
    return cached;
}
#endif
static u32 g_fw_pump_ms = 0;    /* last plat_pump_events() call (firmware input) */
static u32 g_mouse_pump_ms = 0; /* last plat_mouse_poll() call (see the loop) */

/* CGA modes 4/5/6 keep their pixels at B8000 in the even/odd interleaved
 * layout, packed 2 (mode 4/5) or 1 (mode 6) bits per pixel.  They are expanded
 * into a linear 8bpp buffer here so every platform colour path stays a plain
 * palette lookup. */
static u8 g_expand[640 * 200];

/* software pointer: an arrow blitted into the frame we are about to show */
static const char *g_arrow[12] = {
    "X           ",
    "XX          ",
    "X.X         ",
    "X..X        ",
    "X...X       ",
    "X....X      ",
    "X.....X     ",
    "X......X    ",
    "X.......X   ",
    "X....XXXXX  ",
    "X..X..X     ",
    "X.X X..X    "
};

/* pixels the pointer overwrote in a *linear* framebuffer (which is real guest
 * VRAM, so they are put back before the next frame is drawn) */
static int g_cur_prev_n;
static u32 g_cur_prev_off[256];
static u8  g_cur_prev_val[256];

static void pointer_undo(u8 *fb)
{
    for (int i = 0; i < g_cur_prev_n; i++) fb[g_cur_prev_off[i]] = g_cur_prev_val[i];
    g_cur_prev_n = 0;
}

static void cga_expand_into(Emu *e, u8 *dstbuf, const u8 *rows, const u16 *lo,
                            const u16 *hi, int all)
{
    const u8 *src = e->mem + 0xB8000;
    int w = (int)e->gfx_w, h = (int)e->gfx_h;
    for (int y = 0; y < h; y++) {
        int x0 = 0, x1 = w;
        if (!all && rows) {
            if (!rows[y]) continue;
            if (lo && hi) {
                x0 = (int)lo[y];
                x1 = (int)hi[y];
                if (x0 < 0) x0 = 0;
                if (x1 > w) x1 = w;
                if (x1 <= x0) continue;
            }
        }
        const u8 *row = src + (y >> 1) * 80 + ((y & 1) ? 0x2000 : 0);
        u8 *dst = dstbuf + (u32)y * (u32)w;
        if (e->gfx_kind == 2) {
            for (int x = x0; x < x1; x++)
                dst[x] = (u8)((row[x >> 3] >> (7 - (x & 7))) & 1);
        } else {
            for (int x = x0; x < x1; x++)
                dst[x] = (u8)((row[x >> 2] >> (6 - ((x & 3) << 1))) & 3);
        }
    }
}

/* Mark the 12x12 software arrow: its old home has to be re-expanded from VRAM
 * (so the pixels under it come back) and both homes have to be blitted. */
static void pointer_mark(int on, int x, int y, int w, int h)
{
    if (!on) return;
    for (int r = 0; r < 12; r++) {
        int py = y + r;
        if (py < 0 || py >= h) continue;
        int px0 = x, px1 = x + 12;
        if (px0 < 0) px0 = 0;
        if (px1 > w) px1 = w;
        if (px1 <= px0) continue;
        video_mark_span(py, px0, px1);
    }
}

#ifdef UEFIDOS_HOST
/* UEFIDOS_GFX_VERIFY=1: the incremental repaint is the one part of the video
 * path that can silently leave stale pixels behind (a row that was marked but
 * only partially copied, a span that was never expanded).  After every flush,
 * expand the whole CGA bitmap a second time into a scratch frame and compare.
 * A mismatch is reported with the first offending pixel. */
static int gfx_verify_on(void)
{
    static int on = -1;
    if (on < 0) {
        const char *v = getenv("UEFIDOS_GFX_VERIFY");
        on = (v && *v && *v != '0') ? 1 : 0;
    }
    return on;
}

static void draw_pointer(Emu *e, u8 *fb, int w, int h, int record);

static void gfx_verify(Emu *e, int w, int h)
{
    static u8 scratch[640 * 200];
    static u64 frames = 0, bad_frames = 0;
    if (!gfx_verify_on() || !e->gfx_kind) return;
    if (w <= 0 || h <= 0 || w > 640 || h > 200) return;
    cga_expand_into(e, scratch, NULL, NULL, NULL, 1);
    if (e->mouse_visible && e->mouse_show_count > 0) draw_pointer(e, scratch, w, h, 0);
    frames++;
    long bad = 0;
    int bx = -1, by = -1;
    for (int y = 0; y < h; y++) {
        const u8 *a = scratch + (size_t)y * (size_t)w;
        const u8 *b = g_expand + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) {
            if (a[x] != b[x]) {
                if (!bad) { bx = x; by = y; }
                bad++;
            }
        }
    }
    if (bad) {
        bad_frames++;
        fprintf(stderr, "[gfx-verify] frame %llu: %ld mismatched pixels (first at %d,%d)\n",
                (unsigned long long)frames, bad, bx, by);
    } else if (frames <= 3 || (frames % 25) == 0) {
        fprintf(stderr, "[gfx-verify] frames=%llu ok (bad frames %llu)\n",
                (unsigned long long)frames, (unsigned long long)bad_frames);
    }
}
#endif
static void draw_pointer(Emu *e, u8 *fb, int w, int h, int record)
{
#ifdef UEFIDOS_HOST
    /* UEFIDOS_NO_PTR_OVERLAY=1: skip the emulator's own arrow so a frame dump
     * shows only what the guest drew itself. */
    static int no_overlay = -1;
    if (no_overlay < 0) no_overlay = getenv("UEFIDOS_NO_PTR_OVERLAY") ? 1 : 0;
    if (no_overlay) { (void)record; return; }
#endif
    if (!e->mouse_visible || e->mouse_show_count <= 0) return;
    for (int row = 0; row < 12; row++) {
        int py = e->mouse_y + row;
        if (py < 0 || py >= h) continue;
        for (int col = 0; col < 12; col++) {
            char c = g_arrow[row][col];
            int px = e->mouse_x + col;
            if (c == ' ' || px < 0 || px >= w) continue;
            u32 off = (u32)py * (u32)w + (u32)px;
            if (record && g_cur_prev_n < 256) {
                g_cur_prev_off[g_cur_prev_n] = off;
                g_cur_prev_val[g_cur_prev_n] = fb[off];
                g_cur_prev_n++;
            }
            fb[off] = (c == 'X') ? 0 : 15;
        }
    }
}

/* Turn the four planes into palette indices for the flush path.  Modes 0Dh/0Eh
 * keep the CGA banked layout (even rows in the first 8 KB, odd rows in the
 * second); the hi-res modes are linear, one 80-byte run per scan line. */
static void ega_render(Emu *e)
{
    int w = (int)e->gfx_w, h = (int)e->gfx_h;
    int bpr;
    int banked;
    if (w <= 0 || h <= 0 || w > 640 || h > 480) return;
    bpr = (w + 7) / 8;
    /* The CRTC offset register (3D4 index 13h) is the address increment the
     * card applies between two scan lines, in words.  Drivers may set it wider
     * than the visible row (panning), so ask the hardware instead of assuming
     * bytes-per-row. */
    if (g_crtc_reg[0x13]) {
        int st = (int)g_crtc_reg[0x13] * 2;
        if (g_crtc_reg[0x17] & 0x40) st *= 2;   /* byte -> word addressing */
        if (st >= bpr && st <= (int)EGA_PLANE_SIZE) bpr = st;
    }
    banked = (e->video_mode == 0x0D || e->video_mode == 0x0E);
    for (int y = 0; y < h; y++) {
        u32 bprv = (u32)((w + 7) / 8);
        u32 off = banked ? (u32)(y >> 1) * bprv + ((y & 1) ? 0x2000u : 0u)
                         : (u32)y * (u32)bpr;
        u8 *dst = g_ega_out + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x += 8) {
            u32 o = (off + (u32)(x >> 3)) & (EGA_PLANE_SIZE - 1u);
            u8 a = g_ega_plane[0][o], b = g_ega_plane[1][o];
            u8 c = g_ega_plane[2][o], d = g_ega_plane[3][o];
            for (int i = 0; i < 8 && x + i < w; i++) {
                int bit = 7 - i;
                dst[x + i] = (u8)(((a >> bit) & 1) | (((b >> bit) & 1) << 1) |
                                  (((c >> bit) & 1) << 2) | (((d >> bit) & 1) << 3));
            }
        }
    }
}

void emu_video_flush(Emu *e)
{
    g_flush_count++;
    if (e->gfx_w) {
        int w = (int)e->gfx_w, h = (int)e->gfx_h;
        int all = g_dirty_all;
        int ptr_now = e->mouse_visible && e->mouse_show_count > 0;
        u8 *fb;
        pointer_mark(g_ptr_shown, g_ptr_x, g_ptr_y, w, h);
        pointer_mark(ptr_now, e->mouse_x, e->mouse_y, w, h);
        if (e->gfx_kind == 3) {
#ifdef UEFIDOS_HOST
            /* UEFIDOS_DUMP_EGA_FRAMES=<dir prefix>: one plane dump per flush, so
             * a picture can be compared with the exact plane data behind it. */
            {
                static int ef_n = -1;
                if (ef_n < 0)
                    ef_n = getenv("UEFIDOS_DUMP_EGA_FRAMES") ? 0 : -2;
                if (ef_n >= 0) {
                    const char *pre = getenv("UEFIDOS_DUMP_EGA_FRAMES");
                    char fn[512];
                    snprintf(fn, sizeof fn, "%s.%05d.bin", pre, ef_n++);
                    FILE *ff = fopen(fn, "wb");
                    if (ff) { fwrite(g_ega_plane, 1, sizeof g_ega_plane, ff); fclose(ff); }
                    {
                        int touched = 0, first = -1, last = -1;
                        for (int r = 0; r < 400; r++) if (g_ega_rowhit[r]) {
                            touched++; if (first < 0) first = r; last = r;
                        }
                        {
                            int m, top = 0, topv = 0;
                            for (m = 0; m < 256; m++)
                                if (g_ega_maskhist[m] > g_ega_maskhist[top]) top = m;
                            topv = (int)g_ega_maskhist[top];
                            fprintf(stderr, "[ega] masks ff=%u 00=%u f8=%u top=%02X(%d)"
                                    " modes w0=%u w1=%u w2=%u w3=%u\n",
                                    (unsigned)g_ega_maskhist[0xFF], (unsigned)g_ega_maskhist[0x00],
                                    (unsigned)g_ega_maskhist[0xF8], top, topv,
                                    (unsigned)g_ega_modehist[0], (unsigned)g_ega_modehist[1],
                                    (unsigned)g_ega_modehist[2], (unsigned)g_ega_modehist[3]);
                        }
                        fprintf(stderr, "[ega] store writes=%u off=%u..%u rows=%d [%d..%d]"
                                " fill r0=%u r1=%u r2=%u r349=%u\n",
                                (unsigned)g_ega_writes, (unsigned)g_ega_minoff,
                                (unsigned)g_ega_maxoff, touched, first, last,
                                (unsigned)g_ega_rowhit[0], (unsigned)g_ega_rowhit[1],
                                (unsigned)g_ega_rowhit[2], (unsigned)g_ega_rowhit[349]);
                    }
                    fprintf(stderr, "[ega] frame %d mode=%02X mm=%02X wm=%02X bm=%02X rm=%u"
                            " sr04=%02X gc00=%02X gc01=%02X gc03=%02X gc06=%02X crtc=%02X:%02X"
                            " crtc09=%02X crtc13=%02X crtc17=%02X sr02=%02X"
                                                " gc=%02X%02X%02X%02X%02X%02X%02X%02X%02X sr=%02X%02X%02X%02X%02X"
                                                " ac=%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X" " mode=%02X n=%u st=%u\n",
                            ef_n, (unsigned)e->video_mode, (unsigned)g_ega_map_mask,
                            (unsigned)(g_ega_gc_mode & 3), (unsigned)g_ega_bitmask,
                            (unsigned)g_ega_read_map, (unsigned)g_ega_sr[4],
                            (unsigned)g_ega_gc[0], (unsigned)g_ega_gc[1],
                            (unsigned)g_ega_gc[3], (unsigned)g_ega_gc[6],
                            (unsigned)g_crtc_reg[0x0C], (unsigned)g_crtc_reg[0x0D],
                            (unsigned)g_crtc_reg[0x09], (unsigned)g_crtc_reg[0x13],
                            (unsigned)g_crtc_reg[0x17], (unsigned)g_ega_sr[2],
                                (unsigned)g_ega_gc[0], (unsigned)g_ega_gc[1],
                                (unsigned)g_ega_gc[2], (unsigned)g_ega_gc[3],
                                (unsigned)g_ega_gc[4], (unsigned)g_ega_gc[5],
                                (unsigned)g_ega_gc[6], (unsigned)g_ega_gc[7],
                                (unsigned)g_ega_gc[8],
                                (unsigned)g_ega_sr[0], (unsigned)g_ega_sr[1],
                                (unsigned)g_ega_sr[2], (unsigned)g_ega_sr[3],
                                (unsigned)g_ega_sr[4],
                                (unsigned)g_ega_ac[0], (unsigned)g_ega_ac[1],
                                (unsigned)g_ega_ac[2], (unsigned)g_ega_ac[3],
                                (unsigned)g_ega_ac[4], (unsigned)g_ega_ac[5],
                                (unsigned)g_ega_ac[6], (unsigned)g_ega_ac[7],
                                (unsigned)g_ega_ac[8], (unsigned)g_ega_ac[9],
                                (unsigned)g_ega_ac[10], (unsigned)g_ega_ac[11],
                                (unsigned)g_ega_ac[12], (unsigned)g_ega_ac[13],
                                (unsigned)g_ega_ac[14], (unsigned)g_ega_ac[15],
                                (unsigned)g_ega_ac[16],
                                (unsigned)g_ega_ac_writes,
                                (unsigned)g_ega_status_reads);
                }
            }
#endif
            ega_render(e);
            fb = g_ega_out;
            g_cur_prev_n = 0;
            draw_pointer(e, fb, w, h, 0);
        } else if (e->gfx_kind) {
            cga_expand_into(e, g_expand, g_row_dirty, g_row_lo, g_row_hi, all);
            fb = g_expand;
            g_cur_prev_n = 0;
            draw_pointer(e, fb, w, h, 0);
#ifdef UEFIDOS_HOST
            gfx_verify(e, w, h);
#endif
        } else {
            fb = e->mem + 0xA0000;
            pointer_undo(fb);           /* remove the previous arrow */
            draw_pointer(e, fb, w, h, 1);
        }
        /* The arrow is drawn in paper colours, so an averaging SMOOTH rule
         * would blend it into the background -- on real hardware that is a
         * pointer that is simply gone (2.10).  Declare its rectangle: the
         * platform keeps those pixels sharp and forgets the rectangle after
         * this flush. */
        if (e->mouse_visible && e->mouse_show_count > 0)
            plat_gfx_keep_rect(e->mouse_x, e->mouse_y, 12, 12);
        else
            plat_gfx_keep_rect(0, 0, 0, 0);
        plat_video_gfx_show_dirty(fb, w, h, e->dac, g_row_dirty, g_row_lo, g_row_hi, all);
        g_ptr_shown = ptr_now;
        g_ptr_x = e->mouse_x;
        g_ptr_y = e->mouse_y;
        memset(g_row_dirty, 0, sizeof(g_row_dirty));
        g_dirty_all = 0;
        return;
    }
    plat_video_show(e->mem + 0xB8000);
}
static void video_flush(Emu *e)
{
    if (!g_video_dirty) return;
    u32 now = plat_ticks_ms();
    if (g_last_flush_ms && (now - g_last_flush_ms) < 30) return;
    g_last_flush_ms = now;
    g_video_dirty = 0;
    emu_video_flush(e);
}

static void video_flush_force(Emu *e)
{
    if (!g_video_dirty) return;
    g_dirty_all = 1;                     /* mode change: whole frame */
    g_last_flush_ms = plat_ticks_ms();
    g_video_dirty = 0;
    emu_video_flush(e);
}

/* ------------------------------------------------------------------ */
/* graphics modes                                                      */
/* ------------------------------------------------------------------ */

/* the DAC starts as a plain 16-colour CGA set followed by a grey ramp: mode 13h
 * programs are expected to load their own palette (INT 10h AX=1012h or the
 * 3C8h/3C9h ports), which every game and paint program does */
static const u8 g_vga_default[16][3] = {
    { 0, 0, 0 }, { 0, 0, 42 }, { 0, 42, 0 }, { 0, 42, 42 },
    { 42, 0, 0 }, { 42, 0, 42 }, { 42, 21, 0 }, { 42, 42, 42 },
    { 21, 21, 21 }, { 21, 21, 63 }, { 21, 63, 21 }, { 21, 63, 63 },
    { 63, 21, 21 }, { 63, 21, 63 }, { 63, 63, 21 }, { 63, 63, 63 }
};

void emu_dac_reset(Emu *e)
{
    memset(e->dac, 0, sizeof(e->dac));
    for (int i = 0; i < 16; i++) {
        e->dac[i * 3 + 0] = g_vga_default[i][0];
        e->dac[i * 3 + 1] = g_vga_default[i][1];
        e->dac[i * 3 + 2] = g_vga_default[i][2];
    }
    for (int i = 16; i < 256; i++) {
        u8 v = (u8)((i - 16) * 63 / 239);
        e->dac[i * 3 + 0] = v;
        e->dac[i * 3 + 1] = v;
        e->dac[i * 3 + 2] = v;
    }
}

void emu_dac_read(Emu *e, u8 index, u8 out[3])
{
    out[0] = e->dac[index * 3 + 0];
    out[1] = e->dac[index * 3 + 1];
    out[2] = e->dac[index * 3 + 2];
}

void emu_dac_write(Emu *e, u8 index, u8 r, u8 g, u8 b)
{
    e->dac[index * 3 + 0] = (u8)(r & 0x3F);
    e->dac[index * 3 + 1] = (u8)(g & 0x3F);
    e->dac[index * 3 + 2] = (u8)(b & 0x3F);
}

/* geometry of the modes we emulate; 0 means "not available" */
int emu_gfx_geometry(u16 mode, int *w, int *h)
{
    switch (mode) {
    case 0x04:                                  /* CGA 320x200x4 */
    case 0x05:
                *w = 320; *h = 200; return 1;
    case 0x06:  *w = 640; *h = 200; return 1;   /* CGA 640x200x2 */
    case 0x0D:  *w = 320; *h = 200; return 2;   /* EGA 320x200x16 */
    case 0x0E:  *w = 640; *h = 200; return 2;   /* EGA 640x200x16 */
    case 0x0F:  *w = 640; *h = 350; return 2;   /* EGA 640x350x2  */
    case 0x10:  *w = 640; *h = 350; return 2;   /* EGA 640x350x16 */
    case 0x12:  *w = 640; *h = 480; return 2;   /* VGA 640x480x16 */
    case 0x13:  *w = 320; *h = 200; return 1;   /* VGA mode 13h */
    case 0x100: *w = 640; *h = 400; return 1;   /* VESA 640x400x8 */
    case 0x101: *w = 640; *h = 480; return 1;   /* VESA 640x480x8 */
    case 0x103: *w = 800; *h = 600; return 1;   /* VESA 800x600x8 */
    default: return 0;
    }
}

/* CGA palettes: 0 = green/red/brown, 1 = cyan/magenta/white, each in a low and
 * a high intensity variant (the "intensity" bit of the mode control register). */
static const u8 g_cga_pal[2][2][3][3] = {
    {
        { { 0, 42, 0 },   { 42, 0, 0 },    { 42, 21, 0 } },
        { { 0, 42, 42 },  { 42, 0, 42 },   { 42, 42, 42 } }
    },
    {
        { { 21, 63, 21 }, { 63, 21, 21 },  { 63, 63, 21 } },
        { { 21, 63, 63 }, { 63, 21, 63 },  { 63, 63, 63 } }
    }
};

void emu_cga_palette(Emu *e)
{
    const u8 *bg = g_vga_default[e->cga_bg & 0x0F];
    e->dac[0] = bg[0];
    e->dac[1] = bg[1];
    e->dac[2] = bg[2];
    if (e->gfx_kind == 2) {
        e->dac[3] = 63;             /* mode 6: black / white */
        e->dac[4] = 63;
        e->dac[5] = 63;
        return;
    }
    for (int i = 0; i < 3; i++) {
        const u8 *c = g_cga_pal[e->cga_int & 1][e->cga_pal & 1][i];
        e->dac[(i + 1) * 3 + 0] = c[0];
        e->dac[(i + 1) * 3 + 1] = c[1];
        e->dac[(i + 1) * 3 + 2] = c[2];
    }
}

/* 0 = linear 8bpp at A0000, 1 = CGA 2bpp at B8000, 2 = CGA 1bpp at B8000,
 * 3 = EGA/VGA planar at A0000 */
static int gfx_kind_of(u16 mode)
{
    if (mode == 0x04 || mode == 0x05) return 1;
    if (mode == 0x06) return 2;
    if (mode >= 0x0D && mode <= 0x12) return 3;
    return 0;
}

/* EGA palette register: the card's colour space is six bits, two bits per gun
 * (red in bits 5-4, green in 3-2, blue in 1-0), and each two-bit level expands
 * to 0 / 21 / 42 / 63 of the DAC's own six-bit scale.  Indexing the 16-entry
 * CGA table with the raw code read past it and painted the desktop in colours
 * that exist in no palette (1.15.5 did exactly that). */
static void emu_ega_palette_reg(Emu *e, int idx, u8 color)
{
    static const u8 step[4] = { 0, 21, 42, 63 };
    if (idx < 0 || idx > 15) return;
    e->dac[idx * 3 + 0] = step[(color >> 4) & 3];
    e->dac[idx * 3 + 1] = step[(color >> 2) & 3];
    e->dac[idx * 3 + 2] = step[color & 3];
}

static void emu_ega_palette(Emu *e)
{
    /* the sixteen attribute palette registers a real BIOS leaves behind after
     * a 350-line mode set: the standard EGA colours in the card's 6-bit
     * secondary palette space (two bits per gun) */
    static const u8 std_ac[16] = {
        0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x24, 0x2A,
        0x15, 0x17, 0x1D, 0x1F, 0x35, 0x37, 0x3D, 0x3F
    };
    for (int i = 0; i < 16; i++) {
        g_ega_ac[i] = std_ac[i];
        emu_ega_palette_reg(e, i, std_ac[i]);
    }
    g_ega_ac[16] = 0x00;            /* overscan */
}

/* INT 10h AH=10h programs the palette registers, and the registers are what
 * the card displays, so they have to be writable and readable from there. */
void emu_ega_set_pal_reg(Emu *e, int idx, u8 val)
{
    if (idx < 0 || idx > 15) return;
    g_ega_ac[idx] = (u8)(val & 0x3F);
    emu_ega_palette_reg(e, idx, (u8)(val & 0x3F));
}

int emu_ega_get_pal_reg(int idx)
{
    return (idx >= 0 && idx < 16) ? (int)g_ega_ac[idx] : 0;
}

void emu_ega_set_overscan(u8 val) { g_ega_ac[16] = val; }
int emu_ega_get_overscan(void) { return (int)g_ega_ac[16]; }

/* program-visible mode set (INT 10h AH=00); mode 3/7/0 fall back to text */
void emu_set_video_mode(Emu *e, u16 mode)
{
    int w = 0, h = 0;
    e->video_mode = mode;
    e->curx = 0;
    e->cury = 0;
    if (emu_gfx_geometry(mode, &w, &h) && plat_video_gfx_begin(w, h) == 0) {
        e->gfx_w = (u16)w;
        e->gfx_h = (u16)h;
        e->gfx_kind = gfx_kind_of(mode);
        g_ega_on = (e->gfx_kind == 3);
        g_cur_prev_n = 0;
        if (e->gfx_kind == 3) {
            /* planar modes: four planes behind A0000, sequencer/graphics
             * registers back to their power-on values, sixteen standard
             * colours in the attribute palette */
            memset(g_ega_plane, 0, sizeof(g_ega_plane));
            g_ega_map_mask = 0x0F;
            g_ega_read_map = 0;
            g_ega_gc_mode = 0;
            g_ega_bitmask = 0xFF;
            g_ega_attr_flip = 0;
            g_ega_attr_idx = 0;
            e->cga_pal = 1;
            e->cga_bg = 0;
            e->cga_int = 0;
            emu_dac_reset(e);
            emu_ega_palette(e);
        } else if (e->gfx_kind) {
            memset(e->mem + 0xB8000, 0, 0x4000);   /* CGA bitmap window */
            e->cga_pal = 1;
            e->cga_bg = 0;
            e->cga_int = 0;
            emu_dac_reset(e);
            emu_cga_palette(e);
        } else {
            if (e->video_mode != 0x13) emu_dac_reset(e);
            memset(e->mem + 0xA0000, 0, (u32)w * (u32)h);
        }
        e->mem[0x450] = 0;
        e->mem[0x451] = 0;
        /* BDA: video mode byte, columns and rows-1 (programs read these) */
        e->mem[0x449] = (u8)mode;
        e->mem[0x44A] = (u8)((w >= 640) ? 80 : 40);
        e->mem[0x484] = 24;
        g_video_dirty = 1;
        video_flush_force(e);
        return;
    }
    /* text mode: show the last graphics frame first (a program that paints and
     * immediately switches back still expects to see what it drew) */
    if (e->gfx_w) {
        g_video_dirty = 1;
        video_flush_force(e);
    }
    /* text mode: reset the hardware cursor and blank the 80x25 buffer */
    e->gfx_w = 0;
    e->gfx_h = 0;
    e->gfx_kind = 0;
    g_ega_on = 0;
    g_cur_prev_n = 0;
    e->mem[0x449] = (u8)((mode == 7) ? 7 : 3);
    e->mem[0x44A] = 80;
    e->mem[0x484] = 24;
    plat_video_text();
    e->mem[0x450] = 0;                    /* 0040:0050 = cursor position */
    e->mem[0x451] = 0;
    for (int i = 0; i < 80 * 25; i++) {
        e->mem[0xB8000 + i * 2] = ' ';
        e->mem[0xB8000 + i * 2 + 1] = 0x07;
    }
    g_video_dirty = 1;
    video_flush_force(e);
}

/* ------------------------------------------------------------------ */
/* registers                                                           */
/* ------------------------------------------------------------------ */
static u8 r8(Emu *e, int i)
{
    switch (i) {
    case 0: return (u8)(e->ax & 0xFF);
    case 1: return (u8)(e->cx & 0xFF);
    case 2: return (u8)(e->dx & 0xFF);
    case 3: return (u8)(e->bx & 0xFF);
    case 4: return (u8)(e->ax >> 8);
    case 5: return (u8)(e->cx >> 8);
    case 6: return (u8)(e->dx >> 8);
    default:return (u8)(e->bx >> 8);
    }
}
static void w8(Emu *e, int i, u8 v)
{
    switch (i) {
    case 0: e->ax = (u16)((e->ax & 0xFF00) | v); break;
    case 1: e->cx = (u16)((e->cx & 0xFF00) | v); break;
    case 2: e->dx = (u16)((e->dx & 0xFF00) | v); break;
    case 3: e->bx = (u16)((e->bx & 0xFF00) | v); break;
    case 4: e->ax = (u16)((e->ax & 0x00FF) | ((u16)v << 8)); break;
    case 5: e->cx = (u16)((e->cx & 0x00FF) | ((u16)v << 8)); break;
    case 6: e->dx = (u16)((e->dx & 0x00FF) | ((u16)v << 8)); break;
    default:e->bx = (u16)((e->bx & 0x00FF) | ((u16)v << 8)); break;
    }
}
static u16 r16(Emu *e, int i)
{
    switch (i) {
    case 0: return e->ax;
    case 1: return e->cx;
    case 2: return e->dx;
    case 3: return e->bx;
    case 4: return e->sp;
    case 5: return e->bp;
    case 6: return e->si;
    default:return e->di;
    }
}
static void w16(Emu *e, int i, u16 v)
{
    switch (i) {
    case 0: e->ax = v; break;
    case 1: e->cx = v; break;
    case 2: e->dx = v; break;
    case 3: e->bx = v; break;
    case 4: e->sp = v; break;
    case 5: e->bp = v; break;
    case 6: e->si = v; break;
    default:e->di = v; break;
    }
}
static u32 r32(Emu *e, int i)
{
    switch (i) {
    case 0: return e->eax;
    case 1: return e->ecx;
    case 2: return e->edx;
    case 3: return e->ebx;
    case 4: return e->esp;
    case 5: return e->ebp;
    case 6: return e->esi;
    default:return e->edi;
    }
}
static void w32(Emu *e, int i, u32 v)
{
    switch (i) {
    case 0: e->eax = v; break;
    case 1: e->ecx = v; break;
    case 2: e->edx = v; break;
    case 3: e->ebx = v; break;
    case 4: e->esp = v; break;
    case 5: e->ebp = v; break;
    case 6: e->esi = v; break;
    default:e->edi = v; break;
    }
}
/* Operand-width generic accessors: width is 8, 16 or 32. */
static u32 rv(Emu *e, int i, int width)
{
    if (width == 8) return r8(e, i);
    if (width == 32) return r32(e, i);
    return r16(e, i);
}
static void wv(Emu *e, int i, u32 v, int width)
{
    if (width == 8) { w8(e, i, (u8)v); return; }
    if (width == 32) { w32(e, i, v); return; }
    w16(e, i, (u16)v);
}

static u16 seg_reg(Emu *e, int i)
{
    switch (i) {
    case 0: return e->es;
    case 1: return e->cs;
    case 2: return e->ss;
    case 3: return e->ds;
    case 4: return e->fs;
    default:return e->gs;
    }
}

/* Refresh one hidden segment cache entry from the descriptor tables (protected
 * mode) or from the sel<<4 rule (real mode). */
static void seg_cache_load(Emu *e, int idx, u16 sel)
{
    u32 base = (u32)sel << 4, limit = 0xFFFFu;
    u16 attr = 0x0092;                  /* real-mode: present, writable data */
    if (e->cr0 & CR0_PE) {
        u16 dattr = 0;
        if (sel == 0) {
            base = 0; limit = e->ram_size - 1u; attr = 0;
        } else if (!read_desc(e, sel, &base, &limit, &dattr)) {
            base = (u32)sel << 4; limit = 0xFFFFu; attr = 0x0092;
        } else {
            attr = dattr;
        }
    }
    e->seg[idx].sel = sel;
    e->seg[idx].base = base;
    e->seg[idx].limit = limit;
    e->seg[idx].attr = attr;
    e->seg[idx].valid = 1;
}

static void set_seg_reg(Emu *e, int i, u16 v)
{
    switch (i) {
    case 0: e->es = v; break;
    case 1: e->cs = v; break;
    case 2:
        if (v != e->ss) {
            /* Read the return address the caller left on the old stack: when a
             * module entry thunk is reached from the wrong stack this is the
             * only way to name the call site that got it wrong. */
            u16 r_ip = 0, r_cs = 0;
            if (!(e->cr0 & 1)) {
                r_ip = emu_rw(e, e->ss, (u16)(e->esp + 0));
                r_cs = emu_rw(e, e->ss, (u16)(e->esp + 2));
            }
            ss_note(e->ss, v, e->cs, e->ip, (u16)e->esp, r_ip, r_cs, e->bp);
        }
        e->ss = v;
        /* 8086/80286 rule: after an instruction loads SS the CPU ignores
         * interrupts until the end of the *next* instruction, which is what
         * makes "mov ss,ax / mov sp,bx" safe.  An interrupt landing between the
         * two would push its frame at the new SS with the old SP.  Windows 1.x's
         * timer ISR switches stacks exactly that way (`push cs / pop ss /
         * mov sp,0x230`), so interrupt delivery is skipped for the instruction
         * right after an SS load (emu_run reads this flag). */
        e->wrote_ss = 1;
        break;
    case 3: e->ds = v; break;
    case 4: e->fs = v; break;
    default:e->gs = v; break;
    }
    seg_cache_load(e, i, v);
}

/* reload every cache entry from the visible selectors (used after a mode
 * switch or a direct register poke by the kernel) */
static void seg_cache_sync(Emu *e)
{
    int i;
    for (i = 0; i < 6; i++) seg_cache_load(e, i, seg_reg(e, i));
}

/* D bit of the current code segment: selects 16- or 32-bit fetch/jump size. */
static int cs_is32(Emu *e)
{
    return (e->seg[SEG_CS].valid && (e->seg[SEG_CS].attr & 0x4000)) ? 1 : 0;
}

static u32 ip_mask(Emu *e) { return cs_is32(e) ? 0xFFFFFFFFu : 0xFFFFu; }

/* In a 32-bit code segment the default operand and address size is 32, and
 * the 0x66/0x67 prefixes switch back to 16.  In a 16-bit segment it is the
 * other way round, which is also the real-mode case. */
static int op_is32(Emu *e) { return e->op32 ^ cs_is32(e); }
static int ad_is32(Emu *e) { return e->addr32 ^ cs_is32(e); }
static u32 sp_mask(Emu *e)
{
    return (e->seg[SEG_SS].valid && (e->seg[SEG_SS].attr & 0x4000)) ? 0xFFFFFFFFu : 0xFFFFu;
}

static u8 fetch8(Emu *e) { u8 v = emu_rb32(e, e->cs, e->eip); e->eip = (e->eip + 1u) & ip_mask(e); return v; }
static u16 fetch16(Emu *e) { u16 v = (u16)(fetch8(e) | ((u16)fetch8(e) << 8)); return v; }
static u32 fetch32(Emu *e)
{
    u32 v = (u32)fetch16(e);
    v |= (u32)fetch16(e) << 16;
    return v;
}
static s16 fetchs16(Emu *e) { return (s16)fetch16(e); }
static s32 fetchs32(Emu *e) { return (s32)fetch32(e); }
/* immediate of the current operand size */
static u32 fetch_imm(Emu *e, int width)
{
    if (width == 8) return fetch8(e);
    if (width == 32) return fetch32(e);
    return fetch16(e);
}

/* stack */
static void push16(Emu *e, u16 v) { e->esp = (e->esp - 2u) & sp_mask(e); emu_ww32(e, e->ss, e->esp, v); }
static u16 pop16(Emu *e) { u16 v = emu_rw32(e, e->ss, e->esp); e->esp = (e->esp + 2u) & sp_mask(e); return v; }
static void push32(Emu *e, u32 v) { e->esp = (e->esp - 4u) & sp_mask(e); emu_wd32(e, e->ss, e->esp, v); }
static u32 pop32(Emu *e) { u32 v = emu_rd32(e, e->ss, e->esp); e->esp = (e->esp + 4u) & sp_mask(e); return v; }
/* operand-size aware push/pop */
static void pushv(Emu *e, u32 v, int width)
{
    if (width == 32) push32(e, v); else push16(e, (u16)v);
}
static u32 popv(Emu *e, int width)
{
    return (width == 32) ? pop32(e) : (u32)pop16(e);
}

/* flags */
static void setf(Emu *e, u16 f, int v) { if (v) e->flags |= f; else e->flags = (u16)(e->flags & ~f); }
static int getf(Emu *e, u16 f) { return (e->flags & f) != 0; }
static int parity8(u8 v)
{
    v ^= (u8)(v >> 4); v ^= (u8)(v >> 2); v ^= (u8)(v >> 1);
    return (v & 1) == 0;
}
static void set_szp8(Emu *e, u8 r)
{
    setf(e, F_ZF, r == 0);
    setf(e, F_SF, (r & 0x80) != 0);
    setf(e, F_PF, parity8(r));
}
static void set_szp16(Emu *e, u16 r)
{
    setf(e, F_ZF, r == 0);
    setf(e, F_SF, (r & 0x8000) != 0);
    setf(e, F_PF, parity8((u8)r));
}

/* arithmetic */
static u8 add8(Emu *e, u8 a, u8 b, int c)
{
    u32 res = (u32)a + b + (c ? getf(e, F_CF) : 0);
    u8 r = (u8)res;
    setf(e, F_CF, res > 0xFF);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10) != 0);
    setf(e, F_OF, ((a ^ r) & (b ^ r) & 0x80) != 0);
    set_szp8(e, r);
    return r;
}
static u16 add16(Emu *e, u16 a, u16 b, int c)
{
    u32 res = (u32)a + b + (c ? getf(e, F_CF) : 0);
    u16 r = (u16)res;
    setf(e, F_CF, res > 0xFFFF);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10) != 0);
    setf(e, F_OF, ((a ^ r) & (b ^ r) & 0x8000) != 0);
    set_szp16(e, r);
    return r;
}
static u8 sub8(Emu *e, u8 a, u8 b, int c)
{
    u32 sub = (u32)b + (c ? getf(e, F_CF) : 0);
    u8 r = (u8)(a - sub);
    setf(e, F_CF, (u32)a < sub);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10) != 0);
    setf(e, F_OF, ((a ^ b) & (a ^ r) & 0x80) != 0);
    set_szp8(e, r);
    return r;
}
static u16 sub16(Emu *e, u16 a, u16 b, int c)
{
    u32 sub = (u32)b + (c ? getf(e, F_CF) : 0);
    u16 r = (u16)((u32)a - sub);
    setf(e, F_CF, (u32)a < sub);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10) != 0);
    setf(e, F_OF, ((a ^ b) & (a ^ r) & 0x8000) != 0);
    set_szp16(e, r);
    return r;
}
static u8 inc8(Emu *e, u8 a)
{
    u8 r = (u8)(a + 1);
    setf(e, F_AF, (a & 0x0F) == 0x0F);
    setf(e, F_OF, a == 0x7F);
    set_szp8(e, r);
    return r;
}
static u8 dec8(Emu *e, u8 a)
{
    u8 r = (u8)(a - 1);
    setf(e, F_AF, (a & 0x0F) == 0);
    setf(e, F_OF, a == 0x80);
    set_szp8(e, r);
    return r;
}
static u16 inc16(Emu *e, u16 a)
{
    u16 r = (u16)(a + 1);
    setf(e, F_AF, (a & 0x0F) == 0x0F);
    setf(e, F_OF, a == 0x7FFF);
    set_szp16(e, r);
    return r;
}
static u16 dec16(Emu *e, u16 a)
{
    u16 r = (u16)(a - 1);
    setf(e, F_AF, (a & 0x0F) == 0);
    setf(e, F_OF, a == 0x8000);
    set_szp16(e, r);
    return r;
}
static u8 logic8(Emu *e, u8 a, u8 b, int op) /* 0 and 1 or 2 xor */
{
    u8 r = op == 0 ? (u8)(a & b) : op == 1 ? (u8)(a | b) : (u8)(a ^ b);
    setf(e, F_CF, 0); setf(e, F_OF, 0); setf(e, F_AF, 0);
    set_szp8(e, r);
    return r;
}
static u16 logic16(Emu *e, u16 a, u16 b, int op)
{
    u16 r = op == 0 ? (u16)(a & b) : op == 1 ? (u16)(a | b) : (u16)(a ^ b);
    setf(e, F_CF, 0); setf(e, F_OF, 0); setf(e, F_AF, 0);
    set_szp16(e, r);
    return r;
}

/* modrm decode */
typedef struct {
    int mod, reg, rm;
    int is_reg;
    u32 ea;          /* effective address (16- or 32-bit per addr32) */
    int seg_ov;      /* -1 default, else segment index 0..5 */
} MRM;

/* 32-bit SIB base/index table */
static const int sib_reg[8] = { 0, 1, 2, 3, -1, 5, 6, 7 };  /* -1 = ebp/none */

static void decode_mrm(Emu *e, MRM *m, int seg_ov)
{
    u8 b = fetch8(e);
    m->mod = b >> 6;
    m->reg = (b >> 3) & 7;
    m->rm = b & 7;
    m->seg_ov = seg_ov;
    m->is_reg = (m->mod == 3);
    if (m->is_reg) return;

    if (ad_is32(e)) {
        /* 32-bit addressing: base+index*scale+disp, with the SIB byte */
        u32 off = 0;
        int use_ss = 0;
        int rm = m->rm;
        if (rm == 4) {
            u8 sib = fetch8(e);
            int scale = sib >> 6;
            int index = (sib >> 3) & 7;
            int base = sib & 7;
            int base_reg = sib_reg[base];
            if (index != 4) off += r32(e, index) << scale;
            if (base_reg < 0 && m->mod == 0) {
                off += fetch32(e);              /* no base, disp32 */
            } else if (base_reg == 5) {         /* ebp base */
                off += e->ebp;
                use_ss = 1;
            } else if (base_reg >= 0) {
                off += r32(e, base_reg);
            }
        } else if (rm == 5 && m->mod == 0) {
            off = fetch32(e);                   /* disp32 */
        } else {
            off = r32(e, rm);
            if (rm == 5) use_ss = 1;            /* ebp based */
        }
        if (m->mod == 1) off += (u32)(s32)(s8)fetch8(e);
        else if (m->mod == 2) off += fetch32(e);
        m->ea = off;
        if (m->seg_ov < 0) m->seg_ov = use_ss ? SEG_SS : SEG_DS;
        return;
    }

    u16 off = 0;
    int use_ss = 0;
    switch (m->rm) {
    case 0: off = (u16)(e->bx + e->si); break;
    case 1: off = (u16)(e->bx + e->di); break;
    case 2: off = (u16)(e->bp + e->si); use_ss = 1; break;
    case 3: off = (u16)(e->bp + e->di); use_ss = 1; break;
    case 4: off = (u16)e->si; break;
    case 5: off = (u16)e->di; break;
    case 6: if (m->mod == 0) off = fetch16(e); else { off = (u16)e->bp; use_ss = 1; } break;
    default: off = (u16)e->bx; break;
    }
    /* The 8-bit displacement is SIGNED (the 32-bit path below already does
     * this): zero-extending it turns `mov [bp-4],ax` into `[bp+0FCh]`, which
     * silently lands in the caller's frame.  Every compiler-generated stack
     * frame (Microsoft C, Turbo C) uses negative displacements, so this one
     * sign bit decided whether real DOS programs ran or corrupted themselves. */
    if (m->mod == 1) off = (u16)(off + (u16)(s16)(s8)fetch8(e));
    else if (m->mod == 2) off = (u16)(off + fetch16(e));
    m->ea = off;
    if (m->seg_ov < 0) m->seg_ov = use_ss ? SEG_SS : SEG_DS;
}
static u16 mrm_seg(Emu *e, MRM *m) { return seg_reg(e, m->seg_ov); }
static u8 mrm_r8(Emu *e, MRM *m)
{
    if (m->is_reg) return r8(e, m->rm);
    return emu_rb32(e, mrm_seg(e, m), m->ea);
}
static void mrm_w8(Emu *e, MRM *m, u8 v)
{
    if (m->is_reg) { w8(e, m->rm, v); return; }
    emu_wb32(e, mrm_seg(e, m), m->ea, v);
}
static u16 mrm_r16(Emu *e, MRM *m)
{
    if (m->is_reg) return r16(e, m->rm);
    return emu_rw32(e, mrm_seg(e, m), m->ea);
}
static void mrm_w16(Emu *e, MRM *m, u16 v)
{
    if (m->is_reg) { w16(e, m->rm, v); return; }
    emu_ww32(e, mrm_seg(e, m), m->ea, v);
}
static u32 mrm_r32(Emu *e, MRM *m)
{
    if (m->is_reg) return r32(e, m->rm);
    return emu_rd32(e, mrm_seg(e, m), m->ea);
}
static void mrm_w32(Emu *e, MRM *m, u32 v)
{
    if (m->is_reg) { w32(e, m->rm, v); return; }
    emu_wd32(e, mrm_seg(e, m), m->ea, v);
}
/* operand-width generic r/m access */
static u32 mrm_rv(Emu *e, MRM *m, int width)
{
    if (width == 8) return mrm_r8(e, m);
    if (width == 32) return mrm_r32(e, m);
    return mrm_r16(e, m);
}
static void mrm_wv(Emu *e, MRM *m, u32 v, int width)
{
    if (width == 8) { mrm_w8(e, m, (u8)v); return; }
    if (width == 32) { mrm_w32(e, m, v); return; }
    mrm_w16(e, m, (u16)v);
}

/* group1/2 addressing helpers use reg field as operation selector */
static u8 alu8(Emu *e, int op, u8 a, u8 b)
{
    switch (op) {
    case 0: return add8(e, a, b, 0);
    case 1: return logic8(e, a, b, 1);
    case 2: return add8(e, a, b, 1);
    case 3: return sub8(e, a, b, 1);
    case 4: return logic8(e, a, b, 0);
    case 5: return sub8(e, a, b, 0);
    case 6: return logic8(e, a, b, 2);
    default: sub8(e, a, b, 0); return a; /* CMP */
    }
}
static u16 alu16(Emu *e, int op, u16 a, u16 b)
{
    switch (op) {
    case 0: return add16(e, a, b, 0);
    case 1: return logic16(e, a, b, 1);
    case 2: return add16(e, a, b, 1);
    case 3: return sub16(e, a, b, 1);
    case 4: return logic16(e, a, b, 0);
    case 5: return sub16(e, a, b, 0);
    case 6: return logic16(e, a, b, 2);
    default: sub16(e, a, b, 0); return a;
    }
}
static void set_szp32(Emu *e, u32 r)
{
    setf(e, F_ZF, r == 0);
    setf(e, F_SF, (r & 0x80000000u) != 0);
    setf(e, F_PF, parity8((u8)r));
}
static u32 add32(Emu *e, u32 a, u32 b, int c)
{
    u64 s = (u64)a + (u64)b + (u64)c;
    u32 r = (u32)s;
    setf(e, F_CF, s > 0xFFFFFFFFull);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10u) != 0);
    setf(e, F_OF, ((a ^ r) & (b ^ r) & 0x80000000u) != 0);
    set_szp32(e, r);
    return r;
}
static u32 sub32(Emu *e, u32 a, u32 b, int c)
{
    u32 r = a - b - (u32)c;
    setf(e, F_CF, (u64)a < (u64)b + (u64)c);
    setf(e, F_AF, ((a ^ b ^ r) & 0x10u) != 0);
    setf(e, F_OF, ((a ^ b) & (a ^ r) & 0x80000000u) != 0);
    set_szp32(e, r);
    return r;
}
static u32 inc32(Emu *e, u32 a)
{
    u32 r = a + 1u;
    setf(e, F_AF, (a & 0x0Fu) == 0x0Fu);
    setf(e, F_OF, a == 0x7FFFFFFFu);
    set_szp32(e, r);
    return r;
}
static u32 dec32(Emu *e, u32 a)
{
    u32 r = a - 1u;
    setf(e, F_AF, (a & 0x0Fu) == 0);
    setf(e, F_OF, a == 0x80000000u);
    set_szp32(e, r);
    return r;
}
static u32 logic32(Emu *e, u32 a, u32 b, int op)
{
    u32 r = op == 0 ? (a & b) : op == 1 ? (a | b) : (a ^ b);
    setf(e, F_CF, 0); setf(e, F_OF, 0); setf(e, F_AF, 0);
    set_szp32(e, r);
    return r;
}
static u32 alu32(Emu *e, int op, u32 a, u32 b)
{
    switch (op) {
    case 0: return add32(e, a, b, 0);
    case 1: return logic32(e, a, b, 1);
    case 2: return add32(e, a, b, 1);
    case 3: return sub32(e, a, b, 1);
    case 4: return logic32(e, a, b, 0);
    case 5: return sub32(e, a, b, 0);
    case 6: return logic32(e, a, b, 2);
    default: sub32(e, a, b, 0); return a;   /* CMP */
    }
}
/* operand-width generic ALU (width 8/16/32) */
static u32 aluv(Emu *e, int op, u32 a, u32 b, int width)
{
    if (width == 8) return alu8(e, op, (u8)a, (u8)b);
    if (width == 32) return alu32(e, op, a, b);
    return alu16(e, op, (u16)a, (u16)b);
}
static u32 incv(Emu *e, u32 a, int width)
{
    if (width == 8) return inc8(e, (u8)a);
    if (width == 32) return inc32(e, a);
    return inc16(e, (u16)a);
}
static u32 decv(Emu *e, u32 a, int width)
{
    if (width == 8) return dec8(e, (u8)a);
    if (width == 32) return dec32(e, a);
    return dec16(e, (u16)a);
}

/* shifts: group-2 op encoding is /0=ROL /1=ROR /2=RCL /3=RCR /4=SHL /5=SHR
 * /6=SAL (undocumented alias of SHL) /7=SAR */
static u32 do_shift(Emu *e, int op, u32 v, unsigned cnt, int width)
{
    u32 mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
    u32 sign = (width >= 32) ? 0x80000000u : (1u << (width - 1));
    u32 r;
    if (width == 8) v &= 0xFFu;
    else if (width == 16) v &= 0xFFFFu;
    r = v;
    for (unsigned i = 0; i < cnt; i++) {
        switch (op) {
        case 0: { /* rol */
            u32 top = (r & sign) ? 1 : 0;
            r = ((r << 1) | top) & mask;
            setf(e, F_CF, top != 0);
            if (i == 0) setf(e, F_OF, (top ? 1 : 0) ^ ((r & sign) ? 1 : 0));
            break;
        }
        case 1: { /* ror */
            u32 low = r & 1;
            r = ((r >> 1) | (low ? sign : 0)) & mask;
            setf(e, F_CF, low != 0);
            if (i == 0) setf(e, F_OF, (low ? 1 : 0) ^ ((r & (sign >> 1)) ? 1 : 0));
            break;
        }
        case 2: { /* rcl */
            u32 c = getf(e, F_CF) ? 1 : 0;
            u32 top = (r & sign) ? 1 : 0;
            r = ((r << 1) & mask) | c;
            setf(e, F_CF, top != 0);
            if (i == 0) setf(e, F_OF, (top ? 1 : 0) ^ ((r & sign) ? 1 : 0));
            break;
        }
        case 3: { /* rcr */
            u32 c = getf(e, F_CF) ? 1 : 0;
            u32 low = r & 1;
            r = (r >> 1) | (c ? sign : 0);
            setf(e, F_CF, low != 0);
            if (i == 0) setf(e, F_OF, (low ? 1 : 0) ^ ((r & (sign >> 1)) ? 1 : 0));
            break;
        }
        case 4: case 6: /* shl / sal */
            setf(e, F_CF, (r & sign) != 0);
            r = (r << 1) & mask;
            if (i == 0) setf(e, F_OF, ((r & sign) ? 1 : 0) ^ getf(e, F_CF));
            break;
        case 5: /* shr */
            setf(e, F_CF, (r & 1) != 0);
            r >>= 1;
            if (i == 0) setf(e, F_OF, (v & sign) != 0);
            break;
        default: /* sar */
            setf(e, F_CF, (r & 1) != 0);
            r = (r & sign) ? ((r >> 1) | sign) : (r >> 1);
            setf(e, F_OF, 0);
            break;
        }
    }
    return r;
}
#ifdef UEFIDOS_HOST
static void ring_dump(Emu *e, FILE *f);
#endif
/* One line on the serial console for every way a program can end.  The user
 * only sees "back to the DOS prompt" (or a firmware reboot, because returning
 * from the boot application reboots the machine) and the graphics screen
 * belongs to the guest, so this is the only place the reason stays visible. */
static int g_halt_noted;
void emu_halt_note(Emu *e, const char *why);

static int trap_div(Emu *e)
{
#ifdef UEFIDOS_HOST
    if (getenv("UEFIDOS_TRACE_DIV")) {
        ring_dump(e, fopen("build/div_ring.txt", "w"));
        fprintf(stderr, "[div] CS:IP=%04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X DS=%04X ES=%04X\n",
            (unsigned)e->cs, (unsigned)e->ip, (unsigned)e->ax, (unsigned)e->bx,
            (unsigned)e->cx, (unsigned)e->dx, (unsigned)e->si, (unsigned)e->di,
            (unsigned)e->ds, (unsigned)e->es);
    }
#endif
    plat_puts("Divide overflow in 16-bit program\n");
    e->halted = 1;
    e->exit_code = 0xFF;
    emu_halt_note(e, "divide overflow");
    return 0;
}

/* one instruction */
/* ==================================================================== */
/* operand / address size helpers                                       */
/* ==================================================================== */
static int op_width(Emu *e, int word)
{
    /* word bit of the opcode selects 16/32-bit operands; 0x66 flips it */
    return word ? ((op_is32(e) ? 32 : 16)) : 8;
}

static void jmp_rel(Emu *e, s32 rel)
{
    e->eip = (e->eip + (u32)rel) & ip_mask(e);
}

static void set_cs_ip(Emu *e, u16 sel, u32 ip)
{
    set_seg_reg(e, SEG_CS, sel);
    e->eip = ip & ip_mask(e);
}

/* condition codes for Jcc/SETcc/CMOVcc: 0..15 = O,NO,B,AE,E,NE,BE,A,S,NS,P,
 * NP,L,GE,LE,G */
static int cond_true(Emu *e, int cc)
{
    switch (cc & 0x0F) {
    case 0x0: return getf(e, F_OF);
    case 0x1: return !getf(e, F_OF);
    case 0x2: return getf(e, F_CF);
    case 0x3: return !getf(e, F_CF);
    case 0x4: return getf(e, F_ZF);
    case 0x5: return !getf(e, F_ZF);
    case 0x6: return getf(e, F_CF) || getf(e, F_ZF);
    case 0x7: return !getf(e, F_CF) && !getf(e, F_ZF);
    case 0x8: return getf(e, F_SF);
    case 0x9: return !getf(e, F_SF);
    case 0xA: return getf(e, F_PF);
    case 0xB: return !getf(e, F_PF);
    case 0xC: return getf(e, F_SF) != getf(e, F_OF);
    case 0xD: return getf(e, F_SF) == getf(e, F_OF);
    case 0xE: return getf(e, F_ZF) || (getf(e, F_SF) != getf(e, F_OF));
    default:  return !getf(e, F_ZF) && (getf(e, F_SF) == getf(e, F_OF));
    }
}

/* effective address of the register form of a string instruction */
static u32 str_cnt(Emu *e) { return ad_is32(e) ? e->ecx : (u32)e->cx; }
static void str_cnt_dec(Emu *e) { if (ad_is32(e)) e->ecx--; else e->cx--; }
static u32 str_si(Emu *e) { return ad_is32(e) ? e->esi : (u32)(u16)e->esi; }
static u32 str_di(Emu *e) { return ad_is32(e) ? e->edi : (u32)(u16)e->edi; }
static void str_adv_si(Emu *e, u32 n, int back)
{
    if (ad_is32(e)) e->esi = back ? e->esi - n : e->esi + n;
    else e->si = (u16)(back ? e->si - n : e->si + n);
}
static void str_adv_di(Emu *e, u32 n, int back)
{
    if (ad_is32(e)) e->edi = back ? e->edi - n : e->edi + n;
    else e->di = (u16)(back ? e->di - n : e->di + n);
}

static u32 rd_mem(Emu *e, u16 sel, u32 off, int width)
{
    if (width == 8) return emu_rb32(e, sel, off);
    if (width == 32) return emu_rd32(e, sel, off);
    return emu_rw32(e, sel, off);
}
static void wr_mem(Emu *e, u16 sel, u32 off, u32 v, int width)
{
    if (width == 8) { emu_wb32(e, sel, off, (u8)v); return; }
    if (width == 32) { emu_wd32(e, sel, off, v); return; }
    emu_ww32(e, sel, off, (u16)v);
}

/* ------------------------------------------------------------------ */
/* 8087 / 80287 / 80387 floating point (D8h..DFh)                      */
/*                                                                     */
/* The register file is kept in the coprocessor's own raw 80-bit form: */
/* sign, 15-bit exponent, 64-bit mantissa with an *explicit* integer   */
/* bit.  That makes FSTP tbyte, FXAM, FSTENV/FNSAVE and the tag word    */
/* exact.  Arithmetic converts to the host `long double`, which on x86 */
/* is bit for bit the same 80-bit format, so FADD/FSUB/FMUL/FDIV are    */
/* executed by the real FPU at full precision and nothing is lost.     */
/*                                                                     */
/* The EFI build links -nostdlib (no libc, no libm), so every          */
/* elementary function the 387 instructions need (sqrt, 2^x, log2,     */
/* atan, sin, cos) is computed here from series with explicit range    */
/* reduction.  Accuracy is ~1 ulp over the ranges DOS software and     */
/* WIN87EM actually use; extreme arguments lose the usual digits to    */
/* reduction, and FPREM reports an incomplete reduction rather than    */
/* inventing quotient bits.                                            */
/* ------------------------------------------------------------------ */
#define FPU_IE 0x0001           /* invalid operation            */
#define FPU_DE 0x0002           /* denormalized operand/result  */
#define FPU_ZE 0x0004           /* divide by zero               */
#define FPU_OE 0x0008           /* overflow                     */
#define FPU_UE 0x0010           /* underflow                    */
#define FPU_PE 0x0020           /* precision                    */
#define FPU_SF 0x0040           /* stack fault                  */
#define FPU_ES 0x0080           /* error summary                */
#define FPU_C0 0x0100
#define FPU_C1 0x0200
#define FPU_C2 0x0400
#define FPU_C3 0x4000
#define FPU_TOP_MASK 0x3800
#define FPU_TAG_VALID 0
#define FPU_TAG_ZERO  1
#define FPU_TAG_SPEC  2
#define FPU_TAG_EMPTY 3

/* ---- raw 80-bit image helpers ------------------------------------ */
static int fpu_exp_field(const u8 *r)
{
    return (int)((((u16)r[9] << 8) | r[8]) & 0x7FFF);
}
static int fpu_sign_bit(const u8 *r) { return (r[9] >> 7) & 1; }
static u64 fpu_mant_field(const u8 *r)
{
    u64 m = 0;
    int i;
    for (i = 7; i >= 0; i--) m = (m << 8) | r[i];
    return m;
}
static int fpu_raw_is_nan(const u8 *r)
{
    return fpu_exp_field(r) == 0x7FFF && (fpu_mant_field(r) & 0x7FFFFFFFFFFFFFFFull) != 0;
}
static int fpu_raw_is_inf(const u8 *r)
{
    return fpu_exp_field(r) == 0x7FFF && (fpu_mant_field(r) & 0x7FFFFFFFFFFFFFFFull) == 0;
}
static int fpu_raw_is_zero(const u8 *r)
{
    return fpu_exp_field(r) == 0 && fpu_mant_field(r) == 0;
}
static void fpu_set_raw(u8 *r, int sign, int se, u64 mant)
{
    int i;
    for (i = 0; i < 8; i++) r[i] = (u8)(mant >> (8 * i));
    r[8] = (u8)(se & 0xFF);
    r[9] = (u8)(((se >> 8) & 0x7F) | (sign ? 0x80 : 0));
}
/* The host long double on x86 is that same 10-byte payload (12 or 16 bytes
 * with padding), so the conversions are a straight copy of the low 10. */
static void fpu_raw_from_ld(long double v, u8 *r)
{
    u8 buf[16];
    memset(buf, 0, sizeof buf);
    memcpy(buf, &v, sizeof v);
    memcpy(r, buf, 10);
}
static long double fpu_ld_from_raw(const u8 *r)
{
    u8 buf[16];
    long double v;
    memset(buf, 0, sizeof buf);
    memcpy(buf, r, 10);
    memcpy(&v, buf, sizeof v);
    return v;
}
static long double fpu_inf_ld(void)
{
    u8 r[10];
    fpu_set_raw(r, 0, 0x7FFF, 0x8000000000000000ull);
    return fpu_ld_from_raw(r);
}
static long double fpu_nan_ld(void)
{
    u8 r[10];
    fpu_set_raw(r, 0, 0x7FFF, 0xC000000000000000ull);
    return fpu_ld_from_raw(r);
}
static int fpu_ld_is_nan(long double v) { return v != v; }
static int fpu_ld_is_finite(long double v)
{
    if (v != v) return 0;
    return (v - v) == 0.0L;      /* inf - inf is NaN, so only finite passes */
}
static int fpu_ld_is_denorm(long double v)
{
    u8 r[10];
    if (!fpu_ld_is_finite(v) || v == 0.0L) return 0;
    fpu_raw_from_ld(v, r);
    return fpu_exp_field(r) == 0;
}

/* ---- register file ----------------------------------------------- */
static int fpu_top(Emu *e) { return (e->fpu_sw >> 11) & 7; }
static void fpu_set_top(Emu *e, int t)
{
    e->fpu_sw = (u16)((e->fpu_sw & ~FPU_TOP_MASK) | ((t & 7) << 11));
}
static int fpu_phys_of(Emu *e, int i) { return (fpu_top(e) + i) & 7; }
static u8 *fpu_reg(Emu *e, int i) { return e->fpu_st[fpu_phys_of(e, i)]; }
static int fpu_tag_get(Emu *e, int p)
{
    return (e->fpu_tag >> (2 * (p & 7))) & 3;
}
static void fpu_tag_set(Emu *e, int p, int t)
{
    u16 sh = (u16)(2 * (p & 7));
    e->fpu_tag = (u16)((e->fpu_tag & ~(3u << sh)) | ((u32)(t & 3) << sh));
}
static int fpu_classify(const u8 *r)
{
    int se = fpu_exp_field(r);
    u64 m = fpu_mant_field(r);
    if (se == 0x7FFF) return FPU_TAG_SPEC;
    if (se == 0) return m ? FPU_TAG_SPEC : FPU_TAG_ZERO;
    return FPU_TAG_VALID;
}
static void fpu_retag(Emu *e, int i)
{
    fpu_tag_set(e, fpu_phys_of(e, i), fpu_classify(fpu_reg(e, i)));
}
static long double fpu_get(Emu *e, int i) { return fpu_ld_from_raw(fpu_reg(e, i)); }
static void fpu_put(Emu *e, int i, long double v)
{
    fpu_raw_from_ld(v, fpu_reg(e, i));
    fpu_retag(e, i);
}
static void fpu_push(Emu *e, long double v)
{
    int t = (fpu_top(e) - 1) & 7;
    if (fpu_tag_get(e, t) != FPU_TAG_EMPTY) {
        e->fpu_sw |= (u16)(FPU_IE | FPU_SF);
    }
    fpu_set_top(e, t);
    fpu_raw_from_ld(v, fpu_reg(e, 0));
    fpu_retag(e, 0);
}
static long double fpu_pop(Emu *e)
{
    long double v = fpu_get(e, 0);
    if (fpu_tag_get(e, fpu_phys_of(e, 0)) == FPU_TAG_EMPTY) {
        e->fpu_sw |= (u16)(FPU_IE | FPU_SF);
        return fpu_nan_ld();
    }
    fpu_tag_set(e, fpu_phys_of(e, 0), FPU_TAG_EMPTY);
    fpu_set_top(e, (fpu_top(e) + 1) & 7);
    return v;
}
static void fpu_exc(Emu *e, int bits)
{
    e->fpu_sw |= (u16)bits;
    if (e->fpu_sw & e->fpu_cw & 0x3F) e->fpu_sw |= (u16)(FPU_ES | FPU_SF);
}
static void fpu_set_cc(Emu *e, int c3, int c2, int c0)
{
    u16 sw = (u16)(e->fpu_sw & ~(FPU_C0 | FPU_C2 | FPU_C3));
    if (c3) sw |= FPU_C3;
    if (c2) sw |= FPU_C2;
    if (c0) sw |= FPU_C0;
    e->fpu_sw = sw;
}
static void fpu_set_c1(Emu *e, int v)
{
    if (v) e->fpu_sw |= FPU_C1;
    else e->fpu_sw &= (u16)~FPU_C1;
}
static void fpu_init_state(Emu *e)
{
    int i;
    for (i = 0; i < 8; i++) memset(e->fpu_st[i], 0, 10);
    e->fpu_cw = 0x037F;
    e->fpu_sw = 0;
    e->fpu_tag = 0xFFFF;
    e->fpu_ip = e->fpu_dp = 0;
    e->fpu_cs = e->fpu_ds = e->fpu_op = 0;
}

/* ---- rounding ---------------------------------------------------- */
/* Round to an integral value under an explicit RC code (0 nearest-even,
 * 1 down, 2 up, 3 truncate).  Used by both the instruction path (which takes
 * RC from the control word) and the internal series, which always use
 * nearest-even and must not depend on the control word. */
static long double fpu_round_rc(int rc, long double v)
{
    s64 t;
    long double d;
    if (v != v) return v;
    if (v >= 9.2e18L || v <= -9.2e18L) return v;
    t = (s64)v;                  /* truncation toward zero */
    d = v - (long double)t;
    switch (rc) {
    case 0:                      /* nearest, ties to even */
        if (d > 0.5L) t += 1;
        else if (d == 0.5L) { if (t & 1) t += 1; }
        else if (d < -0.5L) t -= 1;
        else if (d == -0.5L) { if (t & 1) t -= 1; }
        break;
    case 1:                      /* toward -inf */
        if (d < 0.0L) t -= 1;
        break;
    case 2:                      /* toward +inf */
        if (d > 0.0L) t += 1;
        break;
    default:                     /* truncate */
        break;
    }
    return (long double)t;
}
static long double fpu_round_int(Emu *e, long double v)
{
    return fpu_round_rc((e->fpu_cw >> 10) & 3, v);
}
/* Round a result to the precision the control word selects (single 24 bits,
 * double 53, extended 64).  The host cast does exactly what FNSTS does. */
static long double fpu_prec(Emu *e, long double v)
{
    int pc = (e->fpu_cw >> 8) & 3;
    if (pc == 3) return v;
    if (pc == 0) {
        float f = (float)v;
        if (fpu_ld_is_finite(v)) {
            if (!fpu_ld_is_finite((long double)f)) fpu_exc(e, FPU_OE | FPU_PE);
            else if (f == 0.0f && v != 0.0L) fpu_exc(e, FPU_UE | FPU_PE);
            else if ((long double)f != v) fpu_exc(e, FPU_PE);
        }
        return (long double)f;
    }
    {
        double d = (double)v;
        if (fpu_ld_is_finite(v)) {
            if (!fpu_ld_is_finite((long double)d)) fpu_exc(e, FPU_OE | FPU_PE);
            else if (d == 0.0 && v != 0.0L) fpu_exc(e, FPU_UE | FPU_PE);
            else if ((long double)d != v) fpu_exc(e, FPU_PE);
        }
        return (long double)d;
    }
}
static void fpu_check_result(Emu *e, long double r)
{
    if (fpu_ld_is_denorm(r)) fpu_exc(e, FPU_DE);
}

/* ---- elementary functions without libm --------------------------- */
static const long double FPU_LN2  = 0.69314718055994530941723212145818L;
static const long double FPU_PI   = 3.14159265358979323846264338327950L;
static const long double FPU_PI2  = 1.57079632679489661923132169163975L;
static const long double FPU_INV_LN2 = 1.44269504088896340735992468100189L;
static const long double FPU_L2T  = 3.32192809488736234787031942948939L;
static const long double FPU_LG2  = 0.30102999566398119521373889472449L;

static long double fpu_pow2i(int n)
{
    long double r = 1.0L, b;
    u32 m;
    if (n == 0) return 1.0L;
    b = (n < 0) ? 0.5L : 2.0L;
    m = (u32)(n < 0 ? -n : n);
    while (m) {
        if (m & 1) r *= b;
        b *= b;
        m >>= 1;
        if (!fpu_ld_is_finite(r)) return r;
    }
    return r;
}
static long double fpu_sqrt_ld(long double v)
{
    long double r;
    int i;
    if (v != v || v <= 0.0L) return v;
    if (v == fpu_inf_ld()) return v;
    r = (v > 1.0L) ? v : 1.0L;
    for (i = 0; i < 200; i++) {
        long double nr = 0.5L * (r + v / r);
        if (nr == r) break;
        r = nr;
    }
    return r;
}
/* e^x by reduction to |r| <= ln2/2 and a Taylor series */
static long double fpu_exp_ld(long double x)
{
    long double n, r, term, sum;
    int i;
    if (x != x) return x;
    if (x == fpu_inf_ld()) return x;
    if (x == -fpu_inf_ld()) return 0.0L;
    if (x > 12000.0L) return fpu_inf_ld();
    if (x < -12000.0L) return 0.0L;
    n = fpu_round_rc(0, x * FPU_INV_LN2);
    r = x - n * FPU_LN2;
    term = 1.0L; sum = 1.0L;
    for (i = 1; i < 30; i++) {
        term = term * r / (long double)i;
        sum += term;
        if (term < 1e-21L && term > -1e-21L) break;
    }
    return sum * fpu_pow2i((int)n);
}
static long double fpu_log2_ld(long double x)
{
    long double t, t2, term, sum, sc;
    int e2 = 0, i;
    if (x != x) return x;
    if (x <= 0.0L) return fpu_nan_ld();
    if (x == fpu_inf_ld()) return x;
    if (x == 0.0L) return -fpu_inf_ld();
    sc = x;
    while (sc >= 2.0L) { sc *= 0.5L; e2++; }
    while (sc < 1.0L)  { sc *= 2.0L; e2--; }
    /* log2(m) = 2/ln2 * (t + t^3/3 + t^5/5 + ...), t = (m-1)/(m+1) */
    t = (sc - 1.0L) / (sc + 1.0L);
    t2 = t * t;
    term = t; sum = 0.0L;
    for (i = 1; i < 45; i += 2) {
        sum += term / (long double)i;
        term *= t2;
    }
    return (long double)e2 + sum * (2.0L / FPU_LN2);
}
static long double fpu_atan_ld(long double x)
{
    int neg = 0, inv = 0, halvings = 0;
    long double x2, term, sum;
    int i;
    if (x != x) return x;
    if (x < 0.0L) { x = -x; neg = 1; }
    if (x == fpu_inf_ld()) { sum = FPU_PI2; if (neg) sum = -sum; return sum; }
    if (x > 1.0L) { x = 1.0L / x; inv = 1; }
    /* atan(x) = 2*atan(x / (1 + sqrt(1+x^2)))  -- shrink until small */
    while (x > 0.05L && halvings < 8) {
        x = x / (1.0L + fpu_sqrt_ld(1.0L + x * x));
        halvings++;
    }
    x2 = x * x;
    term = x; sum = 0.0L;
    for (i = 1; i < 80; i += 2) {
        sum += term / (long double)((i & 1) ? i : -i);
        term *= -x2;
    }
    sum *= (long double)(1 << halvings);
    if (inv) sum = FPU_PI2 - sum;
    return neg ? -sum : sum;
}
static long double fpu_atan2_ld(long double y, long double x)
{
    if (x != x || y != y) return fpu_nan_ld();
    if (x == 0.0L && y == 0.0L) return 0.0L;
    if (x > 0.0L) return fpu_atan_ld(y / x);
    if (x < 0.0L) return y >= 0.0L ? fpu_atan_ld(y / x) + FPU_PI
                                  : fpu_atan_ld(y / x) - FPU_PI;
    return y > 0.0L ? FPU_PI2 : -FPU_PI2;      /* x == 0 */
}
/* sin/cos with quadrant reduction by pi/2 */
static void fpu_sin_cos_ld(long double x, long double *s, long double *c)
{
    long double k, r, r2, ts, tc, ss, cc;
    int q, i;
    if (x != x) { *s = *c = x; return; }
    if (!fpu_ld_is_finite(x)) { *s = *c = fpu_nan_ld(); return; }
    k = fpu_round_rc(0, x * (2.0L / FPU_PI));
    r = x - k * FPU_PI2;
    q = ((s64)k) & 3;
    r2 = r * r;
    ts = r; ss = r; tc = 1.0L; cc = 1.0L;
    for (i = 1; i < 26; i++) {
        ts = -ts * r2 / (long double)((2 * i) * (2 * i + 1));
        tc = -tc * r2 / (long double)((2 * i - 1) * (2 * i));
        ss += ts;
        cc += tc;
        if (ts < 1e-21L && ts > -1e-21L && tc < 1e-21L && tc > -1e-21L) break;
    }
    if (q < 0) q += 4;
    switch (q) {
    case 0: *s = ss;  *c = cc;  break;
    case 1: *s = cc;  *c = -ss; break;
    case 2: *s = -ss; *c = -cc; break;
    default: *s = -cc; *c = ss; break;
    }
}

/* ---- memory access ----------------------------------------------- */
static long double fpu_mem_real(Emu *e, u16 sel, u32 off, int is64)
{
    if (is64) {
        u32 lo = rd_mem(e, sel, off, 32);
        u32 hi = rd_mem(e, sel, off + 4, 32);
        u64 bits = ((u64)hi << 32) | lo;
        double d;
        memcpy(&d, &bits, 8);
        return (long double)d;
    }
    {
        u32 bits = rd_mem(e, sel, off, 32);
        float f;
        memcpy(&f, &bits, 4);
        return (long double)f;
    }
}
static long double fpu_mem_int(Emu *e, u16 sel, u32 off, int width)
{
    if (width == 16) return (long double)(s16)rd_mem(e, sel, off, 16);
    if (width == 32) return (long double)(s32)rd_mem(e, sel, off, 32);
    {
        u32 lo = rd_mem(e, sel, off, 32);
        u32 hi = rd_mem(e, sel, off + 4, 32);
        return (long double)(s64)(((u64)hi << 32) | lo);
    }
}
static void fpu_store_real(Emu *e, long double v, u16 sel, u32 off, int is64)
{
    if (is64) {
        double d = (double)v;
        u64 bits;
        memcpy(&bits, &d, 8);
        wr_mem(e, sel, off, (u32)(bits & 0xFFFFFFFFu), 32);
        wr_mem(e, sel, off + 4, (u32)(bits >> 32), 32);
    } else {
        float f = (float)v;
        u32 bits;
        memcpy(&bits, &f, 4);
        wr_mem(e, sel, off, bits, 32);
    }
}
/* Convert to a signed integer with the control word's rounding; returns 0 and
 * stores the "integer indefinite" value on invalid/overflow. */
static int fpu_store_int(Emu *e, long double v, u16 sel, u32 off, int width)
{
    long double r = fpu_round_int(e, v);
    int ok = 1;
    if (r != r) ok = 0;
    else if (width == 16) { if (r > 32767.0L || r < -32768.0L) ok = 0; }
    else if (width == 32) { if (r > 2147483647.0L || r < -2147483648.0L) ok = 0; }
    else { if (r >= 9.2233720368547758e18L || r <= -9.2233720368547758e18L) ok = 0; }
    if (!ok) {
        fpu_exc(e, FPU_IE);
        if (width == 16) wr_mem(e, sel, off, 0x8000u, 16);
        else if (width == 32) wr_mem(e, sel, off, 0x80000000u, 32);
        else {
            wr_mem(e, sel, off, 0, 32);
            wr_mem(e, sel, off + 4, 0x80000000u, 32);
        }
        return 0;
    }
    if (width == 16) wr_mem(e, sel, off, (u16)(s16)(s64)r, 16);
    else if (width == 32) wr_mem(e, sel, off, (u32)(s32)(s64)r, 32);
    else {
        u64 bits = (u64)(s64)r;
        wr_mem(e, sel, off, (u32)(bits & 0xFFFFFFFFu), 32);
        wr_mem(e, sel, off + 4, (u32)(bits >> 32), 32);
    }
    return 1;
}
static void fpu_store_tbyte(Emu *e, long double v, u16 sel, u32 off)
{
    u8 r[10];
    int i;
    fpu_raw_from_ld(v, r);
    for (i = 0; i < 10; i++) wr_mem(e, sel, off + (u32)i, r[i], 8);
}
static long double fpu_load_tbyte(Emu *e, u16 sel, u32 off)
{
    u8 r[10];
    int i;
    for (i = 0; i < 10; i++) r[i] = (u8)rd_mem(e, sel, off + (u32)i, 8);
    return fpu_ld_from_raw(r);
}

/* ---- packed BCD -------------------------------------------------- */
static long double fpu_ld_bcd(Emu *e, u16 sel, u32 off)
{
    u8 d[10];
    long double v = 0.0L;
    int i, ok = 1;
    for (i = 0; i < 10; i++) d[i] = (u8)rd_mem(e, sel, off + (u32)i, 8);
    for (i = 9; i >= 0; i--) {
        int lo = d[i] & 0xF, hi = (d[i] >> 4) & 0xF;
        if (hi > 9 || lo > 9) ok = 0;
        v = v * 100.0L + (long double)hi * 10.0L + (long double)lo;
    }
    if (!ok) { fpu_exc(e, FPU_IE); return fpu_nan_ld(); }
    if (d[9] & 0x80) v = -v;
    return v;
}
static void fpu_st_bcd(Emu *e, long double v, u16 sel, u32 off)
{
    u8 d[10];
    long double a = fpu_round_int(e, v);
    int i;
    memset(d, 0, sizeof d);
    if (a != a) { fpu_exc(e, FPU_IE); }
    else if (a > 9.999999999999999999e17L || a < -9.999999999999999999e17L) {
        fpu_exc(e, FPU_IE);
    } else {
        int neg = a < 0.0L;
        if (neg) a = -a;
        for (i = 0; i < 9; i++) {
            int pair = (int)(a - (long double)(s64)(a / 100.0L) * 100.0L);
            a = (long double)(s64)(a / 100.0L);
            d[i] = (u8)(((pair / 10) << 4) | (pair % 10));
        }
        if (neg) d[9] |= 0x80;
    }
    for (i = 0; i < 10; i++) wr_mem(e, sel, off + (u32)i, d[i], 8);
}

/* ---- environment / save area images (16-bit and 32-bit layouts) --- */
static u32 fpu_env_size(Emu *e, int is32) { (void)e; return is32 ? 28u : 14u; }
static void fpu_store_env(Emu *e, u16 sel, u32 off, int is32)
{
    wr_mem(e, sel, off, e->fpu_cw, 16);
    wr_mem(e, sel, off + 2, e->fpu_sw, 16);
    wr_mem(e, sel, off + 4, e->fpu_tag, 16);
    if (!is32) {
        wr_mem(e, sel, off + 6, e->fpu_ip & 0xFFFF, 32);
        wr_mem(e, sel, off + 8, e->fpu_cs, 16);
        wr_mem(e, sel, off + 10, e->fpu_dp & 0xFFFF, 32);
        wr_mem(e, sel, off + 12, e->fpu_ds, 16);
    } else {
        wr_mem(e, sel, off + 6, 0, 16);            /* 32-bit format pad */
        wr_mem(e, sel, off + 8, e->fpu_ip, 32);
        wr_mem(e, sel, off + 12, e->fpu_cs, 16);
        wr_mem(e, sel, off + 14, e->fpu_op, 16);
        wr_mem(e, sel, off + 16, e->fpu_dp, 32);
        wr_mem(e, sel, off + 20, e->fpu_ds, 16);
        wr_mem(e, sel, off + 22, 0, 32);
    }
}
static void fpu_load_env(Emu *e, u16 sel, u32 off, int is32)
{
    e->fpu_cw = (u16)rd_mem(e, sel, off, 16);
    e->fpu_sw = (u16)rd_mem(e, sel, off + 2, 16);
    e->fpu_tag = (u16)rd_mem(e, sel, off + 4, 16);
    if (!is32) {
        e->fpu_ip = rd_mem(e, sel, off + 6, 16);
        e->fpu_cs = (u16)rd_mem(e, sel, off + 8, 16);
        e->fpu_dp = rd_mem(e, sel, off + 10, 16);
        e->fpu_ds = (u16)rd_mem(e, sel, off + 12, 16);
    } else {
        e->fpu_ip = rd_mem(e, sel, off + 8, 32);
        e->fpu_cs = (u16)rd_mem(e, sel, off + 12, 16);
        e->fpu_op = (u16)rd_mem(e, sel, off + 14, 16);
        e->fpu_dp = rd_mem(e, sel, off + 16, 32);
        e->fpu_ds = (u16)rd_mem(e, sel, off + 20, 16);
    }
}
static void fpu_store_all(Emu *e, u16 sel, u32 off, int is32)
{
    u32 base = off + fpu_env_size(e, is32);
    int i;
    fpu_store_env(e, sel, off, is32);
    for (i = 0; i < 8; i++) {
        int k;
        for (k = 0; k < 10; k++) wr_mem(e, sel, base + (u32)(i * 10 + k), e->fpu_st[i][k], 8);
    }
    fpu_init_state(e);                    /* FNSAVE re-initialises */
}
static void fpu_load_all(Emu *e, u16 sel, u32 off, int is32)
{
    u32 base = off + fpu_env_size(e, is32);
    int i;
    fpu_load_env(e, sel, off, is32);
    for (i = 0; i < 8; i++) {
        int k;
        for (k = 0; k < 10; k++) e->fpu_st[i][k] = (u8)rd_mem(e, sel, base + (u32)(i * 10 + k), 8);
    }
}

/* ---- comparisons ------------------------------------------------- */
/* Set the condition codes from a vs b; returns 1 greater, -1 less, 0 equal,
 * 2 unordered. */
static int fpu_cmp_cc(Emu *e, long double a, long double b)
{
    if (fpu_ld_is_nan(a) || fpu_ld_is_nan(b)) {
        fpu_set_cc(e, 1, 1, 1);
        fpu_exc(e, FPU_IE);
        return 2;
    }
    if (a > b) { fpu_set_cc(e, 0, 0, 0); return 1; }
    if (a < b) { fpu_set_cc(e, 0, 0, 1); return -1; }
    fpu_set_cc(e, 1, 0, 0);
    return 0;
}
/* The 387's FCOMI/FUCOMI put the result in ZF/PF/CF instead. */
static void fpu_cmp_flags(Emu *e, long double a, long double b, int quiet_nan)
{
    (void)quiet_nan;
    if (fpu_ld_is_nan(a) || fpu_ld_is_nan(b)) {
        setf(e, F_CF, 1); setf(e, F_PF, 1); setf(e, F_ZF, 1);
        fpu_exc(e, FPU_IE);
        return;
    }
    setf(e, F_CF, a < b);
    setf(e, F_PF, 0);
    setf(e, F_ZF, a == b);
}

/* ---- arithmetic -------------------------------------------------- */
#define FPU_OP_ADD 0
#define FPU_OP_SUB 1
#define FPU_OP_SUBR 2
#define FPU_OP_MUL 3
#define FPU_OP_DIV 4
#define FPU_OP_DIVR 5
static long double fpu_arith(Emu *e, int kind, long double a, long double b)
{
    long double r;
    if (fpu_ld_is_nan(a)) return a;
    if (fpu_ld_is_nan(b)) return b;
    switch (kind) {
    case FPU_OP_ADD: r = a + b; break;
    case FPU_OP_SUB: r = a - b; break;
    case FPU_OP_SUBR: r = b - a; break;
    case FPU_OP_MUL: r = a * b; break;
    case FPU_OP_DIV:
    case FPU_OP_DIVR:
        if (kind == FPU_OP_DIVR) { long double t = a; a = b; b = t; }
        if (b == 0.0L) {
            fpu_exc(e, FPU_ZE);
            return a == 0.0L ? fpu_nan_ld() : (a < 0.0L ? -fpu_inf_ld() : fpu_inf_ld());
        }
        if (!fpu_ld_is_finite(a) && !fpu_ld_is_finite(b)) {
            fpu_exc(e, FPU_IE);
            return fpu_nan_ld();
        }
        r = a / b;
        break;
    default: r = a; break;
    }
    if (fpu_ld_is_finite(a) && fpu_ld_is_finite(b) && !fpu_ld_is_finite(r)) fpu_exc(e, FPU_OE);
    r = fpu_prec(e, r);
    fpu_check_result(e, r);
    return r;
}

/* ---- the opcode -------------------------------------------------- */
static int step_fpu(Emu *e, u8 op, int seg_ov)
{
    MRM m;
    int i;
    decode_mrm(e, &m, seg_ov);
    if (!e->fpu_present) return 0;        /* no coprocessor: length only */
    if (m.is_reg) {
        /* mod=11: the opcode byte is C0h | reg | rm, so rebuild the whole
         * second byte instead of comparing the two fields separately. */
        int r = 0xC0 | (m.reg << 3) | m.rm;
        int j = m.rm;
        switch (op) {
        /* ---------------- D8: ST(0) op= ST(i) ---------------- */
        case 0xD8:
            if (r >= 0xC0 && r <= 0xC7) { fpu_put(e, 0, fpu_arith(e, FPU_OP_ADD, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            if (r >= 0xC8 && r <= 0xCF) { fpu_put(e, 0, fpu_arith(e, FPU_OP_MUL, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            if (r >= 0xD0 && r <= 0xD7) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); return 0; }
            if (r >= 0xD8 && r <= 0xDF) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); (void)fpu_pop(e); return 0; }
            if (r >= 0xE0 && r <= 0xE7) { fpu_put(e, 0, fpu_arith(e, FPU_OP_SUB, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            if (r >= 0xE8 && r <= 0xEF) { fpu_put(e, 0, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            if (r >= 0xF0 && r <= 0xF7) { fpu_put(e, 0, fpu_arith(e, FPU_OP_DIV, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            if (r >= 0xF8 && r <= 0xFF) { fpu_put(e, 0, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, 0), fpu_get(e, j))); return 0; }
            break;
        /* ---------------- D9: loads, unary ops, constants ----- */
        case 0xD9:
            if (r >= 0xC0 && r <= 0xC7) { fpu_push(e, fpu_get(e, j)); return 0; }
            if (r >= 0xC8 && r <= 0xCF) {                 /* FXCH */
                long double a = fpu_get(e, 0), b = fpu_get(e, j);
                fpu_put(e, 0, b);
                fpu_put(e, j, a);
                fpu_set_c1(e, 0);
                return 0;
            }
            switch (r) {
            case 0xD0: fpu_set_c1(e, 0); return 0;                       /* FNOP */
            case 0xE0: fpu_put(e, 0, -fpu_get(e, 0)); fpu_set_c1(e, 0); return 0;   /* FCHS */
            case 0xE1: {                                                  /* FABS */
                long double v = fpu_get(e, 0);
                fpu_put(e, 0, v < 0.0L ? -v : v);
                fpu_set_c1(e, 0);
                return 0;
            }
            case 0xE4: fpu_cmp_cc(e, fpu_get(e, 0), 0.0L); return 0;      /* FTST */
            case 0xE5: {                                                  /* FXAM */
                u8 *rp = fpu_reg(e, 0);
                int c3 = 0, c2 = 0, c0 = 0;
                if (fpu_tag_get(e, fpu_phys_of(e, 0)) == FPU_TAG_EMPTY) { c3 = 1; c0 = 1; }
                else if (fpu_raw_is_nan(rp)) { c0 = 1; }
                else if (fpu_raw_is_inf(rp)) { c3 = 1; c2 = 1; c0 = 1; }
                else if (fpu_raw_is_zero(rp)) { c3 = 1; }
                else if (fpu_exp_field(rp) == 0) { c2 = 1; c0 = 1; }
                else { c2 = 1; }
                fpu_set_cc(e, c3, c2, c0);
                fpu_set_c1(e, fpu_sign_bit(rp));
                return 0;
            }
            case 0xE8: fpu_push(e, 1.0L); return 0;
            case 0xE9: fpu_push(e, FPU_L2T); return 0;
            case 0xEA: fpu_push(e, FPU_INV_LN2); return 0;
            case 0xEB: fpu_push(e, FPU_PI); return 0;
            case 0xEC: fpu_push(e, FPU_LG2); return 0;
            case 0xED: fpu_push(e, FPU_LN2); return 0;
            case 0xEE: fpu_push(e, 0.0L); return 0;
            case 0xF0: {                                                  /* F2XM1 */
                long double x = fpu_get(e, 0);
                if (x < -1.0L || x > 1.0L) { fpu_exc(e, FPU_IE); break; }
                fpu_put(e, 0, fpu_exp_ld(x * FPU_LN2) - 1.0L);
                return 0;
            }
            case 0xF1: {                                                  /* FYL2X */
                long double y = fpu_get(e, 0), x = fpu_get(e, 1);
                long double r;
                if (x < 0.0L) { fpu_exc(e, FPU_IE); r = fpu_nan_ld(); }
                else r = y * fpu_log2_ld(x);
                (void)fpu_pop(e);
                fpu_put(e, 0, r);
                return 0;
            }
            case 0xF2: {                                                  /* FPTAN */
                long double x = fpu_get(e, 0), s, c;
                if (!fpu_ld_is_finite(x) || x >= 9.2e18L || x <= -9.2e18L) { fpu_exc(e, FPU_IE); break; }
                fpu_sin_cos_ld(x, &s, &c);
                if (c == 0.0L) { fpu_exc(e, FPU_ZE); fpu_put(e, 0, fpu_inf_ld()); }
                else fpu_put(e, 0, s / c);
                fpu_push(e, 1.0L);                                        /* C2 := 0 */
                return 0;
            }
            case 0xF3: {                                                  /* FPATAN */
                long double y = fpu_get(e, 0), x = fpu_get(e, 1);
                long double r = fpu_atan2_ld(y, x);
                (void)fpu_pop(e);
                fpu_put(e, 0, r);
                return 0;
            }
            case 0xF4: {                                                  /* FXTRACT */
                long double v = fpu_get(e, 0), mant, ex;
                u8 rw[10];
                if (v != v) { fpu_exc(e, FPU_IE); break; }
                if (!fpu_ld_is_finite(v)) { fpu_push(e, v < 0.0L ? -fpu_inf_ld() : fpu_inf_ld()); fpu_put(e, 0, v); break; }
                if (v == 0.0L) { fpu_push(e, -fpu_inf_ld()); fpu_put(e, 0, 0.0L); break; }
                fpu_raw_from_ld(v, rw);
                ex = (long double)(fpu_exp_field(rw) - 16383);
                {
                    /* mantissa with exponent forced to 0 => [1,2) */
                    int sign = fpu_sign_bit(rw);
                    fpu_set_raw(rw, sign, 16383, fpu_mant_field(rw));
                    mant = fpu_ld_from_raw(rw);
                }
                fpu_put(e, 0, ex);                                        /* exponent first */
                fpu_push(e, mant);
                return 0;
            }
            case 0xF5:                                                    /* FPREM1 */
            case 0xF8: {                                                  /* FPREM */
                long double x = fpu_get(e, 0), y = fpu_get(e, 1), q, r;
                int qbits, incomplete = 0;
                if (x != x || y != y) { fpu_exc(e, FPU_IE); fpu_put(e, 0, fpu_nan_ld()); return 0; }
                if (!fpu_ld_is_finite(x) || y == 0.0L) { fpu_exc(e, FPU_IE); fpu_put(e, 0, fpu_nan_ld()); return 0; }
                if (!fpu_ld_is_finite(y)) { fpu_set_cc(e, 0, 0, 0); fpu_set_c1(e, 0); return 0; }
                q = x / y;
                if (q > 9.2233720368547758e18L || q < -9.2233720368547758e18L) incomplete = 1;
                q = fpu_round_int(e, q);
                r = x - q * y;
                if (incomplete) q = 0.0L;
                qbits = (int)((s64)q & 7);
                fpu_set_cc(e, (qbits >> 1) & 1, incomplete, (qbits >> 2) & 1);
                fpu_set_c1(e, qbits & 1);
                fpu_put(e, 0, r);
                return 0;
            }
            case 0xF6: fpu_set_top(e, (fpu_top(e) + 1) & 7); fpu_set_c1(e, 0); return 0;  /* FDECSTP */
            case 0xF7: fpu_set_top(e, (fpu_top(e) - 1) & 7); fpu_set_c1(e, 0); return 0;  /* FINCSTP */
            case 0xF9: {                                                  /* FYL2XP1 */
                long double y = fpu_get(e, 0), x = fpu_get(e, 1), r;
                if (x <= -1.0L) { fpu_exc(e, FPU_IE); r = fpu_nan_ld(); }
                else r = y * fpu_log2_ld(1.0L + x);
                (void)fpu_pop(e);
                fpu_put(e, 0, r);
                return 0;
            }
            case 0xFA: {                                                  /* FSQRT */
                long double v = fpu_get(e, 0);
                if (v < 0.0L) { fpu_exc(e, FPU_IE); fpu_put(e, 0, fpu_nan_ld()); return 0; }
                fpu_put(e, 0, fpu_sqrt_ld(v));
                return 0;
            }
            case 0xFB: {                                                  /* FSINCOS */
                long double x = fpu_get(e, 0), s, c;
                if (!fpu_ld_is_finite(x) || x >= 9.2e18L || x <= -9.2e18L) { fpu_exc(e, FPU_IE); break; }
                fpu_sin_cos_ld(x, &s, &c);
                fpu_put(e, 0, s);
                fpu_push(e, c);
                return 0;
            }
            case 0xFC:                                                    /* FRNDINT */
                fpu_put(e, 0, fpu_round_int(e, fpu_get(e, 0)));
                return 0;
            case 0xFD: {                                                  /* FSCALE */
                long double x = fpu_get(e, 0), s = fpu_get(e, 1);
                long double t = fpu_round_int(e, s);
                if (t != t) { fpu_exc(e, FPU_IE); break; }
                if (t > 20000.0L) { fpu_exc(e, FPU_OE); fpu_put(e, 0, fpu_inf_ld()); return 0; }
                if (t < -20000.0L) { fpu_exc(e, FPU_UE); fpu_put(e, 0, 0.0L); return 0; }
                fpu_put(e, 0, fpu_prec(e, x * fpu_pow2i((int)t)));
                return 0;
            }
            case 0xFE: {                                                  /* FSIN */
                long double x = fpu_get(e, 0), s, c;
                if (!fpu_ld_is_finite(x) || x >= 9.2e18L || x <= -9.2e18L) { fpu_exc(e, FPU_IE); break; }
                fpu_sin_cos_ld(x, &s, &c);
                fpu_put(e, 0, s);
                e->fpu_sw &= (u16)~FPU_C2;
                return 0;
            }
            case 0xFF: {                                                  /* FCOS */
                long double x = fpu_get(e, 0), s, c;
                if (!fpu_ld_is_finite(x) || x >= 9.2e18L || x <= -9.2e18L) { fpu_exc(e, FPU_IE); break; }
                fpu_sin_cos_ld(x, &s, &c);
                fpu_put(e, 0, c);
                e->fpu_sw &= (u16)~FPU_C2;
                return 0;
            }
            default: break;
            }
            break;
        /* ---------------- DA: integer add/compare, FCMOVcc ---- */
        case 0xDA:
            if (r >= 0xC0 && r <= 0xDF) {                 /* FCMOVcc */
                int cc;
                switch ((r >> 3) & 3) {
                case 0: cc = getf(e, F_CF); break;
                case 1: cc = getf(e, F_ZF); break;
                case 2: cc = getf(e, F_CF) || getf(e, F_ZF); break;
                default: cc = getf(e, F_PF); break;
                }
                if (cc) fpu_put(e, 0, fpu_get(e, m.rm));
                return 0;
            }
            if (r == 0xE9) {                              /* FUCOMPP */
                fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, 1));
                (void)fpu_pop(e);
                (void)fpu_pop(e);
                return 0;
            }
            break;
        /* ---------------- DB: FCMOVNcc, FUCOMI/FCOMI, control - */
        case 0xDB:
            if (r >= 0xC0 && r <= 0xDF) {                 /* FCMOVNcc */
                int cc;
                switch ((r >> 3) & 3) {
                case 0: cc = !getf(e, F_CF); break;
                case 1: cc = !getf(e, F_ZF); break;
                case 2: cc = !(getf(e, F_CF) || getf(e, F_ZF)); break;
                default: cc = !getf(e, F_PF); break;
                }
                if (cc) fpu_put(e, 0, fpu_get(e, m.rm));
                return 0;
            }
            if (r >= 0xE8 && r <= 0xEF) {                 /* FUCOMI */
                fpu_cmp_flags(e, fpu_get(e, 0), fpu_get(e, m.rm), 1);
                fpu_set_c1(e, 0);
                return 0;
            }
            if (r >= 0xF0 && r <= 0xF7) {                 /* FCOMI */
                fpu_cmp_flags(e, fpu_get(e, 0), fpu_get(e, m.rm), 0);
                fpu_set_c1(e, 0);
                return 0;
            }
            if (r == 0xE0 || r == 0xE1 || r == 0xE4) return 0;   /* FENI/FDISI/FSETPM */
            if (r == 0xE2) { e->fpu_sw &= 0x7F00; return 0; }    /* FNCLEX */
            if (r == 0xE3) { fpu_init_state(e); return 0; }      /* FNINIT */
            break;
        /* ---------------- DC: ST(i) op= ST(0) ---------------- */
        case 0xDC:
            if (r >= 0xC0 && r <= 0xC7) { fpu_put(e, j, fpu_arith(e, FPU_OP_ADD, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            if (r >= 0xC8 && r <= 0xCF) { fpu_put(e, j, fpu_arith(e, FPU_OP_MUL, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            if (r >= 0xD0 && r <= 0xD7) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); return 0; }
            if (r >= 0xD8 && r <= 0xDF) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); (void)fpu_pop(e); return 0; }
            if (r >= 0xE0 && r <= 0xE7) { fpu_put(e, j, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            if (r >= 0xE8 && r <= 0xEF) { fpu_put(e, j, fpu_arith(e, FPU_OP_SUB, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            if (r >= 0xF0 && r <= 0xF7) { fpu_put(e, j, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            if (r >= 0xF8 && r <= 0xFF) { fpu_put(e, j, fpu_arith(e, FPU_OP_DIV, fpu_get(e, j), fpu_get(e, 0))); return 0; }
            break;
        /* ---------------- DD: free/store ST(i), FUCOM ---------------- */
        case 0xDD:
            if (r >= 0xC0 && r <= 0xC7) {                 /* FFREE */
                fpu_tag_set(e, fpu_phys_of(e, j), FPU_TAG_EMPTY);
                return 0;
            }
            if (r >= 0xD0 && r <= 0xD7) { fpu_put(e, j, fpu_get(e, 0)); return 0; }   /* FST */
            if (r >= 0xD8 && r <= 0xDF) { fpu_put(e, j, fpu_pop(e)); return 0; }      /* FSTP */
            if (r >= 0xE0 && r <= 0xE7) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); return 0; }
            if (r >= 0xE8 && r <= 0xEF) { fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, j)); (void)fpu_pop(e); return 0; }
            break;
        /* ---------------- DE: popped arithmetic, FCOMPP -------- */
        case 0xDE:
            if (r >= 0xC0 && r <= 0xC7) {
                long double v = fpu_arith(e, FPU_OP_ADD, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r >= 0xC8 && r <= 0xCF) {
                long double v = fpu_arith(e, FPU_OP_MUL, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r >= 0xE0 && r <= 0xE7) {
                long double v = fpu_arith(e, FPU_OP_SUBR, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r >= 0xE8 && r <= 0xEF) {
                long double v = fpu_arith(e, FPU_OP_SUB, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r >= 0xF0 && r <= 0xF7) {
                long double v = fpu_arith(e, FPU_OP_DIVR, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r >= 0xF8 && r <= 0xFF) {
                long double v = fpu_arith(e, FPU_OP_DIV, fpu_get(e, j), fpu_get(e, 0));
                (void)fpu_pop(e);
                fpu_put(e, 0, v);
                return 0;
            }
            if (r == 0xD9) {                              /* FCOMPP */
                fpu_cmp_cc(e, fpu_get(e, 0), fpu_get(e, 1));
                (void)fpu_pop(e);
                (void)fpu_pop(e);
                return 0;
            }
            break;
        /* ---------------- DF: FFREEP, FNSTSW AX, FUCOMIP ---- */
        case 0xDF:
            if (r >= 0xC0 && r <= 0xC7) {
                fpu_tag_set(e, fpu_phys_of(e, j), FPU_TAG_EMPTY);
                return 0;
            }
            if (r == 0xE0) { e->ax = e->fpu_sw; return 0; }
            if (r >= 0xE8 && r <= 0xEF) {                 /* FUCOMIP */
                fpu_cmp_flags(e, fpu_get(e, 0), fpu_get(e, m.rm), 1);
                (void)fpu_pop(e);
                return 0;
            }
            if (r >= 0xF0 && r <= 0xF7) {                 /* FCOMIP */
                fpu_cmp_flags(e, fpu_get(e, 0), fpu_get(e, m.rm), 0);
                (void)fpu_pop(e);
                return 0;
            }
            break;
        }
        return 0;
    }

    /* ---- memory forms ---- */
    {
        u16 sel = mrm_seg(e, &m);
        u32 off = m.ea;
        int is32 = op_is32(e);
        switch (op) {
        case 0xD8:                                    /* m32real arithmetic */
            switch (m.reg) {
            case 0: fpu_put(e, 0, fpu_arith(e, FPU_OP_ADD, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            case 1: fpu_put(e, 0, fpu_arith(e, FPU_OP_MUL, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            case 2: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0)); break;
            case 3: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0)); (void)fpu_pop(e); break;
            case 4: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUB, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            case 5: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            case 6: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIV, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            default: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, 0), fpu_mem_real(e, sel, off, 0))); break;
            }
            return 0;
        case 0xDC:                                    /* m64real arithmetic */
            switch (m.reg) {
            case 0: fpu_put(e, 0, fpu_arith(e, FPU_OP_ADD, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            case 1: fpu_put(e, 0, fpu_arith(e, FPU_OP_MUL, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            case 2: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1)); break;
            case 3: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1)); (void)fpu_pop(e); break;
            case 4: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUB, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            case 5: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            case 6: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIV, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            default: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, 0), fpu_mem_real(e, sel, off, 1))); break;
            }
            return 0;
        case 0xDA:                                    /* m32int arithmetic */
            switch (m.reg) {
            case 0: fpu_put(e, 0, fpu_arith(e, FPU_OP_ADD, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            case 1: fpu_put(e, 0, fpu_arith(e, FPU_OP_MUL, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            case 2: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32)); break;
            case 3: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32)); (void)fpu_pop(e); break;
            case 4: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUB, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            case 5: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            case 6: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIV, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            default: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, 0), fpu_mem_int(e, sel, off, 32))); break;
            }
            return 0;
        case 0xDE:                                    /* m16int arithmetic */
            switch (m.reg) {
            case 0: fpu_put(e, 0, fpu_arith(e, FPU_OP_ADD, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            case 1: fpu_put(e, 0, fpu_arith(e, FPU_OP_MUL, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            case 2: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16)); break;
            case 3: fpu_cmp_cc(e, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16)); (void)fpu_pop(e); break;
            case 4: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUB, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            case 5: fpu_put(e, 0, fpu_arith(e, FPU_OP_SUBR, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            case 6: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIV, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            default: fpu_put(e, 0, fpu_arith(e, FPU_OP_DIVR, fpu_get(e, 0), fpu_mem_int(e, sel, off, 16))); break;
            }
            return 0;
        case 0xD9:
            switch (m.reg) {
            case 0: fpu_push(e, fpu_mem_real(e, sel, off, 0)); return 0;      /* FLD m32real */
            case 2: fpu_store_real(e, fpu_get(e, 0), sel, off, 0); return 0;  /* FST m32real */
            case 3: fpu_store_real(e, fpu_pop(e), sel, off, 0); return 0;     /* FSTP m32real */
            case 4: fpu_load_env(e, sel, off, is32); return 0;                /* FLDENV */
            case 5: e->fpu_cw = (u16)rd_mem(e, sel, off, 16); return 0;       /* FLDCW */
            case 6: fpu_store_env(e, sel, off, is32); return 0;               /* FNSTENV */
            case 7: wr_mem(e, sel, off, e->fpu_cw, 16); return 0;             /* FNSTCW */
            default: return 0;
            }
        case 0xDD:
            switch (m.reg) {
            case 0: fpu_push(e, fpu_mem_real(e, sel, off, 1)); return 0;      /* FLD m64real */
            case 2: fpu_store_real(e, fpu_get(e, 0), sel, off, 1); return 0;  /* FST m64real */
            case 3: fpu_store_real(e, fpu_pop(e), sel, off, 1); return 0;     /* FSTP m64real */
            case 4: fpu_load_all(e, sel, off, is32); return 0;                /* FRSTOR */
            case 6: fpu_store_all(e, sel, off, is32); return 0;               /* FNSAVE */
            case 7: wr_mem(e, sel, off, e->fpu_sw, 16); return 0;             /* FNSTSW m16 */
            default: return 0;
            }
        case 0xDB:
            switch (m.reg) {
            case 0: fpu_push(e, fpu_mem_int(e, sel, off, 32)); return 0;      /* FILD m32int */
            case 1: fpu_store_int(e, fpu_pop(e), sel, off, 32); return 0;     /* FISTTP (SSE3) */
            case 2: fpu_store_int(e, fpu_get(e, 0), sel, off, 32); return 0;  /* FIST m32int */
            case 3: fpu_store_int(e, fpu_pop(e), sel, off, 32); return 0;     /* FISTP m32int */
            case 5: fpu_push(e, fpu_load_tbyte(e, sel, off)); return 0;       /* FLD m80real */
            case 7: fpu_store_tbyte(e, fpu_pop(e), sel, off); return 0;       /* FSTP m80real */
            default: return 0;
            }
        case 0xDF:
            switch (m.reg) {
            case 0: fpu_push(e, fpu_mem_int(e, sel, off, 16)); return 0;      /* FILD m16int */
            case 2: fpu_store_int(e, fpu_get(e, 0), sel, off, 16); return 0;  /* FIST m16int */
            case 3: fpu_store_int(e, fpu_pop(e), sel, off, 16); return 0;     /* FISTP m16int */
            case 4: fpu_push(e, fpu_ld_bcd(e, sel, off)); return 0;           /* FBLD */
            case 5: fpu_push(e, fpu_mem_int(e, sel, off, 64)); return 0;      /* FILD m64int */
            case 6: fpu_st_bcd(e, fpu_pop(e), sel, off); return 0;            /* FBSTP */
            case 7: fpu_store_int(e, fpu_pop(e), sel, off, 64); return 0;     /* FISTP m64int */
            default: return 0;
            }
        default:
            (void)i;
            return 0;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* two-byte (0F xx) opcodes: 386 extensions + protected-mode control   */
/* ------------------------------------------------------------------ */
/* ---- 286 system instructions: selector validation ------------------ */
/* VERR/VERW (0F 00 /4 and /5), LAR (0F 02) and LSL (0F 03) are how a 286
 * program asks the descriptor tables what a selector may do.  A 286
 * protected-mode runtime (Windows/286 itself, LIM 4.0 drivers, the Borland
 * and Microsoft 286 extenders) probes a far pointer with VERR before it
 * touches it and caches a segment limit with LSL, so answering "ZF=0 always"
 * makes it refuse selectors that are perfectly valid. */
static int desc_for_sel(Emu *e, u16 sel, u32 *base, u32 *limit, u16 *attr)
{
    unsigned acc, type;
    if (sel == 0) return 0;                       /* the null selector never tests */
    if (!read_desc(e, sel, base, limit, attr)) return 0;
    acc = (unsigned)(*attr & 0xFFu);
    type = acc & 0x0Fu;
    if (!(acc & 0x10u)) {                         /* system descriptor */
        if (type == 0 || type == 8) return 0;     /* invalid / reserved */
        if (type == 0x0Au || type == 0x0Du) return 0;
    }
    return 1;
}

static unsigned desc_cpl(Emu *e) { return (e->cr0 & CR0_PE) ? (unsigned)(e->cs & 3u) : 0u; }

/* VERR (write==0) / VERW (write==1): is SEL accessible at the current
 * privilege level and, for VERW, actually writable? */
static int sel_access_ok(Emu *e, u16 sel, int write)
{
    u32 base, limit;
    u16 attr;
    unsigned acc, type, dpl, priv;
    if (!desc_for_sel(e, sel, &base, &limit, &attr)) return 0;
    acc = (unsigned)(attr & 0xFFu);
    type = acc & 0x0Fu;
    dpl = (acc >> 5) & 3u;
    priv = desc_cpl(e);
    if ((unsigned)(sel & 3u) > priv) priv = (unsigned)(sel & 3u);
    if (!(acc & 0x10u)) return 0;                 /* system: neither R nor W */
    if (write) {
        if (type & 0x08u) return 0;               /* code segment */
        if (!(type & 0x02u)) return 0;            /* read-only data */
    } else if ((type & 0x08u) && !(type & 0x02u)) {
        return 0;                                 /* execute-only code */
    }
    return dpl >= priv;
}

static int step_386(Emu *e, int seg_ov)
{
    u8 op2 = fetch8(e);
    int width = (op_is32(e) ? 32 : 16);

    switch (op2) {
    case 0x00: { /* LLDT / SLDT / LTR / STR and VERR / VERW (286) */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        switch (m.reg) {
        case 0: e->ldtr = (u16)mrm_r16(e, &m); break;              /* LLDT */
        case 1: mrm_w16(e, &m, e->ldtr); break;                    /* SLDT */
        case 2: e->tr = (u16)mrm_r16(e, &m); break;                /* LTR */
        case 3: mrm_w16(e, &m, e->tr); break;                      /* STR */
        case 4: setf(e, F_ZF, sel_access_ok(e, (u16)mrm_r16(e, &m), 0)); break; /* VERR */
        default: setf(e, F_ZF, sel_access_ok(e, (u16)mrm_r16(e, &m), 1)); break; /* VERW */
        }
        return 0;
    }
    case 0x01: { /* SGDT / SIDT / LGDT / LIDT / SMSW / LMSW / INVLPG */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        switch (m.reg) {
        case 0: /* SGDT */
            wr_mem(e, mrm_seg(e, &m), m.ea, e->gdt_limit, 16);
            wr_mem(e, mrm_seg(e, &m), m.ea + 2, e->gdt_base, 32);
            break;
        case 1: /* SIDT */
            wr_mem(e, mrm_seg(e, &m), m.ea, e->idt_limit, 16);
            wr_mem(e, mrm_seg(e, &m), m.ea + 2, e->idt_base, 32);
            break;
        case 2: { /* LGDT */
            u16 lim = (u16)rd_mem(e, mrm_seg(e, &m), m.ea, 16);
            u32 base = rd_mem(e, mrm_seg(e, &m), m.ea + 2, 32);
            if (op_is32(e)) {
                lim = (u16)rd_mem(e, mrm_seg(e, &m), m.ea, 16);
                base = rd_mem(e, mrm_seg(e, &m), m.ea + 2, 32);
            }
            e->gdt_limit = lim;
            e->gdt_base = base;
            break;
        }
        case 3: { /* LIDT */
            u16 lim = (u16)rd_mem(e, mrm_seg(e, &m), m.ea, 16);
            u32 base = rd_mem(e, mrm_seg(e, &m), m.ea + 2, 32);
            e->idt_limit = lim;
            e->idt_base = base;
            pm_patch_idt(e);
            break;
        }
        case 4: { /* SMSW: *read* the machine status word.  This used to write
                   * the operand into CR0, which is what LMSW does -- so a 286
                   * program that saved CR0 with SMSW and later restored it
                   * with LMSW was loading garbage (usually PE=0, i.e. it fell
                   * back into real mode in the middle of protected code). */
            if (m.is_reg && width == 32) w32(e, m.rm, e->cr0 & 0x0000FFFFu);
            else mrm_w16(e, &m, (u16)(e->cr0 & 0xFFFFu));
            break;
        }
        case 5: break;                                             /* reserved */
        case 6: { /* LMSW: load CR0 bits 0-3 (PE/MP/EM/TS).  It cannot clear
                   * PE, and on a 286 the whole instruction is the only way into
                   * protected mode. */
            u32 v = mrm_r16(e, &m) & 0x000Fu;
            e->cr0 = (e->cr0 & 0xFFFFFFF0u) | v;
            seg_cache_sync(e);
            break;
        }
        default: break;                                            /* INVLPG */
        }
        return 0;
    }
    case 0x06: e->cr0 &= ~CR0_TS; return 0;                        /* CLTS */
    case 0x08: case 0x09: return 0;                                /* INVD / WBINVD */
    case 0x20: { /* MOV r32, CRn */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.is_reg) {
            u32 v = 0;
            switch (m.reg) {
            case 0: v = e->cr0; break;
            case 2: v = e->cr2; break;
            case 3: v = e->cr3; break;
            default: v = e->cr4; break;
            }
            w32(e, m.rm, v);
        }
        return 0;
    }
    case 0x22: { /* MOV CRn, r32 */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.is_reg) {
            u32 v = r32(e, m.rm);
            switch (m.reg) {
            case 0:
                e->cr0 = v;
                if ((v & CR0_PG) && !(v & CR0_PE)) {
                    e->pm_fault = 1; e->pm_fault_addr = 0;
                }
                seg_cache_sync(e);
                break;
            case 2: e->cr2 = v; break;
            case 3: e->cr3 = v; break;
            default: e->cr4 = v; break;
            }
        }
        return 0;
    }
    case 0x21: case 0x25: { /* MOV r32, DRn (386) / MOV r32, TRn (386a) */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.is_reg) w32(e, m.rm, 0);      /* there are no debug/task registers here */
        return 0;
    }
    case 0x24: case 0x26: { /* MOV TRn, r32 (386a): accepted, nothing to load */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        return 0;
    }
    case 0x23: { /* MOV DRn, r32 */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.is_reg) w32(e, m.rm, 0);
        return 0;
    }
    case 0x31: { /* RDTSC */
        u64 t = plat_ticks_ms();
        e->eax = (u32)(t & 0xFFFFFFFFu);
        e->edx = (u32)(t >> 32);
        return 0;
    }
    case 0x0B: /* UD2 */
        plat_puts("UEFI-DOS: UD2 (undefined instruction)\n");
        e->halted = 1; e->exit_code = 0xFF;
        return 0;
    case 0xA2: { /* CPUID: report a plain 386/486-class CPU, no MMX/SSE */
        u32 leaf = e->eax;
        if (leaf == 0) {
            e->eax = 1;
            e->ebx = 0x534F4446u;   /* 'FDOS' */
            e->edx = 0x4F445546u;   /* 'UFDO' */
            e->ecx = 0x5344492Du;   /* '-IDS' */
        } else if (leaf == 1) {
            e->eax = 0x00000430u;   /* family 4, model 3, stepping 0 */
            e->ebx = 0;
            e->ecx = 0;
            e->edx = fpu_reported() ? 0x00000009u : 0x00000008u;   /* bit0 x87, bit3 TSC */
        } else {
            e->eax = e->ebx = e->ecx = e->edx = 0;
        }
        return 0;
    }
    case 0x80: case 0x81: case 0x82: case 0x83:
    case 0x84: case 0x85: case 0x86: case 0x87:
    case 0x88: case 0x89: case 0x8A: case 0x8B:
    case 0x8C: case 0x8D: case 0x8E: case 0x8F: { /* Jcc rel16/rel32 */
        s32 rel = (width == 32) ? fetchs32(e) : (s32)fetchs16(e);
        if (cond_true(e, (int)(op2 & 0x0F))) jmp_rel(e, rel);
        return 0;
    }
    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97:
    case 0x98: case 0x99: case 0x9A: case 0x9B:
    case 0x9C: case 0x9D: case 0x9E: case 0x9F: { /* SETcc */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        mrm_w8(e, &m, cond_true(e, (int)(op2 & 0x0F)) ? 1 : 0);
        return 0;
    }
    case 0xA0: pushv(e, e->fs, width); return 0;
    case 0xA1: set_seg_reg(e, SEG_FS, (u16)popv(e, width)); return 0;
    case 0xA8: pushv(e, e->gs, width); return 0;
    case 0xA9: set_seg_reg(e, SEG_GS, (u16)popv(e, width)); return 0;
    case 0xBA: { /* BT / BTS / BTR / BTC r/m, imm8 (386) */
        MRM m;
        int bit;
        u32 v, mask;
        decode_mrm(e, &m, seg_ov);
        bit = (int)fetch8(e);
        v = mrm_rv(e, &m, width);
        if (width == 32) { bit &= 31; mask = 1u << bit; }
        else if (width == 16) { bit &= 15; mask = 1u << bit; }
        else { bit &= 7; mask = 1u << bit; }
        setf(e, F_CF, (v & mask) != 0);
        if (m.reg == 5) mrm_wv(e, &m, v | mask, width);        /* BTS */
        else if (m.reg == 6) mrm_wv(e, &m, v & ~mask, width);  /* BTR */
        else if (m.reg == 7) mrm_wv(e, &m, v ^ mask, width);   /* BTC */
        return 0;
    }
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: { /* BT / BTS / BTR / BTC */
        MRM m;
        int bit;
        u32 v, mask;
        decode_mrm(e, &m, seg_ov);
        bit = (op2 & 0x40) ? (int)r8(e, m.reg) : (int)fetch_imm(e, width);
        v = mrm_rv(e, &m, width);
        if (width == 32) { bit &= 31; mask = 1u << bit; }
        else if (width == 16) { bit &= 15; mask = 1u << bit; }
        else { bit &= 7; mask = 1u << bit; }
        setf(e, F_CF, (v & mask) != 0);
        if (op2 == 0xAB) mrm_wv(e, &m, v | mask, width);
        else if (op2 == 0xB3) mrm_wv(e, &m, v & ~mask, width);
        else if (op2 == 0xBB) mrm_wv(e, &m, v ^ mask, width);
        return 0;
    }
    case 0xA4: case 0xA5: { /* SHLD */
        MRM m;
        unsigned cnt;
        u32 dst, src, r;
        int bits = (op2 == 0xA5) ? width : 8;
        decode_mrm(e, &m, seg_ov);
        cnt = (op2 == 0xA5) ? (unsigned)fetch8(e) : (unsigned)fetch8(e);
        src = rv(e, m.reg, bits);
        dst = mrm_rv(e, &m, bits);
        if (cnt) {
            u32 mask = (bits == 32) ? 0xFFFFFFFFu : ((1u << bits) - 1u);
            r = ((dst << cnt) | (src >> (bits - cnt))) & mask;
            setf(e, F_CF, ((dst >> (bits - cnt)) & 1u) != 0);
            if (bits == 32) set_szp32(e, r);
            else if (bits == 16) set_szp16(e, (u16)r);
            else set_szp8(e, (u8)r);
            mrm_wv(e, &m, r, bits);
        }
        return 0;
    }
    case 0xAC: case 0xAD: { /* SHRD */
        MRM m;
        unsigned cnt;
        u32 dst, src, r;
        int bits = (op2 == 0xAD) ? width : 8;
        decode_mrm(e, &m, seg_ov);
        cnt = (unsigned)fetch8(e);
        src = rv(e, m.reg, bits);
        dst = mrm_rv(e, &m, bits);
        if (cnt) {
            u32 mask = (bits == 32) ? 0xFFFFFFFFu : ((1u << bits) - 1u);
            r = ((dst >> cnt) | (src << (bits - cnt))) & mask;
            setf(e, F_CF, ((dst >> (cnt - 1)) & 1u) != 0);
            if (bits == 32) set_szp32(e, r);
            else if (bits == 16) set_szp16(e, (u16)r);
            else set_szp8(e, (u8)r);
            mrm_wv(e, &m, r, bits);
        }
        return 0;
    }
    case 0xAF: { /* IMUL r, r/m (two operand form) */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (width == 32) {
            s64 p = (s64)(s32)r32(e, m.reg) * (s64)(s32)mrm_r32(e, &m);
            w32(e, m.reg, (u32)p);
            setf(e, F_CF, p != (s64)(s32)p);
            setf(e, F_OF, getf(e, F_CF));
        } else {
            s32 p = (s32)(s16)r16(e, m.reg) * (s32)(s16)mrm_r16(e, &m);
            w16(e, m.reg, (u16)p);
            setf(e, F_CF, p != (s32)(s16)p);
            setf(e, F_OF, getf(e, F_CF));
        }
        return 0;
    }
    case 0xB6: case 0xB7: { /* MOVZX */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (op2 == 0xB6) wv(e, m.reg, (u32)mrm_r8(e, &m), width);
        else wv(e, m.reg, (u32)mrm_r16(e, &m), width);
        return 0;
    }
    case 0xBE: case 0xBF: { /* MOVSX */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (op2 == 0xBE) wv(e, m.reg, (u32)(s32)(s8)mrm_r8(e, &m), width);
        else wv(e, m.reg, (u32)(s32)(s16)mrm_r16(e, &m), width);
        return 0;
    }
    case 0xB2: case 0xB4: case 0xB5: { /* LSS / LFS / LGS (386) */
        MRM m;
        u32 off2;
        u16 sel;
        decode_mrm(e, &m, seg_ov);
        off2 = rd_mem(e, mrm_seg(e, &m), m.ea, width);
        sel = (u16)rd_mem(e, mrm_seg(e, &m), m.ea + ((u32)width / 8), 16);
        if (op2 == 0xB2) set_seg_reg(e, SEG_SS, sel);
        else if (op2 == 0xB4) set_seg_reg(e, SEG_FS, sel);
        else set_seg_reg(e, SEG_GS, sel);
        wv(e, m.reg, off2, width);
        return 0;
    }
    case 0xBC: case 0xBD: { /* BSF / BSR (386) */
        MRM m;
        u32 src;
        int k;
        decode_mrm(e, &m, seg_ov);
        src = mrm_rv(e, &m, width);
        if (src == 0) {
            setf(e, F_ZF, 1);          /* destination undefined: leave it alone */
        } else {
            u32 r = 0;
            if (op2 == 0xBC) {
                for (k = 0; k < width; k++) if ((src >> k) & 1u) { r = (u32)k; break; }
            } else {
                for (k = width - 1; k >= 0; k--) if ((src >> k) & 1u) { r = (u32)k; break; }
            }
            wv(e, m.reg, r, width);
            setf(e, F_ZF, 0);
        }
        return 0;
    }
    case 0xB0: case 0xB1: { /* CMPXCHG r/m, reg (486) */
        MRM m;
        u32 dst, src, acc;
        decode_mrm(e, &m, seg_ov);
        dst = mrm_rv(e, &m, width);
        src = rv(e, m.reg, width);
        acc = rv(e, 0, width);                 /* AL / AX / EAX */
        if (dst == acc) {
            setf(e, F_ZF, 1);
            mrm_wv(e, &m, src, width);
        } else {
            setf(e, F_ZF, 0);
            wv(e, 0, dst, width);
        }
        return 0;
    }
    case 0xC0: case 0xC1: { /* XADD r/m, reg (486) */
        MRM m;
        u32 dst, src, sum, mask, sign;
        decode_mrm(e, &m, seg_ov);
        dst = mrm_rv(e, &m, width);
        src = rv(e, m.reg, width);
        mask = (width == 32) ? 0xFFFFFFFFu : (width == 16 ? 0xFFFFu : 0xFFu);
        sign = (width == 32) ? 0x80000000u : (width == 16 ? 0x8000u : 0x80u);
        sum = (dst + src) & mask;
        mrm_wv(e, &m, sum, width);
        wv(e, m.reg, dst, width);
        setf(e, F_CF, (dst + src) > mask);
        setf(e, F_OF, (((dst ^ sum) & (src ^ sum) & sign) != 0));
        setf(e, F_AF, (((dst ^ src ^ sum) & 0x10u) != 0));
        if (width == 32) set_szp32(e, sum);
        else if (width == 16) set_szp16(e, (u16)sum);
        else set_szp8(e, (u8)sum);
        return 0;
    }
    case 0xC7: { /* group 9: CMPXCHG8B m64 (486) */
        MRM m;
        u32 lo, hi;
        decode_mrm(e, &m, seg_ov);
        if (m.reg != 1 || m.is_reg) {          /* other slots are no-ops here */
            if (!m.is_reg && m.reg == 6) {     /* RDRAND/RDSEED: report "no" */
                setf(e, F_CF, 1);
            }
            return 0;
        }
        lo = rd_mem(e, mrm_seg(e, &m), m.ea, 32);
        hi = rd_mem(e, mrm_seg(e, &m), m.ea + 4u, 32);
        if (lo == e->eax && hi == e->edx) {
            wr_mem(e, mrm_seg(e, &m), m.ea, e->ebx, 32);
            wr_mem(e, mrm_seg(e, &m), m.ea + 4u, e->ecx, 32);
            setf(e, F_ZF, 1);
        } else {
            e->eax = lo;
            e->edx = hi;
            setf(e, F_ZF, 0);
        }
        return 0;
    }
    case 0xC8: case 0xC9: case 0xCA: case 0xCB:
    case 0xCC: case 0xCD: case 0xCE: case 0xCF: { /* BSWAP r32 (486) */
        u32 v = r32(e, op2 & 7);
        w32(e, op2 & 7, ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
                        ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24));
        return 0;
    }
    case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x1C: case 0x1D: case 0x1E: case 0x1F: { /* multi-byte NOP hints */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        (void)m;
        return 0;
    }
    case 0x0D: { /* PREFETCHW */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        return 0;
    }
    case 0xAE: { /* group 15: fences / clflush - no-op */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        return 0;
    }
    case 0x02: case 0x03: { /* LAR / LSL (286)
                  * LAR returns the access rights (access byte + byte 6's high
                  * nibble) and LSL the *effective* limit of the selector's
                  * descriptor, both with ZF=1.  ZF=0 means "this selector has
                  * no usable descriptor", which is the only answer the old
                  * stub ever gave. */
        MRM m;
        u32 base, limit;
        u16 attr;
        decode_mrm(e, &m, seg_ov);
        if (desc_for_sel(e, (u16)mrm_r16(e, &m), &base, &limit, &attr)) {
            u32 v = (op2 == 0x02)
                    ? ((u32)(attr & 0xFFu) | (((u32)(attr >> 8) & 0xF0u) << 8))
                    : limit;
            wv(e, m.reg, v, width);
            setf(e, F_ZF, 1);
        } else {
            setf(e, F_ZF, 0);
        }
        return 0;
    }
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: { /* CMOVcc */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (cond_true(e, (int)(op2 & 0x0F))) wv(e, m.reg, mrm_rv(e, &m, width), width);
        return 0;
    }
    case 0x05: case 0x07: case 0x30: case 0x32: case 0x33: case 0x34: case 0x35:
        return 0;   /* SYSCALL/SYSRET/WRMSR/RDMSR/SYSENTER/SYSEXIT: ignored */
    default:
        emu_unsupported_ops++;
        if (!emu_unsupported_quiet) {
            plat_puts("UEFI-DOS: unsupported 386 opcode 0F ");
            char hex[3];
            hex[0] = "0123456789ABCDEF"[op2 >> 4];
            hex[1] = "0123456789ABCDEF"[op2 & 15];
            hex[2] = 0;
            plat_puts(hex);
            plat_putc('\n');
        }
        e->halted = 1;
        e->exit_code = 0xFF;
        emu_halt_note(e, "unsupported 386 opcode");
        return 0;
    }
}

/* ------------------------------------------------------------------ */
/* protected-mode interrupt delivery (386)                             */
/* ------------------------------------------------------------------ */
/* The UEFI-DOS services are reachable from protected mode through IDT gates
 * that point at our per-vector trampoline (TRAMP_SEG:TRAMP_SLOT(n)); those
 * gates are written into whatever IDT the program loads. */
static void dos_service_call(Emu *e, int intn)
{
    video_flush(e);
    if (intn == 0x21) int21_handler(e);
    else if (intn == 0x10) int10_handler(e);
    else if (intn == 0x16) int16_handler(e);
    else if (intn == 0x13) int13_handler(e);
    else if (intn == 0x15) int15_handler(e);
    else if (intn == 0x11) e->ax = (u16)emu_rw(e, 0x40, 0x10);  /* equipment word */
    else if (intn == 0x12) e->ax = (u16)emu_rw(e, 0x40, 0x13);  /* KB of memory */
    else if (intn == 0x1A) int1a_handler(e);
    else if (intn == 0x2F) int2f_handler(e);
    else if (intn == 0x31) int31_handler(e);
    else if (intn == 0x33) int33_handler(e);
    else if (intn == 0x60) int60_handler(e);
    else if (intn == 0x7F) int7f_handler(e);
    else if (intn == 0xE0) int_e0_handler(e);
            else if (intn == 0xE1) int_e1_handler(e);
    else if (intn == 0x20 || intn == 0x27) {
        e->halted = 1; e->exit_code = 0;
        emu_halt_note(e, intn == 0x20 ? "INT 20h terminate" : "INT 27h terminate");
    }
    else { e->halted = 1; e->exit_code = 0; }
}

static u8 idt_gate_type32(u8 type_attr)
{
    return (u8)((type_attr & 0x08) ? 1 : 0);   /* 0xE/0xF = 32-bit gate */
}

/* Install our service gates into the program's IDT (called after LIDT). */
void pm_patch_idt(Emu *e)
{
    static const int serviced[] = { 0x10, 0x13, 0x16, 0x1A, 0x20, 0x21, 0x27, 0x2F, 0x31, 0xE0, 0xE1 };
    unsigned i;
    if (!e->idt_base || e->idt_limit < 8) return;
    for (i = 0; i < sizeof(serviced) / sizeof(serviced[0]); i++) {
        int v = serviced[i];
        u32 addr = e->idt_base + (u32)v * 8u;
        u16 off = TRAMP_SLOT(v);
        int is32 = (e->seg[SEG_CS].valid && (e->seg[SEG_CS].attr & 0x4000)) ? 1 : 0;
        if (addr + 8u > e->idt_base + (u32)e->idt_limit) continue;
        e->mem[(addr + 0) & MEM_MASK] = (u8)(off & 0xFF);
        e->mem[(addr + 1) & MEM_MASK] = (u8)(off >> 8);
        e->mem[(addr + 2) & MEM_MASK] = (u8)(TRAMP_SEG & 0xFF);
        e->mem[(addr + 3) & MEM_MASK] = (u8)(TRAMP_SEG >> 8);
        e->mem[(addr + 4) & MEM_MASK] = 0;
        e->mem[(addr + 5) & MEM_MASK] = (u8)(is32 ? 0x8E : 0x86);
        e->mem[(addr + 6) & MEM_MASK] = 0;
        e->mem[(addr + 7) & MEM_MASK] = 0;
    }
}

static void do_int_prot(Emu *e, int vec)
{
    u32 gaddr = e->idt_base + (u32)vec * 8u;
    u8 g[8];
    int k, is32;
    u16 off_low, sel, type_attr;
    u32 off_high, off;

    for (k = 0; k < 8; k++) g[k] = e->mem[(gaddr + (u32)k) & MEM_MASK];
    off_low = (u16)(g[0] | ((u16)g[1] << 8));
    sel = (u16)(g[2] | ((u16)g[3] << 8));
    type_attr = g[5];
    off_high = (u32)(g[6] | ((u32)g[7] << 8));
    off = (u32)off_low | (off_high << 16);

    if (sel == TRAMP_SEG && off == TRAMP_SLOT(vec)) {
        dos_service_call(e, vec);
        return;
    }
    if (!(type_attr & 0x80)) {
        {
            static const char hx[] = "0123456789ABCDEF";
            plat_puts("UEFI-DOS: PM int ");
            plat_putc(hx[(vec >> 4) & 15]);
            plat_putc(hx[vec & 15]);
            plat_puts(" idt_base=");
            plat_putc(hx[(e->idt_base >> 28) & 15]);
            plat_putc(hx[(e->idt_base >> 24) & 15]);
            plat_putc(hx[(e->idt_base >> 20) & 15]);
            plat_putc(hx[(e->idt_base >> 16) & 15]);
            plat_puts(" gate_sel=");
            plat_putc(hx[(sel >> 12) & 15]);
            plat_putc(hx[(sel >> 8) & 15]);
            plat_putc(hx[(sel >> 4) & 15]);
            plat_putc(hx[sel & 15]);
            plat_puts(" type=");
            plat_putc(hx[(type_attr >> 4) & 15]);
            plat_putc(hx[type_attr & 15]);
            plat_puts("\n");
        }
        plat_puts("UEFI-DOS: protected-mode interrupt ");
        plat_putc((char)(vec < 10 ? '0' + vec : '?'));
        plat_puts(" with no IDT gate\n");
        e->halted = 1;
        e->exit_code = 0xFF;
        emu_halt_note(e, "protected-mode interrupt without an IDT gate");
        return;
    }
    is32 = idt_gate_type32(type_attr);
    pushv(e, e->eflags, is32 ? 32 : 16);
    pushv(e, e->cs, is32 ? 32 : 16);
    pushv(e, e->eip, is32 ? 32 : 16);
    if ((type_attr & 0x0F) == 0x0E || (type_attr & 0x0F) == 0x06) setf(e, F_IF, 0);
    set_cs_ip(e, sel, off);
}

/* ------------------------------------------------------------------ */
/* one instruction                                                     */
/* ------------------------------------------------------------------ */
static int step_8086(Emu *e)
{
    int seg_ov = -1;
    int rep = 0, rep_ne = 0;
    int prefix_done = 0;
    int i;
    u8 op = 0;
    u8 intn = 0;
    /* address of the INT instruction being executed, so do_int can tell "the
     * program far-called the vector we handed out" (executing the INT inside
     * our own trampoline cell) from "the program issued an INT of its own" */
    int int_site_ok = 0;
    u16 int_site_cs = 0;
    u16 int_site_ip = 0;

    e->op32 = 0;
    e->addr32 = 0;
    e->wrote_ss = 0;            /* set by set_seg_reg() when this instruction loads SS */
    while (!prefix_done) {
        op = fetch8(e);
        switch (op) {
        case 0x26: seg_ov = SEG_ES; break;
        case 0x2E: seg_ov = SEG_CS; break;
        case 0x36: seg_ov = SEG_SS; break;
        case 0x3E: seg_ov = SEG_DS; break;
        case 0x64: seg_ov = SEG_FS; break;
        case 0x65: seg_ov = SEG_GS; break;
        case 0xF2: rep = 1; rep_ne = 1; break;
        case 0xF3: rep = 1; break;
        case 0xF0: break;                       /* LOCK */
        case 0xF1: break;   /* ICEBP / debugger trap: no debugger attached */
        case 0x66: e->op32 = !e->op32; break;    /* operand-size */
        case 0x67: e->addr32 = !e->addr32; break;/* address-size */
        default: prefix_done = 1; break;
        }
    }

    switch (op) {
    /* --- ALU: 00..3B, register/memory forms --- */
    case 0x00: case 0x01: case 0x02: case 0x03:
    case 0x08: case 0x09: case 0x0A: case 0x0B:
    case 0x10: case 0x11: case 0x12: case 0x13:
    case 0x18: case 0x19: case 0x1A: case 0x1B:
    case 0x20: case 0x21: case 0x22: case 0x23:
    case 0x28: case 0x29: case 0x2A: case 0x2B:
    case 0x30: case 0x31: case 0x32: case 0x33:
    case 0x38: case 0x39: case 0x3A: case 0x3B: {
        int opgrp = op >> 3;
        int width = op_width(e, op & 1);
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (op & 2) {
            u32 a = rv(e, m.reg, width);
            wv(e, m.reg, aluv(e, opgrp, a, mrm_rv(e, &m, width), width), width);
        } else {
            u32 b = rv(e, m.reg, width);
            mrm_wv(e, &m, aluv(e, opgrp, mrm_rv(e, &m, width), b, width), width);
        }
        break;
    }
    /* --- ALU: accumulator, immediate --- */
    case 0x04: case 0x0C: case 0x14: case 0x1C:
    case 0x24: case 0x2C: case 0x34: {
        int opgrp = (op - 4) >> 3;
        u32 b = fetch_imm(e, 8);
        wv(e, 0, aluv(e, opgrp, rv(e, 0, 8), b, 8), 8);
        break;
    }
    case 0x3C: { u32 b = fetch_imm(e, 8); aluv(e, 7, rv(e, 0, 8), b, 8); break; }
    case 0x05: case 0x0D: case 0x15: case 0x1D:
    case 0x25: case 0x2D: case 0x35: case 0x3D: {
        int opgrp = (op - 5) >> 3;
        int width = (op_is32(e) ? 32 : 16);
        u32 b = fetch_imm(e, width);
        u32 r = aluv(e, opgrp, rv(e, 0, width), b, width);
        if (op != 0x3D) wv(e, 0, r, width);
        break;
    }
    /* --- Jcc rel8 --- */
    case 0x70: case 0x71: case 0x72: case 0x73:
    case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B:
    case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        s8 rel = (s8)fetch8(e);
        if (cond_true(e, op & 0x0F)) jmp_rel(e, rel);
        break;
    }
    case 0x8F: { MRM m; decode_mrm(e, &m, seg_ov); if (m.reg == 0) mrm_wv(e, &m, popv(e, (op_is32(e) ? 32 : 16)), (op_is32(e) ? 32 : 16)); break; }
    case 0x9A: { /* far CALL */
        int width = (op_is32(e) ? 32 : 16);
        u32 off = fetch_imm(e, width);
        u16 sel = fetch16(e);
        pushv(e, e->cs, width);
        pushv(e, e->eip, width);
        set_cs_ip(e, sel, off);
        break;
    }
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int width = op_width(e, op != 0x80 && op != 0x82);
        MRM m;
        u32 imm;
        decode_mrm(e, &m, seg_ov);
        if (op == 0x83) imm = (u32)(s32)(s8)fetch8(e);
        else imm = fetch_imm(e, width);
        mrm_wv(e, &m, aluv(e, m.reg, mrm_rv(e, &m, width), imm, width), width);
        break;
    }
    case 0xA8: { u32 b = fetch_imm(e, 8); aluv(e, 4, rv(e, 0, 8), b, 8); break; }
    case 0xA9: { int width = (op_is32(e) ? 32 : 16); u32 b = fetch_imm(e, width); aluv(e, 4, rv(e, 0, width), b, width); break; }

    /* --- INC/DEC reg --- */
    case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x47: {
        int width = (op_is32(e) ? 32 : 16);
        int r = op & 7;
        wv(e, r, incv(e, rv(e, r, width), width), width);
        break;
    }
    case 0x48: case 0x49: case 0x4A: case 0x4B:
    case 0x4C: case 0x4D: case 0x4E: case 0x4F: {
        int width = (op_is32(e) ? 32 : 16);
        int r = op & 7;
        wv(e, r, decv(e, rv(e, r, width), width), width);
        break;
    }

    /* --- PUSH/POP reg --- */
    case 0x50: case 0x51: case 0x52: case 0x53:
    case 0x55: case 0x56: case 0x57: {
        int width = (op_is32(e) ? 32 : 16);
        pushv(e, rv(e, op & 7, width), width);
        break;
    }
    case 0x54: { /* PUSH SP: the 8086 pushes the value SP had *before* the
                  * decrement, every 186 and later pushes the decremented
                  * value.  This is the canonical 8086/186 discriminator
                  * (push sp / pop ax / cmp ax,sp) that DOS 3.x+ uses. */
        if (op_is32(e)) push32(e, (e->esp - 4u) & sp_mask(e));
        else push16(e, (u16)((e->esp - 2u) & sp_mask(e)));
        break;
    }
    case 0x58: case 0x59: case 0x5A: case 0x5B:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
        int width = (op_is32(e) ? 32 : 16);
        wv(e, op & 7, popv(e, width), width);
        break;
    }
    case 0x06: pushv(e, e->es, (op_is32(e) ? 32 : 16)); break;
    case 0x0E: pushv(e, e->cs, (op_is32(e) ? 32 : 16)); break;
    case 0x16: pushv(e, e->ss, (op_is32(e) ? 32 : 16)); break;
    case 0x1E: pushv(e, e->ds, (op_is32(e) ? 32 : 16)); break;
    case 0x07: set_seg_reg(e, SEG_ES, (u16)popv(e, (op_is32(e) ? 32 : 16))); break;
    case 0x17: set_seg_reg(e, SEG_SS, (u16)popv(e, (op_is32(e) ? 32 : 16))); break;
    case 0x1F: set_seg_reg(e, SEG_DS, (u16)popv(e, (op_is32(e) ? 32 : 16))); break;
    case 0x60: { /* PUSHA / PUSHAD */
        if (op_is32(e)) {
            u32 oldesp = e->esp;
            push32(e, e->eax); push32(e, e->ecx); push32(e, e->edx); push32(e, e->ebx);
            push32(e, oldesp); push32(e, e->ebp); push32(e, e->esi); push32(e, e->edi);
        } else {
            u16 oldsp = e->sp;
            push16(e, e->ax); push16(e, e->cx); push16(e, e->dx); push16(e, e->bx);
            push16(e, oldsp); push16(e, e->bp); push16(e, e->si); push16(e, e->di);
        }
        break;
    }
    case 0x61: { /* POPA / POPAD */
        if (op_is32(e)) {
            e->edi = pop32(e); e->esi = pop32(e); e->ebp = pop32(e);
            pop32(e);
            e->ebx = pop32(e); e->edx = pop32(e); e->ecx = pop32(e); e->eax = pop32(e);
        } else {
            e->di = pop16(e); e->si = pop16(e); e->bp = pop16(e);
            pop16(e);
            e->bx = pop16(e); e->dx = pop16(e); e->cx = pop16(e); e->ax = pop16(e);
        }
        break;
    }
    case 0x68: { int width = (op_is32(e) ? 32 : 16); pushv(e, fetch_imm(e, width), width); break; }
    case 0x6A: { int width = (op_is32(e) ? 32 : 16); pushv(e, (u32)(s32)(s8)fetch8(e), width); break; }
    case 0x62: { /* BOUND r16, m16&16 (186): INT 5 when the index is outside
                  * the pair of signed limits held in memory.  The emulator used
                  * to decode this and do nothing, so a program that relies on
                  * the trap (a bounds-checking compiler switch, or a language
                  * runtime that uses it as an assertion) silently continued
                  * with a corrupt index. */
        MRM m;
        int width = (op_is32(e) ? 32 : 16);
        u16 site = (u16)(e->ip - 1);          /* opcode byte: the INT 5 return IP */
        decode_mrm(e, &m, seg_ov);
        if (!m.is_reg) {
            u16 sg = mrm_seg(e, &m);
            s32 v = (width == 32) ? (s32)rv(e, m.reg, 32) : (s32)(s16)rv(e, m.reg, 16);
            s32 lo = (width == 32) ? (s32)rd_mem(e, sg, m.ea, 32)
                                   : (s32)(s16)(u16)rd_mem(e, sg, m.ea, 16);
            s32 hi = (width == 32) ? (s32)rd_mem(e, sg, m.ea + 4u, 32)
                                   : (s32)(s16)(u16)rd_mem(e, sg, m.ea + 2u, 16);
            if (v < lo || v > hi) {
                intn = 5;
                int_site_ok = 1;
                int_site_cs = e->cs;
                int_site_ip = site;
                goto do_int;
            }
        }
        break;
    }
    case 0x63: { /* ARPL r/m16, r16 (only meaningful in protected mode) */
        int width = op_is32(e) ? 32 : 16;
        MRM m;
        decode_mrm(e, &m, seg_ov);
        u32 dst = mrm_rv(e, &m, width), src = rv(e, m.reg, width);
        if ((dst & 3u) < (src & 3u)) {
            mrm_wv(e, &m, (dst & ~3u) | (src & 3u), width);
            setf(e, F_ZF, 1);
        } else {
            setf(e, F_ZF, 0);
        }
        break;
    }
    case 0x69: case 0x6B: { /* IMUL r16/32, r/m, imm16/imm8 */
        int width = op_is32(e) ? 32 : 16;
        MRM m;
        u32 imm;
        decode_mrm(e, &m, seg_ov);
        imm = (op == 0x69) ? fetch_imm(e, width) : (u32)(s32)(s8)fetch8(e);
        if (width == 32) {
            s64 p = (s64)(s32)mrm_rv(e, &m, width) * (s64)(s32)imm;
            wv(e, m.reg, (u32)p, width);
            setf(e, F_CF, p != (s64)(s32)p);
            setf(e, F_OF, getf(e, F_CF));
        } else {
            s32 p = (s32)(s16)mrm_rv(e, &m, width) * (s32)(s16)imm;
            wv(e, m.reg, (u32)p, width);
            setf(e, F_CF, p != (s32)(s16)p);
            setf(e, F_OF, getf(e, F_CF));
        }
        break;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F: { /* INSB/W and OUTSB/W */
        int ins = (op == 0x6C || op == 0x6D);
        int width = (op & 1) ? (op_is32(e) ? 32 : 16) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        u16 srsel = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        u16 port = (u16)e->dx;
        if (rep && cnt == 0) break;
        while (cnt--) {
            if (ins) {
                wr_mem(e, e->es, str_di(e), (u32)emu_in_port(e, port), width);
                str_adv_di(e, sz, back);
            } else {
                emu_out_port(e, port, (u16)rd_mem(e, srsel, str_si(e), width));
                str_adv_si(e, sz, back);
            }
            if (rep) str_cnt_dec(e);
        }
        break;
    }
    case 0x9C: pushv(e, e->eflags, (op_is32(e) ? 32 : 16)); break;
    case 0x9D: {
        /* A 386/486 in real mode keeps IOPL (bits 12-13) and NT (bit 14)
           writable through POPF, and only bit 15 is reserved.  An 8086/286
           drops all four.  DOS/16M (the DOOM 0.99 loader) tells the two
           apart by writing FLAGS=0F000h and reading it back, so emulate the
           386 mask.  PUSHF already returns the stored bits. */
        if (op_is32(e)) e->eflags = (pop32(e) & 0x00FDDFFFu) | EFLAGS_FIXED;
        else e->flags = (u16)(((pop16(e) & 0x7FD5) | 0x0002));
        break;
    }

    /* --- MOV --- */
    case 0x88: case 0x89: {
        int width = op_width(e, op & 1);
        MRM m;
        decode_mrm(e, &m, seg_ov);
        mrm_wv(e, &m, rv(e, m.reg, width), width);
        break;
    }
    case 0x8A: case 0x8B: {
        int width = op_width(e, op & 1);
        MRM m;
        decode_mrm(e, &m, seg_ov);
        wv(e, m.reg, mrm_rv(e, &m, width), width);
        break;
    }
    case 0x8C: { /* MOV r/m16, Sreg */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.reg <= 5) mrm_w16(e, &m, seg_reg(e, m.reg));
        break;
    }
    case 0x8E: { /* MOV Sreg, r/m16 */
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.reg <= 5) set_seg_reg(e, m.reg, mrm_r16(e, &m));
        break;
    }
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int width = op_width(e, op & 1);
        u16 s = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        u32 off = ad_is32(e) ? fetch32(e) : (u32)fetch16(e);
        if (op == 0xA0 || op == 0xA1) wv(e, 0, rd_mem(e, s, off, width), width);
        else wr_mem(e, s, off, rv(e, 0, width), width);
        break;
    }
    case 0xB0: case 0xB1: case 0xB2: case 0xB3:
    case 0xB4: case 0xB5: case 0xB6: case 0xB7: {
        w8(e, op & 7, fetch8(e));
        break;
    }
    case 0xB8: case 0xB9: case 0xBA: case 0xBB:
    case 0xBC: case 0xBD: case 0xBE: case 0xBF: {
        int width = (op_is32(e) ? 32 : 16);
        wv(e, op & 7, fetch_imm(e, width), width);
        break;
    }
    case 0xC6: case 0xC7: {
        int width = op_width(e, op & 1);
        MRM m;
        u32 v;
        decode_mrm(e, &m, seg_ov);
        v = fetch_imm(e, width);
        mrm_wv(e, &m, v, width);
        break;
    }
    case 0x8D: { /* LEA */
        MRM m;
        int width = (op_is32(e) ? 32 : 16);
        decode_mrm(e, &m, seg_ov);
        wv(e, m.reg, m.ea, width);
        break;
    }
    case 0xC4: case 0xC5: { /* LES / LDS */
        MRM m;
        int width = (op_is32(e) ? 32 : 16);
        u32 off2;
        u16 sel;
        decode_mrm(e, &m, seg_ov);
        off2 = rd_mem(e, mrm_seg(e, &m), m.ea, width);
        sel = (u16)rd_mem(e, mrm_seg(e, &m), m.ea + ((u32)width / 8), 16);
        if (op == 0xC4) set_seg_reg(e, SEG_ES, sel);
        else set_seg_reg(e, SEG_DS, sel);
        wv(e, m.reg, off2, width);
        break;
    }
    case 0x84: case 0x85: {
        int width = op_width(e, op & 1);
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (width == 8) logic8(e, (u8)mrm_r8(e, &m), r8(e, m.reg), 0);
        else if (width == 32) logic32(e, mrm_r32(e, &m), r32(e, m.reg), 0);
        else logic16(e, mrm_r16(e, &m), r16(e, m.reg), 0);
        break;
    }
    case 0x86: case 0x87: {
        int width = op_width(e, op & 1);
        MRM m;
        u32 a, b;
        decode_mrm(e, &m, seg_ov);
        a = mrm_rv(e, &m, width);
        b = rv(e, m.reg, width);
        mrm_wv(e, &m, b, width);
        wv(e, m.reg, a, width);
        break;
    }
    case 0x90: case 0x91: case 0x92: case 0x93:
    case 0x94: case 0x95: case 0x96: case 0x97: {
        int width = (op_is32(e) ? 32 : 16);
        int r = op & 7;
        u32 t = rv(e, 0, width);
        wv(e, 0, rv(e, r, width), width);
        wv(e, r, t, width);
        break;
    }
    /* --- string instructions --- */
    case 0xA4: case 0xA5: { /* MOVS */
        int width = (op & 1) ? ((op_is32(e) ? 32 : 16)) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        u16 srsel = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        if (rep && cnt == 0) break;
        while (cnt--) {
            wr_mem(e, e->es, str_di(e), rd_mem(e, srsel, str_si(e), width), width);
            str_adv_si(e, sz, back);
            str_adv_di(e, sz, back);
            if (rep) str_cnt_dec(e);
        }
        break;
    }
    case 0xAA: case 0xAB: { /* STOS */
        int width = (op & 1) ? ((op_is32(e) ? 32 : 16)) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        if (rep && cnt == 0) break;
        while (cnt--) {
            wr_mem(e, e->es, str_di(e), rv(e, 0, width), width);
            str_adv_di(e, sz, back);
            if (rep) str_cnt_dec(e);
        }
        break;
    }
    case 0xAC: case 0xAD: { /* LODS */
        int width = (op & 1) ? ((op_is32(e) ? 32 : 16)) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        u16 srsel = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        if (rep && cnt == 0) break;
        while (cnt--) {
            wv(e, 0, rd_mem(e, srsel, str_si(e), width), width);
            str_adv_si(e, sz, back);
            if (rep) str_cnt_dec(e);
        }
        break;
    }
    case 0xA6: case 0xA7: { /* CMPS */
        int width = (op & 1) ? ((op_is32(e) ? 32 : 16)) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        u16 srsel = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        if (rep && cnt == 0) break;
        while (cnt--) {
            aluv(e, 7, rd_mem(e, srsel, str_si(e), width),
                 rd_mem(e, e->es, str_di(e), width), width);
            str_adv_si(e, sz, back);
            str_adv_di(e, sz, back);
            if (rep) {
                str_cnt_dec(e);
                /* REPE/REPZ (F3) repeats while equal, REPNE (F2) while
                 * different.  Getting this backwards makes every
                 * `repne scasb` strlen stop on the first character. */
                if (rep_ne ? getf(e, F_ZF) : !getf(e, F_ZF)) break;
            }
        }
        break;
    }
    case 0xAE: case 0xAF: { /* SCAS */
        int width = (op & 1) ? ((op_is32(e) ? 32 : 16)) : 8;
        u32 sz = (u32)width / 8;
        int back = getf(e, F_DF) ? 1 : 0;
        u32 cnt = rep ? str_cnt(e) : 1;
        if (rep && cnt == 0) break;
        while (cnt--) {
            aluv(e, 7, rv(e, 0, width), rd_mem(e, e->es, str_di(e), width), width);
            str_adv_di(e, sz, back);
            if (rep) {
                str_cnt_dec(e);
                /* REPE/REPZ repeats while equal, REPNE while different. */
                if (rep_ne ? getf(e, F_ZF) : !getf(e, F_ZF)) break;
            }
        }
        break;
    }
    /* SAHF copies AH into the flags, LAHF copies the flags into AH.  These two
     * used to be the other way round, which silently destroyed every flag
     * register a program tested after a LAHF (Turbo Link 3.01 does
     * `call get_char; lahf; je ...` and gave up parsing its own command line).
     * Only the low byte is exchanged, bits 1/3/5 read as 1/0/0 (mask 0xD5). */
    case 0x9E: { u8 ah = r8(e, 4); e->flags = (u16)((e->flags & 0xFF00) | (ah & 0x00D5u) | 0x02u); break; } /* SAHF */
    case 0x9F: w8(e, 4, (u8)((e->flags & 0x00D5u) | 0x02u)); break;                                     /* LAHF */
    case 0xF5: setf(e, F_CF, !getf(e, F_CF)); break;
    case 0xF8: setf(e, F_CF, 0); break;
    case 0xF9: setf(e, F_CF, 1); break;
    case 0xFA: setf(e, F_IF, 0); break;
    case 0xFB: setf(e, F_IF, 1); break;
    case 0xFC: setf(e, F_DF, 0); break;
    case 0xFD: setf(e, F_DF, 1); break;
    case 0x98: /* CBW / CWDE */
        if (op_is32(e)) e->eax = (u32)(s32)(s16)e->ax;
        else e->ax = (u16)(s8)(u8)e->ax;
        break;
    case 0x99: /* CWD / CDQ */
        if (op_is32(e)) e->edx = (e->eax & 0x80000000u) ? 0xFFFFFFFFu : 0u;
        else e->dx = (u16)((e->ax & 0x8000) ? 0xFFFF : 0);
        break;
    case 0xD7: { /* XLAT */
        u16 s = seg_ov >= 0 ? seg_reg(e, seg_ov) : e->ds;
        u32 base = ad_is32(e) ? e->ebx : (u32)(u16)e->ebx;
        w8(e, 0, emu_rb32(e, s, base + (u32)r8(e, 0)));
        break;
    }
    case 0x27: { /* DAA */
        u8 al = r8(e, 0);
        u16 ax = e->ax;
        if ((al & 0x0F) > 9 || getf(e, F_AF)) { ax = (u16)(ax + 0x06); setf(e, F_AF, 1); }
        if (al > 0x99 || getf(e, F_CF)) { ax = (u16)(ax + 0x60); setf(e, F_CF, 1); }
        e->ax = ax;
        set_szp8(e, (u8)ax);
        break;
    }
    case 0x2F: { /* DAS */
        u8 al = r8(e, 0);
        u16 ax = e->ax;
        if ((al & 0x0F) > 9 || getf(e, F_AF)) { ax = (u16)(ax - 0x06); setf(e, F_AF, 1); }
        if (al > 0x99 || getf(e, F_CF)) { ax = (u16)(ax - 0x60); setf(e, F_CF, 1); }
        e->ax = ax;
        set_szp8(e, (u8)ax);
        break;
    }
    case 0x37: { /* AAA */
        if ((r8(e, 0) & 0x0F) > 9 || getf(e, F_AF)) {
            e->ax = (u16)(e->ax + 0x106);
            setf(e, F_AF, 1); setf(e, F_CF, 1);
        } else { setf(e, F_AF, 0); setf(e, F_CF, 0); }
        w8(e, 0, (u8)(r8(e, 0) & 0x0F));
        break;
    }
    case 0x3F: { /* AAS */
        if ((r8(e, 0) & 0x0F) > 9 || getf(e, F_AF)) {
            e->ax = (u16)(e->ax - 0x106);
            setf(e, F_AF, 1); setf(e, F_CF, 1);
        } else { setf(e, F_AF, 0); setf(e, F_CF, 0); }
        w8(e, 0, (u8)(r8(e, 0) & 0x0F));
        break;
    }
    case 0xD4: { /* AAM */
        u8 base = fetch8(e);
        u8 al = r8(e, 0);
        if (base == 0) { trap_div(e); break; }
        e->ax = (u16)(((u16)(al / base) << 8) | (al % base));
        set_szp8(e, r8(e, 0));
        break;
    }
    case 0xD5: { /* AAD */
        u8 base = fetch8(e);
        e->ax = (u16)((u16)((u16)r8(e, 0) + (u16)((u16)(e->ax >> 8) * base)) & 0xFF);
        set_szp8(e, r8(e, 0));
        break;
    }
    case 0xD6: { /* SALC (undocumented 8086): AL = 0FFh if CF else 0 */
        w8(e, 0, getf(e, F_CF) ? 0xFF : 0x00);
        break;
    }
    case 0xD0: case 0xD1: case 0xD2: case 0xD3: case 0xC0: case 0xC1: {
        int width = op_width(e, op & 1);
        MRM m;
        unsigned cnt;
        u32 v, r;
        decode_mrm(e, &m, seg_ov);
        if (op == 0xC0 || op == 0xC1) cnt = fetch8(e);        /* 186: imm8 count */
        else if (op == 0xD0 || op == 0xD1) cnt = 1;
        else cnt = (unsigned)r8(e, 1);                        /* CL */
        /* A count of zero leaves every flag alone, and the 186 and later
         * take the count modulo 32 (the 8086 shifts by the full CL, which is
         * why `shl ax,cl` with cl=20h used to walk 32 single-bit steps and
         * leave a CF the hardware would not have set). */
        cnt &= 0x1Fu;
        v = mrm_rv(e, &m, width);
        r = do_shift(e, m.reg, v, cnt, width);
        mrm_wv(e, &m, r, width);
        if (cnt != 0) {
            if (width == 8) set_szp8(e, (u8)r);
            else if (width == 32) set_szp32(e, r);
            else set_szp16(e, (u16)r);
        }
        break;
    }
    case 0xF6: case 0xF7: {
        int width = op_width(e, op & 1);
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (width == 8) {
            u8 v = (u8)mrm_r8(e, &m);
            switch (m.reg) {
            case 0: case 1: { u8 imm = fetch8(e); logic8(e, v, imm, 0); break; }
            case 2: mrm_w8(e, &m, (u8)~v); break;
            case 3: { u8 r = (u8)(0 - v); setf(e, F_CF, v != 0); set_szp8(e, r); mrm_w8(e, &m, r); break; }
            case 4: { u16 p = (u16)((u16)r8(e, 0) * (u16)v); e->ax = p; setf(e, F_CF, (p >> 8) != 0); setf(e, F_OF, (p >> 8) != 0); break; }
            case 5: { s16 p = (s16)((s16)(s8)r8(e, 0) * (s16)(s8)v); e->ax = (u16)(u8)p; { int trunc = ((p & 0xFF00) == 0 || (p & 0xFF00) == 0xFF00); setf(e, F_CF, !trunc); setf(e, F_OF, !trunc); } break; }
            case 6: { if (!v) { trap_div(e); break; } { u16 n = e->ax; u16 q = (u16)(n / v), rr = (u16)(n % v); if (q > 0xFF) { trap_div(e); break; } e->ax = (u16)((rr << 8) | q); } break; }
            default: { s8 d = (s8)v; if (!d) { trap_div(e); break; } { s32 n = (s16)e->ax; s32 q = n / d, rr = n % d; if (q > 127 || q < -128) { trap_div(e); break; } e->ax = (u16)(((u8)rr << 8) | (u8)q); } break; }
            }
        } else if (width == 16) {
            u16 v = mrm_r16(e, &m);
            switch (m.reg) {
            case 0: case 1: { u16 imm = fetch16(e); logic16(e, v, imm, 0); break; }
            case 2: mrm_w16(e, &m, (u16)~v); break;
            case 3: { u16 r = (u16)(0 - v); setf(e, F_CF, v != 0); set_szp16(e, r); mrm_w16(e, &m, r); break; }
            case 4: { u32 p = (u32)e->ax * v; e->ax = (u16)p; e->dx = (u16)(p >> 16); setf(e, F_CF, e->dx != 0); setf(e, F_OF, getf(e, F_CF)); break; }
            case 5: { s32 p = (s32)(s16)e->ax * (s32)(s16)v; e->ax = (u16)p; e->dx = (u16)((u32)p >> 16); { s32 hi = (s32)(p >> 16); int trunc = (hi == ((p & 0x8000) ? -1 : 0)); setf(e, F_CF, !trunc); setf(e, F_OF, !trunc); } break; }
            case 6: { if (!v) { trap_div(e); break; } { u32 n = ((u32)e->dx << 16) | e->ax; u32 q = n / v, rr = n % v; if (q > 0xFFFF) { trap_div(e); break; } e->ax = (u16)q; e->dx = (u16)rr; } break; }
            default: { s16 d = (s16)v; if (!d) { trap_div(e); break; } { s32 n = (s32)(((u32)e->dx << 16) | e->ax); s32 q = n / d, rr = n % d; if (q > 32767 || q < -32768) { trap_div(e); break; } e->ax = (u16)q; e->dx = (u16)rr; } break; }
            }
        } else {
            u32 v = mrm_r32(e, &m);
            switch (m.reg) {
            case 0: case 1: { u32 imm = fetch32(e); logic32(e, v, imm, 0); break; }
            case 2: mrm_w32(e, &m, ~v); break;
            case 3: { u32 r = 0u - v; setf(e, F_CF, v != 0); set_szp32(e, r); mrm_w32(e, &m, r); break; }
            case 4: { u64 p = (u64)e->eax * (u64)v; e->eax = (u32)p; e->edx = (u32)(p >> 32); setf(e, F_CF, e->edx != 0); setf(e, F_OF, getf(e, F_CF)); break; }
            case 5: { s64 p = (s64)(s32)e->eax * (s64)(s32)v; e->eax = (u32)p; e->edx = (u32)((u64)p >> 32); { s64 hi = p >> 32; int trunc = (hi == ((p & 0x80000000ll) ? -1 : 0)); setf(e, F_CF, !trunc); setf(e, F_OF, !trunc); } break; }
            case 6: { if (!v) { trap_div(e); break; } { u64 n = ((u64)e->edx << 32) | e->eax; u64 q = n / v, rr = n % v; if (q > 0xFFFFFFFFull) { trap_div(e); break; } e->eax = (u32)q; e->edx = (u32)rr; } break; }
            default: { s32 d = (s32)v; if (!d) { trap_div(e); break; } { s64 n = (s64)(s32)e->eax; s64 q = n / d, rr = n % d; if (q > 2147483647ll || q < -2147483648ll) { trap_div(e); break; } e->eax = (u32)q; e->edx = (u32)rr; } break; }
            }
        }
        break;
    }
    case 0xFE: {
        MRM m;
        decode_mrm(e, &m, seg_ov);
        if (m.reg == 0) mrm_w8(e, &m, inc8(e, mrm_r8(e, &m)));
        else mrm_w8(e, &m, dec8(e, mrm_r8(e, &m)));
        break;
    }
    case 0xFF: {
        MRM m;
        int width = (op_is32(e) ? 32 : 16);
        decode_mrm(e, &m, seg_ov);
        switch (m.reg) {
        case 0: mrm_wv(e, &m, incv(e, mrm_rv(e, &m, width), width), width); break;
        case 1: mrm_wv(e, &m, decv(e, mrm_rv(e, &m, width), width), width); break;
        case 2: { /* near call */
            u32 tgt = mrm_rv(e, &m, width);
            pushv(e, e->eip, width);
            e->eip = tgt & ip_mask(e);
            break;
        }
        case 3: { /* far call */
            u32 off = mrm_rv(e, &m, width);
            u16 sel = (u16)rd_mem(e, mrm_seg(e, &m), m.ea + ((u32)width / 8), 16);
            pushv(e, e->cs, width);
            pushv(e, e->eip, width);
            set_cs_ip(e, sel, off);
            break;
        }
        case 4: e->eip = mrm_rv(e, &m, width) & ip_mask(e); break;
        case 5: { /* far jump */
            u32 off = mrm_rv(e, &m, width);
            u16 sel = (u16)rd_mem(e, mrm_seg(e, &m), m.ea + ((u32)width / 8), 16);
            set_cs_ip(e, sel, off);
            break;
        }
        default: pushv(e, mrm_rv(e, &m, width), width); break;
        }
        break;
    }
    case 0xE0: case 0xE1: case 0xE2: { /* LOOPNE / LOOPE / LOOP */
        s8 rel = (s8)fetch8(e);
        if (ad_is32(e)) e->ecx--; else e->cx = (u16)(e->cx - 1);
        {
            u32 c = ad_is32(e) ? e->ecx : (u32)e->cx;
            int take = (c != 0);
            if (take && op == 0xE0) take = !getf(e, F_ZF);
            if (take && op == 0xE1) take = getf(e, F_ZF);
            if (take) jmp_rel(e, rel);
        }
        break;
    }
    case 0xE3: { /* JCXZ / JECXZ */
        s8 rel = (s8)fetch8(e);
        if ((ad_is32(e) ? e->ecx : (u32)e->cx) == 0) jmp_rel(e, rel);
        break;
    }
    case 0xEB: { s8 rel = (s8)fetch8(e); jmp_rel(e, rel); break; }
    case 0xE9: { int width = (op_is32(e) ? 32 : 16); s32 rel = (width == 32) ? fetchs32(e) : (s32)fetchs16(e); jmp_rel(e, rel); break; }
    case 0xEA: { /* far JMP */
        int width = (op_is32(e) ? 32 : 16);
        u32 off = fetch_imm(e, width);
        u16 sel = fetch16(e);
        set_cs_ip(e, sel, off);
        break;
    }
    case 0xE8: { int width = (op_is32(e) ? 32 : 16); s32 rel = (width == 32) ? fetchs32(e) : (s32)fetchs16(e); pushv(e, e->eip, width); jmp_rel(e, rel); break; }
    case 0xC3: e->eip = popv(e, (op_is32(e) ? 32 : 16)) & ip_mask(e); break;
    case 0xC2: { int width = (op_is32(e) ? 32 : 16); u16 n = fetch16(e); e->eip = popv(e, width) & ip_mask(e); e->esp = (e->esp + n) & sp_mask(e); break; }
    case 0xCB: { int width = (op_is32(e) ? 32 : 16); u32 off = popv(e, width); u16 sel = (u16)popv(e, width); set_cs_ip(e, sel, off); break; }
    case 0xCA: { int width = (op_is32(e) ? 32 : 16); u16 n = fetch16(e); u32 off = popv(e, width); u16 sel = (u16)popv(e, width); set_cs_ip(e, sel, off); e->esp = (e->esp + n) & sp_mask(e); break; }
    case 0xCF: { /* IRET */
        int width = (op_is32(e) ? 32 : 16);
        u16 sp_before = e->sp;
        u16 ss_before = e->ss;
        u32 off = popv(e, width);
        u16 sel = (u16)popv(e, width);
        u32 fl = popv(e, width);
        if (width == 32) e->eflags = (fl & 0x00FD5FFFu) | EFLAGS_FIXED;
        else e->flags = (u16)((fl & 0x0FD5) | 0x0002);
        /* A chained DOS call returned through our trampoline: deliver the flags
         * the service handler produced (CF in particular) instead of the ones
         * the INT inside the trampoline pushed.  Without this every chained call
         * looked successful -- Windows' INT 21h front end hands AH=4Eh/4Fh to
         * the old vector, so `jb` after the find-next never fired and the
         * directory scan looped until its list allocation ran out of memory. */
        if (e->iret_fl_ok && ss_before == e->iret_fl_ss && sp_before == e->iret_fl_sp) {
            if (width == 32) e->eflags = (e->eflags & ~0x000008D5u) |
                                         (e->iret_fl_val & 0x000008D5u);
            else e->flags = (u16)((e->flags & ~0x0FD5) | (e->iret_fl_val & 0x0FD5));
        }
        e->iret_fl_ok = 0;
        set_cs_ip(e, sel, off);
        /* A guest handler that we pushed a hardware-interrupt frame for leaves
         * through its own IRET.  Decrementing here is what keeps IRQ0/IRQ1
         * flowing: the old "did we land back on the interrupted CS:IP" test only
         * ran once every 0xFFF steps, so a handler that returned quickly left
         * irq_depth latched at 1 after the very first timer tick and the guest
         * never saw another interrupt. */
        /* Only the IRET that pops OUR frame ends the interrupt.  An inner IRET
         * is a chained handler returning (the guest's own ISR calls the vector
         * it saved, and the BIOS stub at F000:2300 that Windows saves ends with
         * IRET): treating that as "handler finished" dropped the guard in the
         * middle of the guest's ISR, so the next timer tick could be delivered
         * on top of it -- inside its stack switch, inside its bookkeeping --
         * and corrupt the kernel.  That surfaced minutes later as a false
         * "FatalExit code = stack overflow". */
#ifdef UEFIDOS_HOST
        if (irq_oldguard()) { if (e->irq_depth > 0) e->irq_depth--; }
        else
#endif
            if (e->irq_depth > 0 && ss_before == e->irq_frame_ss && sp_before == e->irq_frame_sp)
                e->irq_depth--;
        break;
    }
    case 0xC8: { /* ENTER alloc, level (186)
                  * Intel order: push BP; frame = SP; then (level-1) times
                  * "BP -= operand size; push [SS:BP]"; push frame; BP = frame;
                  * SP -= alloc.  The old code pushed the caller's BP value as
                  * the frame pointer and set BP = SP after the display pushes,
                  * so a nested ENTER (used by Pascal/Modula-2 runtimes and by
                  * any language with static links) produced a frame chain that
                  * pointed into the display copy instead of the frame. */
        u16 size = fetch16(e);
        u8 level = (u8)(fetch8(e) & 0x1F);
        int width = (op_is32(e) ? 32 : 16);
        u32 sm = sp_mask(e);
        u32 frame, bpv;
        if (width == 32) {
            push32(e, e->ebp);
            frame = e->esp;
            bpv = e->ebp;
            for (i = 1; i < (int)level; i++) {
                bpv = (bpv - 4u) & sm;
                push32(e, rd_mem(e, e->ss, bpv, 32));
            }
            if (level > 0) push32(e, frame);
            e->ebp = frame;
        } else {
            push16(e, e->bp);
            frame = e->esp;
            bpv = e->bp;
            for (i = 1; i < (int)level; i++) {
                bpv = (bpv - 2u) & sm;
                push16(e, (u16)rd_mem(e, e->ss, bpv, 16));
            }
            if (level > 0) push16(e, (u16)frame);
            e->bp = (u16)frame;
        }
        e->esp = (e->esp - (u32)size) & sm;
        break;
    }
    case 0xC9: { /* LEAVE */
        if (ad_is32(e)) { e->esp = e->ebp; e->ebp = pop32(e); }
        else { e->sp = e->bp; e->bp = pop16(e); }
        break;
    }
    case 0xCD: {
        u16 at = (u16)(e->ip - 1);      /* opcode byte, operand follows it */
        intn = fetch8(e);
        int_site_ok = 1;
        int_site_cs = e->cs;
        int_site_ip = at;
        goto do_int;
    }
    case 0xCC: intn = 3; goto do_int;
    case 0xCE: if (getf(e, F_OF)) { intn = 4; goto do_int; } break;
    case 0x0F: step_386(e, seg_ov); break;
            case 0xF4:   /* HLT: an idle wait (sti; hlt) is how real-mode Windows
                      * sleeps until the next timer tick, so with interrupts
                      * enabled this is just a wasted step; only a HLT with IF
                      * clear really ends the program */
            if (!(e->eflags & F_IF)) {
                e->halted = 1; e->exit_code = 0;
                emu_halt_note(e, "HLT with interrupts disabled");
            }
            break;
    case 0x9B: break;                                    /* WAIT */
    case 0xD8: case 0xD9: case 0xDA: case 0xDB:
    case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        step_fpu(e, op, seg_ov);
        break;
    case 0xE4: case 0xE5: case 0xEC: case 0xED: {
        u16 port = (op == 0xE4 || op == 0xE5) ? (u16)fetch8(e) : (u16)e->dx;
        u32 val = (u32)emu_in_port(e, port);
        trace_io(port, 1, (u16)val);
        if (op == 0xE5 || op == 0xED) wv(e, 0, val, (op_is32(e) ? 32 : 16));
        else w8(e, 0, (u8)val);
        break;
    }
    case 0xE6: case 0xE7: case 0xEE: case 0xEF: {
        u16 port = (op == 0xE6 || op == 0xE7) ? (u16)fetch8(e) : (u16)e->dx;
        u32 val = (op == 0xE7 || op == 0xEF) ? rv(e, 0, (op_is32(e) ? 32 : 16)) : rv(e, 0, 8);
        emu_out_port(e, port, (u16)val);
        trace_io(port, 0, (u16)val);
        break;
    }
    default: {
        emu_unsupported_ops++;
        if (!emu_unsupported_quiet) {
            plat_puts("UEFI-DOS: unsupported 8086 opcode 0x");
            char hex[3];
            hex[0] = "0123456789ABCDEF"[op >> 4];
            hex[1] = "0123456789ABCDEF"[op & 15];
            hex[2] = 0;
            plat_puts(hex);
            plat_putc('\n');
        }
        e->halted = 1;
        e->exit_code = 0xFF;
        emu_halt_note(e, "unsupported 8086 opcode");
        return 0;
    }
    }
    return 0;

do_int: {
    if (e->cr0 & CR0_PE) { do_int_prot(e, intn); return 0; }
    {
        u16 vec_off = emu_rw(e, 0, (u16)(intn * 4));
        u16 vec_seg = emu_rw(e, 0, (u16)(intn * 4 + 2));
        /* A program that saved a vector with INT 21h AH=35h and later chains to
         * it executes the "INT n; IRET" we placed at TRAMP_SEG:TRAMP_SLOT(n).
         * On a real machine that address is DOS/BIOS code and the call cannot
         * come back to the program; here the IVT entry now points at the
         * program's own hook, so re-reading the IVT would bounce the call
         * straight back into the hook -- an infinite chain.  Enter our handler
         * directly whenever the INT is executed inside its own trampoline. */
        if (int_site_ok && int_site_cs == TRAMP_SEG &&
            int_site_ip == (u16)TRAMP_SLOT(intn) && hooked_int(intn)) {
            dos_service_call(e, intn);
            /* The guest executes the trampoline's IRET next; make it deliver the
             * flags this call produced (see the IRET case). */
            e->iret_fl_ok = 1;
            e->iret_fl_ss = e->ss;
            e->iret_fl_sp = e->sp;
            e->iret_fl_val = e->flags;
            return 0;
        }
        if (intn == 0x21 && int_site_ok && int_site_cs != TRAMP_SEG) {
            g_i21_caller_cs = int_site_cs;
            g_i21_caller_ip = int_site_ip;
        }
        /* Every vector we do not service points at MAGIC_SEG:STUB_OFF, a lone
         * IRET.  Interrupting it therefore pushes a frame, jumps to the stub and
         * IRETs straight back: twelve byte writes through the memory helpers and
         * two extra interpreter steps for nothing.  Windows 1.x calls INT 28h
         * from its idle loop hundreds of thousands of times per second, so this
         * shortcut is a measurable share of the emulator's work. */
        if (!hooked_int(intn) && vec_seg == MAGIC_SEG && vec_off == STUB_OFF)
            return 0;
        if ((vec_seg == MAGIC_SEG && vec_off == MAGIC_OFF) ||
            (hooked_int(intn) && vec_seg == TRAMP_SEG && vec_off == TRAMP_SLOT(intn))) {
            video_flush(e);
            if (intn == 0x21) int21_handler(e);
            else if (intn == 0x10) int10_handler(e);
            else if (intn == 0x16) int16_handler(e);
            else if (intn == 0x13) int13_handler(e);
            else if (intn == 0x15) int15_handler(e);
            else if (intn == 0x11) e->ax = (u16)emu_rw(e, 0x40, 0x10);  /* equipment word */
            else if (intn == 0x12) e->ax = (u16)emu_rw(e, 0x40, 0x13);  /* KB of memory */
            else if (intn == 0x1A) int1a_handler(e);
            else if (intn == 0x2F) int2f_handler(e);
            else if (intn == 0x31) int31_handler(e);
            else if (intn == 0x33) int33_handler(e);
            else if (intn == 0x60) int60_handler(e);
            else if (intn == 0x7F) int7f_handler(e);
            else if (intn == 0xE0) int_e0_handler(e);
            else if (intn == 0xE1) int_e1_handler(e);
            else {
                /* INT 20h/27h terminate the program.  Which vector did it, and
                 * from where, is exactly what you need to find the exit path of
                 * a program that quits without saying why. */
#ifdef UEFIDOS_HOST
                if (getenv("UEFIDOS_TRACE_INTS"))
                    fprintf(stderr,
                            "[int-halt] int %02X at %04X:%04X AX=%04X BX=%04X\n",
                            (unsigned)intn, e->cs, e->ip, e->ax, e->bx);
#endif
                e->halted = 1;
                e->exit_code = 0;
                {
                    char why[48];
                    int n = 0;
                    const char *p = "no handler for INT ";
                    while (*p) why[n++] = *p++;
                    why[n++] = "0123456789ABCDEF"[(intn >> 4) & 15];
                    why[n++] = "0123456789ABCDEF"[intn & 15];
                    why[n] = 0;
                    emu_halt_note(e, why);
                }
            }
            return 0;
        }
        /* program / stub handler: hardware-style interrupt */
        pushv(e, e->eflags, 16);
        push16(e, e->cs);
        push16(e, e->eip);
        set_cs_ip(e, vec_seg, vec_off);
        return 0;
    }
    }
}

/* FPU / 386 dispatch entry point */
static int step(Emu *e)
{
#ifdef UEFIDOS_HOST
    /* ---- stack segment watch (UEFIDOS_TRACE_SS=1) ----------------------
     * A program that suddenly runs on the wrong SS (a PSP instead of its own
     * stack segment, or a stale frame restored by a bad IRET) is very hard to
     * spot from DOS call traces: everything still looks legal, the program just
     * reads nonsense where it expects its stack.  Log every instruction that
     * changes SS, together with the frame it lands on. */
    static int ss_on = -1;
    static FILE *ss_fp = NULL;
    static u16 last_ss = 0;
    static int last_ok = 0;
    static u64 ss_n = 0;
    u16 sp0 = e->sp;
    if (ss_on < 0) {
        const char *v = getenv("UEFIDOS_TRACE_SS");
        ss_on = (v && *v && *v != '0') ? 1 : 0;
        if (ss_on) {
            const char *f = getenv("UEFIDOS_TRACE_SS_FILE");
            ss_fp = fopen(f && *f ? f : "build/stack_trace.txt", "w");
        }
    }
    if (ss_on) {
        u16 cs0 = e->cs, ip0 = e->ip;
        int rc;
        if (!last_ok) { last_ss = e->ss; last_ok = 1; }
        ss_n++;
        rc = step_8086(e);
        /* compare against the last value we *saw*, not just the value at the
         * start of this instruction: an SS that changes between instructions
         * (an injected interrupt frame, a context the emulator restores) must be
         * reported too, otherwise the change is invisible exactly where it
         * matters */
        if (e->ss != last_ss) {
            FILE *f = ss_fp ? ss_fp : stderr;
            if (ss_fp) fprintf(stderr, "[ss] change %04X->%04X (see trace file)\n",
                               (unsigned)last_ss, (unsigned)e->ss);
            fprintf(f,
                    "[ss] #%llu %04X->%04X sp=%04X->%04X after %04X:%04X next=%04X:%04X "
                    "ax=%04X bx=%04X cx=%04X dx=%04X si=%04X di=%04X bp=%04X "
                    "ds=%04X es=%04X\n",
                    (unsigned long long)ss_n, (unsigned)last_ss, (unsigned)e->ss, (unsigned)sp0, (unsigned)e->sp,
                    (unsigned)cs0, (unsigned)ip0, (unsigned)e->cs, (unsigned)e->ip,
                    (unsigned)e->ax, (unsigned)e->bx,
                    (unsigned)e->cx, (unsigned)e->dx, (unsigned)e->si, (unsigned)e->di,
                    (unsigned)e->bp, (unsigned)e->ds, (unsigned)e->es);
            fflush(f);
            last_ss = e->ss;
        }
        return rc;
    }
#endif
    return step_8086(e);
}

/* single instruction, for the DPMI real-mode reflection loops */
int step_public(Emu *e)
{
    return step_8086(e);
}

void emu_seg_cache_sync(Emu *e) { seg_cache_sync(e); }
void emu_set_seg(Emu *e, int idx, u16 sel) { set_seg_reg(e, idx, sel); }
void emu_push16(Emu *e, u16 v) { push16(e, v); }
u16 emu_pop16(Emu *e) { return pop16(e); }

/* ------------------------------------------------------------------ */
/* setup                                                               */
/* ------------------------------------------------------------------ */
static int hooked_int(int n)
{
    /* 0xE0 is UEFI-DOS's extended-file API and 0xE1 is the XMS driver entry.
     * 0x7F is the NE2000 packet-driver gate.  All three are reached from real
     * mode through the IVT, so they have to be here or a guest's "int E1h" /
     * "int 7Fh" lands on the do-nothing stub and every call silently returns
     * whatever was already in AX. */
    return n == 0x10 || n == 0x13 || n == 0x15 || n == 0x16 || n == 0x1A || n == 0x20 ||
           n == 0x21 || n == 0x27 || n == 0x2F || n == 0x31 || n == 0x33 ||
           n == 0x60 || n == 0x7F || n == 0xE0 || n == 0xE1;
}

static void install_ivt(Emu *e)
{
    for (int n = 0; n < 256; n++) {
        u16 off, seg;
        if (hooked_int(n)) {
            /* Callable trampoline: "INT n; IRET".  Real BIOS handlers end with
             * IRET, and DOS programs call a vector either as "pushf; call far"
             * or with the "push flags; iret" trick, so IRET fits both. */
            u16 slot = TRAMP_SLOT(n);
            emu_wb(e, TRAMP_SEG, slot, 0xCD);
            emu_wb(e, TRAMP_SEG, (u16)(slot + 1), (u8)n);
            emu_wb(e, TRAMP_SEG, (u16)(slot + 2), 0xCF);
            emu_wb(e, TRAMP_SEG, (u16)(slot + 3), 0x90);
            off = slot;
            seg = TRAMP_SEG;
        } else {
            off = STUB_OFF;
            seg = MAGIC_SEG;
        }
        emu_ww(e, 0, (u16)(n * 4), off);
        emu_ww(e, 0, (u16)(n * 4 + 2), seg);
    }
    /* DPMI real-mode entry point (INT 2Fh AX=1687h hands this out): a
     * far-call here runs "INT 60h", which is the host entry dispatcher. */
    emu_wb(e, DPMI_ENTRY_SEG, DPMI_ENTRY_OFF, 0xCD);
    emu_wb(e, DPMI_ENTRY_SEG, (u16)(DPMI_ENTRY_OFF + 1), 0x60);
    emu_wb(e, DPMI_ENTRY_SEG, (u16)(DPMI_ENTRY_OFF + 2), 0xCB);
    /* ---- DOS device driver chain in low memory -------------------------- *
     * Real DOS keeps a chain of device driver headers in low memory and names
     * one of them CON.  Programs find DOS's internal structures by locating that
     * header -- Windows 2.x scans conventional memory below 512 KB for the
     * string "CON " and treats "not found" as a fatal initialisation error
     * (which it reports with its generic "Incorrect DOS version" message and
     * exit code 1).
     *
     * UEFI-DOS intercepts devices inside the kernel, so there was no header
     * anywhere and that scan ran off the top of the area it searches.  Build a
     * real chain: five headers, correct `next` links, character-device
     * attributes, a space-padded name, and strategy/interrupt entries that point
     * at a lone RETF (a program that only locates the chain never calls them;
     * one that does gets an empty completion instead of a crash).
     *
     * The chain lives at 0050h -- 1.25 KB, just above the BIOS data area, which
     * is where a real DOS kernel sits and is comfortably below the 2000h where
     * program images start. */
    {
        static const char *dev_names[] = { "CON", "AUX", "PRN", "CLOCK$", "NUL" };
        const u16 dseg = 0x0050u;
        const u16 stride = 0x12u;              /* the real DOS device header size:
                                                * next(4) attr(2) strat(2) intr(2)
                                                * name(8) = 18 bytes */
        const u16 dcount = (u16)(sizeof(dev_names) / sizeof(dev_names[0]));
        const u16 stub_off = 0xFFD0u;          /* F000:FFD0 = RETF */
        u16 i;
        int k;
        emu_wb(e, MAGIC_SEG, stub_off, 0xCB);  /* retf */
        for (i = 0; i < dcount; i++) {
            u16 at = (u16)(i * stride);
            if (i + 1u < dcount) {
                emu_ww(e, dseg, (u16)(at + 0), (u16)(at + stride));  /* next off */
                emu_ww(e, dseg, (u16)(at + 2), dseg);                /* next seg */
            } else {
                emu_ww(e, dseg, (u16)(at + 0), 0xFFFFu);             /* end of chain */
                emu_ww(e, dseg, (u16)(at + 2), 0xFFFFu);
            }
            emu_ww(e, dseg, (u16)(at + 4), 0x8000u | (i == 0 ? 0x0003u : 0x0001u));
            emu_ww(e, dseg, (u16)(at + 6), stub_off);                /* strategy */
            emu_ww(e, dseg, (u16)(at + 8), stub_off);                /* interrupt */
            for (k = 0; k < 8; k++)                                  /* name, padded */
                emu_wb(e, dseg, (u16)(at + 10 + k), (u8)' ');
            for (k = 0; dev_names[i][k] && k < 8; k++)
                emu_wb(e, dseg, (u16)(at + 10 + k), (u8)dev_names[i][k]);
            emu_ww(e, dseg, (u16)(at + 0x10), 0);  /* last 2 bytes of the name */
        }
    }
    /* IRET stub at F000:FFE0, magic marker at F000:FFF0 */
    emu_wb(e, MAGIC_SEG, STUB_OFF, 0xCF);
    emu_wb(e, MAGIC_SEG, (u16)(STUB_OFF + 1), 0x90);
    emu_wb(e, MAGIC_SEG, MAGIC_OFF, 0xCF);
    /* ---- real BIOS handlers for the timer and keyboard vectors ---------- */
    /* A do-nothing IRET stub is wrong for IRQ0/IRQ1: the timer handler is the
     * one piece of the BIOS that chains INT 1Ch and bumps 0040:006C, and a
     * program that hooks either (Windows 1.x/2.x installs a timer ISR) then
     * never sees a tick.  Emit the classic handler shape instead. */
    {
        static const u8 irq8[] = {
            0x50,              /* push ax                          */
            0x1E,              /* push ds                          */
            0xB8, 0x40, 0x00,  /* mov ax,0040                      */
            0x8E, 0xD8,        /* mov ds,ax                        */
            0xFF, 0x06, 0x6C, 0x00, /* inc word [006C] (tick low) */
            0x75, 0x04,        /* jnz +4                           */
            0xFF, 0x06, 0x6E, 0x00, /* inc word [006E] (midnight) */
            0xCD, 0x1C,        /* int 1Ch  (user timer hook)        */
            0xB0, 0x20,        /* mov al,20h   (AX is still saved)  */
            0xE6, 0x20,        /* out 20h,al   (EOI)               */
            0x1F,              /* pop ds                           */
            0x58,              /* pop ax                           */
            0xCF               /* iret                             */
        };
        static const u8 irq9[] = {
            0x50,              /* push ax                          */
            0xE4, 0x60,        /* in al,60h  (drain the controller) */
            0xB0, 0x20,        /* mov al,20h                       */
            0xE6, 0x20,        /* out 20h,al   (EOI)               */
            0x58,              /* pop ax                           */
            0xCF               /* iret                             */
        };
        for (int k = 0; k < (int)sizeof(irq8); k++)
            emu_wb(e, MAGIC_SEG, (u16)(BIOS_IRQ8_OFF + k), irq8[k]);
        for (int k = 0; k < (int)sizeof(irq9); k++)
            emu_wb(e, MAGIC_SEG, (u16)(BIOS_IRQ9_OFF + k), irq9[k]);
#ifdef UEFIDOS_HOST
        /* diagnostic A/B: UEFIDOS_NO_BIOS_IRQ=1 restores the old do-nothing
         * stub wiring so two runs can be compared without a rebuild */
        if (!getenv("UEFIDOS_NO_BIOS_IRQ")) {
#endif
        emu_ww(e, 0, 0x08 * 4, BIOS_IRQ8_OFF);
        emu_ww(e, 0, 0x08 * 4 + 2, MAGIC_SEG);
        emu_ww(e, 0, 0x09 * 4, BIOS_IRQ9_OFF);
        emu_ww(e, 0, 0x09 * 4 + 2, MAGIC_SEG);
#ifdef UEFIDOS_HOST
        }
#endif
    }    /* ---- ROM identification ------------------------------------------ */
    /* Programs older than the PC/AT sniff two places before they trust the
     * machine: the ROM date at F000:FFF5 (8 ASCII bytes) and the model byte at
     * F000:FFFE (FFh PC, FEh XT, FBh XT-286, FCh AT).  Windows 1.x and DR5's
     * KERNEL.EXE are documented as "IBM XT or AT only", so an all-zero ROM
     * reads to them as an unknown machine.  Publish an IBM XT identity; the
     * rest of our ROM area (trampolines at F000:E000+, the IRET stub at FFE0,
     * the magic marker at FFF0) is left alone. */
    {
        /* Which machine we claim to be.  The emulator executes 80286 protected
         * mode and the 386 instruction set, so claiming an 8088 XT (what the
         * first of those two bytes described) is a lie that a 286-only program
         * can act on: Windows 2.x reads this byte and the ROM date to decide
         * what it is running on.  MACHINE_KIND_AT is a real 80286 AT. */
        const char *rd = machine_rom_date();
        for (int i = 0; i < 8; i++)
            emu_wb(e, MAGIC_SEG, (u16)(0xFFF5 + i), (u8)rd[i]);
        emu_wb(e, MAGIC_SEG, 0xFFFE, (u8)machine_model_byte());
        emu_wb(e, MAGIC_SEG, 0xFFFF, 0x00);
    }
    /* ---- BIOS data area --------------------------------------------- */
    /* Installers and graphics libraries sniff the adapter from these bytes
     * before they draw anything: an all-zero BDA reads as "MDA, no colour
     * BIOS", and SimEarth's INSTALL.EXE then refuses graphics and paints into
     * the mono buffer at B000h.  Fill in what a POST leaves behind on a VGA
     * machine, so mode 3 / 13h look like a real card. */
    /* equipment word: bit 0 floppy, bit 1 math coprocessor (the x87 is
     * emulated, see step_fpu), bits 4-5 = 10b (80x25 colour), bits 14-15 = the
     * CPU family the machine claims (see machine_kind: 01b = 80286).  A machine
     * with UEFIDOS_NOFPU set claims no coprocessor, which is how Windows
     * 2.x and other "is there an 8087?" probes are tested. */
    emu_ww(e, 0x40, 0x10, (u16)(machine_equip_model_bits() |
                                (fpu_reported() ? 0x0023 : 0x0021)));
    emu_wb(e, 0x40, 0x12, 0x00);     /* equipment byte 2: no mouse/joystick */
    emu_ww(e, 0x40, 0x13, 640);      /* KB of conventional memory (word 0x13-0x14:
                                      * the old code zeroed 0x14 as "equipment byte
                                      * 2", which is the high byte of this word, so
                                      * every program that reads the BDA directly
                                      * saw 128 KB of memory) */
    emu_wb(e, 0x40, 0x49, 3);        /* video mode: 3 = 80x25 colour text */
    emu_ww(e, 0x40, 0x4A, 80);       /* columns */
    emu_ww(e, 0x40, 0x4C, 4096);     /* bytes per video page (80*25*2 rounded) */
    emu_ww(e, 0x40, 0x4E, 0);        /* cursor offset in the current page */
    emu_ww(e, 0x40, 0x50, 0);        /* cursor position page 0 (row 0, col 0) */
    emu_wb(e, 0x40, 0x62, 0);        /* active display page */
    emu_ww(e, 0x40, 0x63, 0x03D4);   /* CRTC base port: colour (mono would be 3B4) */
    emu_wb(e, 0x40, 0x65, 0x29);     /* mode control register shadow */
    emu_wb(e, 0x40, 0x66, 0x30);     /* CGA palette shadow */
    emu_ww(e, 0x40, 0x84, 24);       /* rows on screen - 1 */
#ifdef UEFIDOS_HOST
    {
        /* UEFIDOS_NOEGA=1 hides the EGA/VGA card from the guest, which is how a
         * driver that has an EGA path can be made to take its CGA path.
         * UEFIDOS_BDA85=<n> and UEFIDOS_BDA87=<hex> override the two BIOS data
         * bytes a display driver reads to size its fonts and to decide whether
         * the card is colour or monochrome -- Windows 2.03's dithered desktop
         * is the symptom those bytes are suspected of causing. */
        static int noega = -1, bda85 = -1, bda87 = -1;
        if (noega < 0) {
            const char *a = getenv("UEFIDOS_NOEGA");
            const char *h = getenv("UEFIDOS_BDA85");
            const char *k = getenv("UEFIDOS_BDA87");
            noega = a ? 1 : 0;
            bda85 = h ? atoi(h) : 16;
            bda87 = k ? (int)strtol(k, 0, 16) : 0x60;
        }
        emu_wb(e, 0x40, 0x85, (u8)(bda85 & 0xFF));
        emu_wb(e, 0x40, 0x86, 0);
        emu_ww(e, 0x40, 0x87, (u16)(noega ? 0x0000 : (bda87 & 0xFF)));
    }
#else
    emu_wb(e, 0x40, 0x85, 16);       /* character height (VGA 8x16 font) */
    emu_wb(e, 0x40, 0x86, 0);
    emu_ww(e, 0x40, 0x87, 0x0060);   /* video flags: EGA present, 256K, VGA */
#endif
    emu_ww(e, 0x40, 0x1A, 0);        /* keyboard buffer head */
    emu_ww(e, 0x40, 0x1C, 0);        /* keyboard buffer tail */
}

static void arena_setup(Emu *e, u16 psp_seg, u32 image_bytes);

/* PSP:0005h is the "CP/M entry point": a far call to it ends the program.
 * Microsoft C's runtime actually CALLs it on exit (it copies the five bytes
 * into its own code), so a garbage pointer there turns every normal exit into
 * a jump into nowhere.  Point it at a tiny terminate stub in the reserved ROM
 * window and fill in the rest of the PSP the way DOS does. */
#define PSP_CALL_OFF 0xFFD0u

/* Full DOS path of the program currently being started.  DOS stores it in
   the environment block at offset 2 and DOS extenders (DOS/16M, DOS/4GW)
   read it back to reopen their own EXE and load the 32-bit image. */
static char g_prog_path[DOS_MAX_PATH];

/* the program the shell/EXEC last loaded: AH=30h consults it for SETVER */
const char *emu_current_program(void)
{
    return g_prog_path;
}

/* Number of times an unsupported opcode was executed, and whether the message
   should be printed.  The brute-force audit (tools --ifuzz) silences the text
   and reports the offending opcodes in one line each instead. */
int emu_unsupported_ops;
int emu_unsupported_quiet;

/* DOS's EXEC copies the caller's whole 128-byte command-tail buffer
 * (PSP:0080h..00FFh) into the child's PSP -- the count byte at 0080h is the
 * string length, but the remaining bytes come along verbatim.  That matters
 * because pre-3.0 software hides data there: WIN.COM of real-mode Windows 1.x
 * stores the word 'XW' at PSP:00FEh and the kernel refuses to boot without it
 * (CS:653Eh).  `tail128` is that buffer; when NULL the tail is synthesised
 * from `argline` the way DOS would for a normal command line. */
/* Fill one of the PSP's two default FCBs from a command-tail word, the way
   DOS does it: drive byte, 8-character name padded with blanks, 3-character
   extension padded with blanks, the extent/record/size fields zeroed. */
static void psp_parse_fcb(Emu *e, u16 psp, u16 off, const char *arg)
{
    int i, drv = 0;
    char nm[8], ex[3];
    const char *p, *base;

    for (i = 0; i < 8; i++) nm[i] = ' ';
    for (i = 0; i < 3; i++) ex[i] = ' ';
    if (!arg || !*arg) {
        emu_wb(e, psp, off, 0x00);
        for (i = 0; i < 11; i++) emu_wb(e, psp, (u16)(off + 1 + i), 0x00);
        for (i = 0; i < 12; i++) emu_wb(e, psp, (u16)(off + 12 + i), 0x00);
        return;
    }
    if (arg[0] && arg[1] == ':') {
        char d = arg[0];
        if (d >= 'a' && d <= 'z') d = (char)(d - 'a' + 'A');
        if (d >= 'A' && d <= 'Z') { drv = d - 'A' + 1; arg += 2; }
    }
    /* a path in the argument: only the last element belongs in the FCB */
    base = arg;
    for (p = arg; *p; p++)
        if (*p == '\\' || *p == '/' || *p == ':') base = p + 1;
    i = 0;
    for (p = base; *p && *p != '.'; p++)
        if (i < 8) nm[i++] = (char)((*p >= 'a' && *p <= 'z') ? *p - 'a' + 'A' : *p);
    if (*p == '.') {
        i = 0;
        for (p++; *p; p++)
            if (i < 3) ex[i++] = (char)((*p >= 'a' && *p <= 'z') ? *p - 'a' + 'A' : *p);
    }
    emu_wb(e, psp, off, (u8)drv);
    for (i = 0; i < 8; i++) emu_wb(e, psp, (u16)(off + 1 + i), (u8)nm[i]);
    for (i = 0; i < 3; i++) emu_wb(e, psp, (u16)(off + 9 + i), (u8)ex[i]);
    for (i = 0; i < 12; i++) emu_wb(e, psp, (u16)(off + 12 + i), 0x00);
}

static void build_psp_ex(Emu *e, u16 psp_seg, const char *argline, const u8 *tail128)
{
    u16 s = psp_seg;
    /* terminate stub: INT 20h (the magic-vector hook ends the program) */
    emu_wb(e, MAGIC_SEG, PSP_CALL_OFF, 0xCD);
    emu_wb(e, MAGIC_SEG, (u16)(PSP_CALL_OFF + 1), 0x20);

    emu_ww(e, s, 0x00, 0x20CD);              /* INT 20h */
    emu_ww(e, s, 0x02, g_dos.mem_top ? g_dos.mem_top : 0xA000);  /* top of memory */
    emu_wb(e, s, 0x04, 0x00);                /* reserved */
    emu_wb(e, s, 0x05, 0x9A);                /* CALL FAR ...  CP/M entry */
    emu_ww(e, s, 0x06, PSP_CALL_OFF);
    emu_ww(e, s, 0x08, MAGIC_SEG);
    /* termination / ctrl-break / critical-error handlers from the live IVT */
    for (int i = 0; i < 3; i++) {
        u8 n = (u8)(0x22 + i);
        u16 off = emu_rw(e, 0, (u16)(n * 4));
        u16 seg = emu_rw(e, 0, (u16)(n * 4 + 2));
        emu_ww(e, s, (u16)(0x0A + i * 4), off);
        emu_ww(e, s, (u16)(0x0C + i * 4), seg);
    }
    emu_ww(e, s, 0x16, e->psp_seg ? e->psp_seg : s); /* parent PSP */
    /* job file table: the standard handles 0-4 point at SFT entries 0-4, the
     * rest are free (0FFh).  DOS keeps the SFT index here, not just a flag. */
    for (int i = 0; i < 20; i++)
        emu_wb(e, s, (u16)(0x18 + i), (u8)(i < 5 ? i : 0xFF));
    /* environment: offset 0 = string count word, offset 2 = the program's
       full path (DOS 3+), then the variables, then the DOS 5 "extra
       strings" trailer (count + path again).  DOS extenders depend on the
       path at +2; without it DOS/16M opens "" and gives up. */
    u16 env_seg = 0x0B00;
    u32 env_off = (u32)env_seg * 16;
    /* Real DOS always exports PATH and COMSPEC; real-mode Windows 1.x parses
     * COMSPEC (INT 21h AH=29h) before it starts a session, and program
     * launchers of that era look PATH up in the same block. */
    static const char *const env_vars[] = {
        "PATH=C:\\",
        "COMSPEC=C:\\COMMAND.COM",
    };
    const int env_count = (int)(sizeof(env_vars) / sizeof(env_vars[0]));
    const char *prog = g_prog_path[0] ? g_prog_path : "C:\\COMMAND.COM";
    u32 k = 0;
    e->mem[(env_off + k) & MEM_MASK] = (u8)env_count; k++;   /* string count */
    e->mem[(env_off + k) & MEM_MASK] = 0; k++;
    for (const char *p = prog; *p; p++) e->mem[(env_off + k++) & MEM_MASK] = (u8)*p;
    e->mem[(env_off + k++) & MEM_MASK] = 0;
    for (int vi = 0; vi < env_count; vi++) {
        for (const char *p = env_vars[vi]; *p; p++)
            e->mem[(env_off + k++) & MEM_MASK] = (u8)*p;
        e->mem[(env_off + k++) & MEM_MASK] = 0;
    }
    e->mem[(env_off + k++) & MEM_MASK] = 0;
    e->mem[(env_off + k) & MEM_MASK] = 1; k++;   /* extra strings: 1 */
    e->mem[(env_off + k) & MEM_MASK] = 0; k++;
    for (const char *p = prog; *p; p++) e->mem[(env_off + k++) & MEM_MASK] = (u8)*p;
    e->mem[(env_off + k++) & MEM_MASK] = 0;
    emu_ww(e, s, 0x2C, env_seg);
    emu_ww(e, s, 0x2E, 0xFFFE);              /* SS:SP before the first CALL 5 */
    emu_ww(e, s, 0x30, s);
    emu_ww(e, s, 0x32, 20);                  /* size of the job file table */
    emu_ww(e, s, 0x34, 0x18);                /* -> JFT */
    emu_ww(e, s, 0x36, s);
    emu_ww(e, s, 0x38, e->psp_seg ? e->psp_seg : s); /* previous PSP */
    /* Two default FCBs.  DOS parses the first two words of the command tail
       into PSP:005Ch and PSP:006Ch; CP/M-era programs (Forth-83 and friends)
       take their file name from there and never look at the tail text, so an
       empty FCB makes them open "" and print "Open error in .". */
    {
        const char *a1 = 0;
        const char *a2 = 0;
        char tail[132];
        tail[0] = 0;
        if (tail128) {
            int n = tail128[0];
            if (n < 0 || n > 127) n = 0;
            for (int i = 0; i < n; i++) tail[i] = (char)tail128[1 + i];
            tail[n] = 0;
        } else if (argline && *argline) {
            int i = 0;
            for (const char *p = argline; *p && i < 126; p++) tail[i++] = *p;
            tail[i] = 0;
        }
        {
            int argn = 0;
            char *p = tail;
            while (*p) {
                while (*p == ' ' || *p == '\t') p++;
                if (!*p) break;
                if (argn == 0) a1 = p; else if (argn == 1) a2 = p;
                argn++;
                while (*p && *p != ' ' && *p != '\t') p++;
                if (*p) *p++ = 0;
            }
        }
        psp_parse_fcb(e, s, 0x5C, a1);
        psp_parse_fcb(e, s, 0x6C, a2);
    }
    /* command tail */
    u32 len = 0;
    if (tail128) {
        /* verbatim copy of the caller's 128-byte tail buffer */
        for (u32 i = 0; i < 128u; i++)
            e->mem[((u32)s * 16 + 0x80 + i) & MEM_MASK] = tail128[i];
    } else {
    /* DOS's count byte is the number of characters BEFORE the terminating CR,
       so a bare command line has count 0 with the CR sitting at 0081h.  Getting
       this wrong breaks programs that append to their own tail: WIN.COM of
       real-mode Windows 1.x writes the overlay path at 0081h+count and never
       updates the count, and the Windows kernel then walks count, string,
       string to find that path (it rewrites the last three characters to
       "OVL").  A count of 1 put everything two bytes too far. */
    if (argline && *argline) {
        e->mem[((u32)s * 16 + 0x81) & MEM_MASK] = ' ';
        len = 1;
        for (const char *p = argline; *p && len < 126; p++) {
            e->mem[((u32)s * 16 + 0x81 + len) & MEM_MASK] = (u8)*p;
            len++;
        }
    }
    e->mem[((u32)s * 16 + 0x81 + len) & MEM_MASK] = '\r';
    e->mem[((u32)s * 16 + 0x80) & MEM_MASK] = (u8)len;
    }
#ifdef UEFIDOS_HOST
    /* Host-only probe: real-mode Windows 1.x derives the name of its overlay
       from the command tail, so a mismatched tail makes it open the wrong
       file.  UEFIDOS_TRACE_PSP=1 prints the tail and the bytes after it. */
    if (getenv("UEFIDOS_TRACE_PSP")) {
        u32 base = (u32)s * 16 + 0x80;
        int n = e->mem[base & MEM_MASK];
        fprintf(stderr, "[psp] seg=%04X len=%d tail=", (unsigned)s, n);
        for (int i = 1; i <= n && i < 128; i++) {
            u8 c = e->mem[(base + (u32)i) & MEM_MASK];
            fputc((c >= 0x20 && c < 0x7F) ? c : '.', stderr);
        }
        fprintf(stderr, " after=");
        for (int i = 0; i < 16; i++) {
            u8 c = e->mem[(base + (u32)(n + 1 + i)) & MEM_MASK];
            fputc((c >= 0x20 && c < 0x7F) ? c : '.', stderr);
        }
        fprintf(stderr, "\n");
    }
#endif
}

/* build_psp_ex() is called by load_com_at/load_exe_at with either a
 * synthesised tail (NULL) or the caller's raw 128-byte tail buffer. */

int emu_init(Emu *e)
{
    memset(e, 0, sizeof(*e));
    e->mem = (u8 *)plat_alloc(EMU_RAM_SIZE);
    if (!e->mem) return 1;
    memset(e->mem, 0, EMU_RAM_SIZE);
    e->ram_size = EMU_RAM_SIZE;
    g_emu_cur = e;                     /* for the DOS API: see emu_key_wait() */
    xms_init(UEFIDOS_XMS_MB);          /* sparse: see the pool section above */
    int21_sft_init(e);                 /* the SFT exists before anyone asks */
    emu_dac_reset(e);
    e->eflags = 0x0202;
    e->video_mode = 3;
    e->cga_pal = 1;
    e->cga_bg = 0;
    e->cga_int = 0;
    e->mouse_minx = 0;
    e->mouse_miny = 0;
    e->mouse_maxx = 639;
    e->mouse_maxy = 199;
    e->mouse_x = 320;
    e->mouse_y = 100;
    e->mouse_show_count = 0;
    e->mouse_mask = 0;
    e->mouse_user_off = 0;
    e->mouse_user_seg = 0;
    e->mouse_user_mask = 0;
    e->irq_last_tick_ms = 0;    /* step count of the last timer tick */
    e->bios_ticks = 0;
    g_halt_noted = 0;
    g_pic_irr = 0;
    g_pic_isr = 0;
    g_pic_imr = 0xB8;           /* IRQ0/1/2/6 open, like a PC BIOS leaves it */
    g_pic_ocw3 = 0;
    e->cr0 = 0;
    e->a20_on = 0;              /* gate masked: real-mode addresses wrap at 1 MB */
    fpu_init_state(e);
    e->fpu_present = fpu_reported();   /* x87 emulated in software (D8h..DFh) */
    seg_cache_sync(e);          /* real-mode caches: base = sel<<4, limit 64K */
    install_ivt(e);
    return 0;
}

void emu_free(Emu *e)
{
    if (e->mem) plat_free(e->mem);
    e->mem = NULL;
}

static u16 rd16p(const u8 *p)
{
    return (u16)(p[0] | (p[1] << 8));
}

static int load_com_at(Emu *e, u16 psp_seg, const u8 *img, u32 size, const char *args,
                       const u8 *tail128)
{
    if (size > 0xFF00u) return 1;
    build_psp_ex(e, psp_seg, args, tail128);
    u32 base = (u32)psp_seg * 16;
    for (u32 i = 0; i < size; i++) e->mem[(base + 0x100 + i) & MEM_MASK] = img[i];
    e->cs = e->ds = e->es = e->ss = psp_seg;
    e->ip = 0x100;
    e->sp = 0xFFFE;
    e->bp = 0; e->si = 0; e->di = 0;
    e->ax = 0; e->bx = 0; e->cx = 0; e->dx = 0;
    e->psp_seg = psp_seg;
    g_dos.psp_seg = psp_seg;        /* DOS keeps its own copy for the SDA */
    g_dos.dta_seg = psp_seg;        /* DOS default DTA is PSP:0080h */
    g_dos.dta_off = 0x80;
    arena_setup(e, psp_seg, 0x100u + size);
    return 0;
}

/* DOS loads a program's *image* right after its PSP.  Windows 1.01's kernel
 * cannot start with that geometry: its KERNSTUB sets SS:SP = load:0200h, so
 * it computes instance = load+0x20h and then builds a private arena whose only
 * allocatable block spans load+2 .. instance-1 -- 27 paragraphs, one short of
 * the 28 its first GlobalAlloc needs (measured; see docs/windows1x.md).  With
 * the image flush against the top of the block and the PSP left at the bottom
 * (the geometry a reference MS-DOS 5.00 run shows: child PSP 0FBAh, image at
 * 7480h = top-size), that same block spans tens of thousands of paragraphs.
 * Set g_exec_image_high = 1 to opt in.  Today only the host harness does that
 * (UEFIDOS_EXEC_HIGH_IMAGE=1); CONFIG.SYS does not parse a keyword for it yet. */
int g_exec_image_high = 0;   /* see load_exe_at(): place EXE images high */

/* Host counts per count reported by the emulated Microsoft bus mouse card.
 * 0 = use the built-in default (2, i.e. about one screen pixel per count); set
 * from CONFIG.SYS MOUSESPEED=<n>. */
int g_mouse_speed = 0;

/* Conventional-memory ceiling seen by DOS programs (segment A000h = 640 KB).
 * Everything a program allocates lives below it, like on a real PC. */
#define DOS_MEM_TOP 0x9FC0u

static void arena_setup_alloc(Emu *e, u16 psp_seg, u32 alloc_paras);

static int load_exe_at(Emu *e, u16 psp_seg, const u8 *img, u32 size, const char *args,
                       const u8 *tail128)
{
    if (size < 0x1C) return 1;
    u16 e_crlc = rd16p(img + 0x06);
    u16 e_cparhdr = rd16p(img + 0x08);
    u16 e_minalloc = rd16p(img + 0x0A);
    u16 e_maxalloc = rd16p(img + 0x0C);
    u16 e_ss = rd16p(img + 0x0E);
    u16 e_sp = rd16p(img + 0x10);
    u16 e_ip = rd16p(img + 0x14);
    u16 e_cs = rd16p(img + 0x16);
    u16 e_lfarlc = rd16p(img + 0x18);
    u32 hdr = (u32)e_cparhdr * 16u;
    if (hdr == 0 || hdr >= size) return 1;
    u32 modsize = size - hdr;
    /* An EXE image may span many segments -- it just has to fit in the memory
     * block DOS gave the program.  (The old 64 KB cap here rejected every
     * "large" DOS executable, e.g. SimEarth's 125 KB SIMEARTH.EXE.) */
    u32 modparas = (modsize + 15u) / 16u;
    if ((u32)psp_seg + 0x10u + modparas + 0x10u >= 0xA000u) return 1;
    build_psp_ex(e, psp_seg, args, tail128);
    u16 load_seg = (u16)(psp_seg + 0x10);
    if (g_exec_image_high) {
        u32 hi = 0x9FC0u - (u32)modparas;
        if (hi > (u32)psp_seg + 0x10u) load_seg = (u16)hi;
    }
    u32 base = (u32)load_seg * 16;
    for (u32 i = 0; i < modsize; i++) e->mem[(base + i) & MEM_MASK] = img[hdr + i];
    if ((u32)e_lfarlc + (u32)e_crlc * 4u <= hdr) {
        for (u32 i = 0; i < e_crlc; i++) {
            u32 off = (u32)e_lfarlc + i * 4u;
            u16 r_off = rd16p(img + off);
            u16 r_seg = rd16p(img + off + 2);
            u32 la = ((u32)load_seg + (u32)r_seg) * 16u + (u32)r_off;
            la &= MEM_MASK;
            u16 v = (u16)(e->mem[la] | (e->mem[(la + 1) & MEM_MASK] << 8));
            v = (u16)(v + load_seg);
            e->mem[la] = (u8)v;
            e->mem[(la + 1) & MEM_MASK] = (u8)(v >> 8);
        }
    }
#ifdef UEFIDOS_HOST
    if (g_exec_image_high || getenv("UEFIDOS_TRACE_EXEC"))
        fprintf(stderr, "[exe] psp=%04X load=%04X paras=%04X cs=%04X ss=%04X env=%04X min=%04X max=%04X psp2=%04X\n",
                (unsigned)psp_seg, (unsigned)load_seg, (unsigned)modparas,
                (unsigned)(load_seg + e_cs), (unsigned)(load_seg + e_ss),
                (unsigned)emu_rw(e, psp_seg, 0x2C),
                (unsigned)e_minalloc, (unsigned)e_maxalloc,
                (unsigned)emu_rw(e, psp_seg, 0x02));
    if (getenv("UEFIDOS_TRACE_EXEC")) {
        unsigned seg = g_dos.mem_base;
        int n = 0;
        while (seg && n < 8) {
            fprintf(stderr, "[exe] mcb %04X tag=%c owner=%04X size=%04X\n", seg,
                    emu_rb(e, (u16)seg, 0), (unsigned)emu_rw(e, (u16)seg, 1),
                    (unsigned)emu_rw(e, (u16)seg, 3));
            if (emu_rb(e, (u16)seg, 0) == 'Z') break;
            seg = (unsigned)(seg + 1 + emu_rw(e, (u16)seg, 3));
            n++;
        }
    }
#endif
    e->ss = (u16)(load_seg + e_ss);
    e->sp = e_sp;
    e->cs = (u16)(load_seg + e_cs);
    e->ip = e_ip;
    e->ds = e->es = psp_seg;
    e->ax = 0; e->bx = 0; e->cx = 0; e->dx = 0;
    e->bp = 0; e->si = 0; e->di = 0;
    e->psp_seg = psp_seg;
    g_dos.psp_seg = psp_seg;        /* DOS keeps its own copy for the SDA */
    g_dos.dta_seg = psp_seg;        /* DOS default DTA is PSP:0080h */
    g_dos.dta_off = 0x80;
    /* DOS's own rule (see arena_setup_alloc): image + maxalloc, at least
       image + minalloc.  maxalloc == 0FFFFh means "as much as there is". */
    {
        u32 avail = (u32)DOS_MEM_TOP - (u32)psp_seg;
        u32 need_min = 0x10u + modparas + (u32)e_minalloc;
        u32 want = (e_maxalloc == 0xFFFFu || g_exec_image_high)
                       ? avail
                       : 0x10u + modparas + (u32)e_maxalloc;
        if (want > avail) want = avail;
        if (want < need_min) return 1;               /* not enough memory */
        arena_setup_alloc(e, psp_seg, want);
    }
    return 0;
}

static int is_mz(const u8 *img, u32 size)
{
    return size >= 2 && img[0] == 'M' && img[1] == 'Z';
}

/* How much of conventional memory a freshly loaded program owns.
 *
 * alloc_paras == 0 keeps the behaviour a .COM file needs: one block reaching
 * the ceiling, because a .COM has no header in which to declare a size and
 * every one of them expects all of memory.
 *
 * An .EXE states its appetite in the MZ header: minalloc (offset 0Ah) and
 * maxalloc (0Ch).  DOS gives min(available, image + maxalloc) and never less
 * than image + minalloc -- so maxalloc == 0 means "my image and nothing else".
 * That matters because a program reads its own block end from PSP:0002 and
 * plans around it: Windows 2.03's kernel takes PSP:0002 as the end of its
 * image, parks its data segment just below it, and then believes only the gap
 * above that is free -- it found 30 paragraphs where its module loader needed
 * 63, which is how a 226 KB WIN200.BIN ended up wiping the interrupt vector
 * table.  Handing every EXE the whole machine makes every such program believe
 * it is 640 KB big.
 *
 * The leftovers become a free block, so AH=48h/AH=4Ah see the rest of memory
 * exactly as they would on DOS. */
static void arena_setup_alloc(Emu *e, u16 psp_seg, u32 alloc_paras)
{
    u16 top = (u16)DOS_MEM_TOP;
    if (psp_seg < 2 || (u32)psp_seg + 2u >= (u32)top) {
        g_dos.mem_base = 0;
        g_dos.mem_top = top;
        return;
    }
    if (alloc_paras == 0 || (u32)psp_seg + alloc_paras >= (u32)top)
        alloc_paras = (u32)top - (u32)psp_seg;      /* owns the rest */
    u16 mcb = (u16)(psp_seg - 1);
    u32 end = (u32)psp_seg + alloc_paras;
    g_dos.mem_base = mcb;
    g_dos.mem_top = top;
    /* PSP+2 is the segment just past this program's block.  With
       maxalloc = 0FFFFh that is the ceiling, 9FC0h, which is what a .COM sees. */
    emu_ww(e, psp_seg, 0x02, (u16)end);
    if (end < (u32)top) {
        emu_wb(e, mcb, 0, 'M');              /* another block follows */
        emu_ww(e, mcb, 1, psp_seg);          /* owned by this program */
        emu_ww(e, mcb, 3, (u16)(end - (u32)psp_seg - 1u));
        emu_wb(e, (u16)end, 0, 'Z');         /* the free tail, last in chain */
        emu_ww(e, (u16)end, 1, 0);
        emu_ww(e, (u16)end, 3, (u16)((u32)top - end - 1u));
        for (int i = 0; i < 8; i++) emu_wb(e, (u16)end, (u16)(8 + i), 0);
    } else {
        emu_wb(e, mcb, 0, 'Z');              /* single block, last in chain */
        emu_ww(e, mcb, 1, psp_seg);
        emu_ww(e, mcb, 3, (u16)((u32)top - (u32)psp_seg - 1u));
    }
    /* +8 is the owner's name, eight bytes, space padded.  Real DOS fills it
       and programs have always printed it (ARENA, MEM /DEBUG style tools), so
       leaving zeros there makes our arena look unlike the one they expect. */
    {
        const char *nm = g_prog_path;
        const char *b = nm;
        int n = 0;
        for (int i = 0; nm[i]; i++)
            if (nm[i] == '\\' || nm[i] == '/' || nm[i] == ':') b = nm + i + 1;
        for (int i = 0; i < 8; i++) emu_wb(e, mcb, (u16)(8 + i), ' ');
        while (*b && *b != '.' && n < 8) {
            char c = *b++;
            if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
            emu_wb(e, mcb, (u16)(8 + n), (u8)c);
            n++;
        }
    }
}

/* A .COM program declares nothing, so it gets everything (see above). */
static void arena_setup(Emu *e, u16 psp_seg, u32 image_bytes)
{
    (void)image_bytes;
    arena_setup_alloc(e, psp_seg, 0);
}

static int load_program_at_ex(Emu *e, u16 psp_seg, const u8 *img, u32 size, const char *args,
                              const u8 *tail128)
{
    if (is_mz(img, size)) return load_exe_at(e, psp_seg, img, size, args, tail128);
    return load_com_at(e, psp_seg, img, size, args, tail128);
}

static int load_program_at(Emu *e, u16 psp_seg, const u8 *img, u32 size, const char *args)
{
    return load_program_at_ex(e, psp_seg, img, size, args, NULL);
}

/* Instruction budget for one emu_run() call.  Overridable on the host harness
 * (UEFIDOS_MAX_STEPS) so automated compatibility tests can bound spin loops. */
/* Ring buffer of the most recent steps.  Dumped when a program hits the
 * instruction limit (host harness) and when the guest prints its own fatal
 * message, which is the only way to see where a Windows 1.x "FatalExit" came
 * from inside a UEFI session. */
typedef struct { u16 cs, ip, ax, bx, cx, dx, si, di, bp, sp, ds, es, ss; } StepRec;
#define RING_N 4096
static StepRec g_ring[RING_N];
static unsigned g_ring_pos, g_ring_cnt;
/* the last few DOS calls and where they came from: a fatal exit usually follows
 * a specific sequence of calls, and that sequence is not in the step ring */
struct I21Rec { u16 cs, ip; u8 ah; };
static struct I21Rec g_i21_ring[24];
static unsigned g_i21_pos, g_i21_cnt;
static void halt_hex4(u16 v)
{
    for (int sh = 12; sh >= 0; sh -= 4) plat_putc("0123456789ABCDEF"[(v >> sh) & 15]);
}

/* One line for every way a DOS program can end.  It goes through plat_puts --
 * i.e. the console in text mode and the serial port in graphics mode -- and not
 * through plat_serial_puts, because a direct serial write lands in the middle of
 * whatever the console is printing and splits the line (the boot smoke test
 * looks for markers in exactly that stream).  The last DOS calls follow only for
 * an abnormal end, which is what someone reading this actually cares about. */
void emu_halt_note(Emu *e, const char *why)
{
    if (g_halt_noted) return;

#ifdef UEFIDOS_HOST
    /* UEFIDOS_DUMP_HALT=1: snapshot the first megabyte of guest memory at the
     * moment the program stops, so the task list, the kernel cells and the SDA
     * can be read with the analysis scripts exactly as at UEFIDOS_DUMP_AT. */
    {
        static int dump_halt = -1;
        if (dump_halt < 0) dump_halt = getenv("UEFIDOS_DUMP_HALT") ? 1 : 0;
        if (dump_halt) {
            FILE *df = fopen("build/mem_halt.bin", "wb");
            if (df) {
                size_t n = e->ram_size < 0x100000u ? (size_t)e->ram_size : 0x100000u;
                fwrite(e->mem, 1, n, df);
                fclose(df);
            }
        }
    }
#endif
    g_halt_noted = 1;
    plat_puts("\n[halt] ");
    plat_puts(why);
    plat_puts(" at ");
    halt_hex4(e->cs);
    plat_putc(':');
    halt_hex4(e->ip);
    plat_puts(" ss:sp=");
    halt_hex4(e->ss);
    plat_putc(':');
    halt_hex4((u16)e->esp);
    plat_puts(" ax=");
    halt_hex4(e->ax);
    plat_puts(" exit=");
    halt_hex4((u16)(e->exit_code & 0xFF));
    plat_putc('\n');
    if ((e->exit_code & 0xFF) == 0) return;
    /* The last DOS calls name what the program was doing when it decided to
     * stop, which is the question an abnormal exit otherwise leaves open. */
    for (unsigned k = 0; k < g_i21_cnt && k < 10u; k++) {
        unsigned idx = (g_i21_pos + 24u - 1u - k) % 24u;
        struct I21Rec *r = &g_i21_ring[idx];
        if (!r->cs && !r->ip && !r->ah) break;
        plat_puts("[halt]   i21 AH=");
        plat_putc("0123456789ABCDEF"[(r->ah >> 4) & 15]);
        plat_putc("0123456789ABCDEF"[r->ah & 15]);
        plat_puts(" at ");
        halt_hex4(r->cs);
        plat_putc(':');
        halt_hex4(r->ip);
        plat_putc('\n');
    }
}

void emu_i21_note(u16 cs, u16 ip, u8 ah)
{
    struct I21Rec *r = &g_i21_ring[g_i21_pos % 24u];
    r->cs = cs; r->ip = ip; r->ah = ah;
    g_i21_pos++;
    if (g_i21_cnt < 24) g_i21_cnt++;
}
static void ring_note(Emu *e)
{
    StepRec *r = &g_ring[g_ring_pos % RING_N];
    r->cs = e->cs; r->ip = e->ip;
    r->ax = e->ax; r->bx = e->bx; r->cx = e->cx; r->dx = e->dx;
    r->si = e->si; r->di = e->di; r->bp = e->bp; r->sp = e->sp;
    r->ds = e->ds; r->es = e->es; r->ss = e->ss;
    g_ring_pos++;
    if (g_ring_cnt < RING_N) g_ring_cnt++;
}
#ifdef UEFIDOS_HOST
static void ring_dump(Emu *e, FILE *f)
{
    fprintf(f, "--- last %u steps ---\n", g_ring_cnt);
    for (unsigned i = g_ring_cnt; i > 0; i--) {
        StepRec *r = &g_ring[(g_ring_pos - i) % RING_N];
        fprintf(f, "%04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X SP=%04X DS=%04X ES=%04X SS=%04X  %02X %02X %02X %02X\n",
                r->cs, r->ip, r->ax, r->bx, r->cx, r->dx, r->si, r->di, r->bp, r->sp, r->ds, r->es, r->ss,
                emu_rb(e, r->cs, r->ip), emu_rb(e, r->cs, (u16)(r->ip+1)),
                emu_rb(e, r->cs, (u16)(r->ip+2)), emu_rb(e, r->cs, (u16)(r->ip+3)));
    }
}
#else
static void ring_dump(Emu *e, void *fp) __attribute__((unused));
static void ring_dump(Emu *e, void *fp) { (void)e; (void)fp; }
#endif

/* Hex helper: the UEFI build is freestanding (-nostdlib), so no snprintf. */
static char *put4(char *p, unsigned v)
{
    static const char hex[] = "0123456789ABCDEF";
    *p++ = hex[(v >> 12) & 15]; *p++ = hex[(v >> 8) & 15];
    *p++ = hex[(v >> 4) & 15];  *p++ = hex[v & 15];
    return p;
}

static char *put2(char *p, unsigned v)
{
    static const char hex[] = "0123456789ABCDEF";
    *p++ = hex[(v >> 4) & 15]; *p++ = hex[v & 15];
    return p;
}

/* The guest's FatalExit printer gives a code and nothing else.  Print the last
 * few hundred instructions and the stack around SS:SP when it shows up, so a
 * crash inside a UEFI session can be read off the serial console. */
void emu_fatal_trace(Emu *e)
{
    static int done = 0;
    char line[128];
    char *p;
    if (done) return;
    done = 1;
    plat_serial_puts("[ring] guest reported a fatal exit: last steps\n");
    {
        unsigned n = g_ring_cnt;
        unsigned start = n > 300 ? n - 300 : 0;
        for (unsigned i = start; i < n; i++) {
            StepRec *r = &g_ring[(g_ring_pos - n + i) % RING_N];
            p = line;
            p = put4(p, r->cs); *p++ = ':'; p = put4(p, r->ip);
            *p++ = ' '; *p++ = 'A'; *p++ = 'X'; *p++ = '='; p = put4(p, r->ax);
            *p++ = ' '; *p++ = 'B'; *p++ = 'X'; *p++ = '='; p = put4(p, r->bx);
            *p++ = ' '; *p++ = 'C'; *p++ = 'X'; *p++ = '='; p = put4(p, r->cx);
            *p++ = ' '; *p++ = 'D'; *p++ = 'X'; *p++ = '='; p = put4(p, r->dx);
            *p++ = ' '; *p++ = 'S'; *p++ = 'P'; *p++ = '='; p = put4(p, r->sp);
            *p++ = ' '; *p++ = 'S'; *p++ = 'S'; *p++ = '='; p = put4(p, r->ss);
            *p++ = ' '; *p++ = 'D'; *p++ = 'S'; *p++ = '='; p = put4(p, r->ds);
            *p++ = ' '; *p++ = 'E'; *p++ = 'S'; *p++ = '='; p = put4(p, r->es);
            *p++ = ' '; *p++ = 'B'; *p++ = 'P'; *p++ = '='; p = put4(p, r->bp);
            *p++ = ' '; *p++ = 'S'; *p++ = 'I'; *p++ = '='; p = put4(p, r->si);
            *p++ = ' '; *p++ = 'D'; *p++ = 'I'; *p++ = '='; p = put4(p, r->di);
            *p++ = ' ';
            for (int k = 0; k < 6; k++) { p = put2(p, (unsigned)emu_rb(e, r->cs, (u16)(r->ip + k))); *p++ = ' '; }
            *p++ = '\n'; *p = 0;
            plat_serial_puts(line);
        }
    }
    plat_serial_puts("[ring] last INT 21h calls (AH at caller)\n");
    for (unsigned i = 0; i < g_i21_cnt; i++) {
        unsigned k = (g_i21_pos - g_i21_cnt + i) % 24u;
        p = line;
        p = put4(p, g_i21_ring[k].cs); *p++ = ':'; p = put4(p, g_i21_ring[k].ip);
        *p++ = ' '; *p++ = 'A'; *p++ = 'H'; *p++ = '='; p = put2(p, g_i21_ring[k].ah);
        *p++ = '\n'; *p = 0;
        plat_serial_puts(line);
    }
    plat_serial_puts("[ring] last SS loads (old->new at CS:IP sp=)\n");
    for (unsigned i = 0; i < g_ss_cnt; i++) {
        unsigned k = (g_ss_pos - g_ss_cnt + i) % SS_RING_N;
        p = line;
        *p++ = 'S'; *p++ = 'S'; *p++ = ' '; p = put4(p, g_ss_ring[k].old_ss);
        *p++ = '-'; *p++ = '>'; p = put4(p, g_ss_ring[k].new_ss);
        *p++ = ' '; *p++ = 'a'; *p++ = 't'; *p++ = ' '; p = put4(p, g_ss_ring[k].cs);
        *p++ = ':'; p = put4(p, g_ss_ring[k].ip);
        *p++ = ' '; *p++ = 'S'; *p++ = 'P'; *p++ = '='; p = put4(p, g_ss_ring[k].sp);
        *p++ = ' '; *p++ = 'c'; *p++ = 'a'; *p++ = 'l'; *p++ = 'l'; *p++ = '=';
        p = put4(p, g_ss_ring[k].ret_cs); *p++ = ':'; p = put4(p, g_ss_ring[k].ret_ip);
        *p++ = ' '; *p++ = 'B'; *p++ = 'P'; *p++ = '='; p = put4(p, g_ss_ring[k].bp);
        *p++ = '\n'; *p = 0;
        plat_serial_puts(line);
    }
    plat_serial_puts("[ring] stack at SS:SP\n");
    for (int i = 0; i < 24; i++) {
        u16 v = emu_rw(e, e->ss, (u16)(e->sp + i * 2));
        p = line;
        *p++ = 'S'; *p++ = 'P'; *p++ = '+'; p = put4(p, (unsigned)(i * 2));
        *p++ = ' '; p = put4(p, v);
        *p++ = ' '; *p++ = 's'; *p++ = 'e'; *p++ = 'g'; *p++ = '=';
        p = put4(p, (unsigned)emu_rw(e, v, 2));
        *p++ = ':'; p = put4(p, (unsigned)emu_rw(e, v, 0));
        *p++ = '\n'; *p = 0;
        plat_serial_puts(line);
    }
}

#ifdef UEFIDOS_HOST
static void trace_regs(Emu *e, u64 steps)
{
    FILE *f = fopen("build/limit_dump.txt", "a");
    if (!f) return;
    fprintf(f, "steps=%llu CS:IP=%04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X SP=%04X DS=%04X ES=%04X SS=%04X FL=%04X\n",
            (unsigned long long)steps, e->cs, e->ip, e->ax, e->bx, e->cx, e->dx,
            e->si, e->di, e->bp, e->sp, e->ds, e->es, e->ss, e->flags);
    fprintf(f, "bytes:");
    for (int i = 0; i < 32; i++) fprintf(f, " %02X", emu_rb(e, e->cs, (u16)(e->ip + i)));
    ring_dump(e, f);
    fprintf(f, "\n");
    fclose(f);
}
#else
static void trace_regs(Emu *e, u64 steps) { (void)e; (void)steps; }
#endif

#ifdef UEFIDOS_HOST
/* A program that starts executing out of segment 0000 is running garbage --
 * the interrupt vector table is data, not code.  In practice this means a
 * corrupted far pointer or stack (a real emulator bug far more often than a
 * program bug), so trap it and write the last 64 steps down: the ring shows
 * the call that went wrong. */
static void cs_trap(Emu *e, u64 steps)
{
    FILE *f = fopen("build/cs_trap.txt", "a");
    if (!f) return;
    fprintf(f, "TRAP: execution entered segment %04X at step %llu\n", e->cs, (unsigned long long)steps);
    fprintf(f, "CS:IP=%04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X SP=%04X DS=%04X ES=%04X SS=%04X FL=%04X\n",
            e->cs, e->ip, e->ax, e->bx, e->cx, e->dx, e->si, e->di, e->bp, e->sp, e->ds, e->es, e->ss, e->flags);
    fprintf(f, "stack around SS:SP (SS=%04X SP=%04X): ", e->ss, e->sp);
    for (int i = -4; i < 16; i++) {
        u16 off = (u16)(e->sp + i * 2);
        fprintf(f, " %04X:%04X=%04X", e->ss, off, emu_rw(e, e->ss, off));
    }
    fprintf(f, "\n");
    /* The interrupt table is the usual explanation for a wild jump: either a
     * handler was installed with a garbage far pointer, or the table itself
     * was overwritten by a stray write.  Both are visible here. */
    fprintf(f, "IVT:");
    for (int v = 0; v < 0x30; v++) {
        u16 off = emu_rw(e, 0, (u16)(v * 4));
        u16 seg = emu_rw(e, 0, (u16)(v * 4 + 2));
        fprintf(f, " %02X=%04X:%04X", v, seg, off);
    }
    fprintf(f, "\n");
    ring_dump(e, f);
    fclose(f);
}
#else
static void cs_trap(Emu *e, u64 steps) { (void)e; (void)steps; }
#endif

#ifdef UEFIDOS_HOST
static void trace_step(Emu *e, u64 steps)
{
    static FILE *f = NULL;
    static long left = -1;
    static int win_on = -1;
    static u32 win_cs = 0, win_lo = 0, win_hi = 0xFFFF;
    if (left < 0) {
        const char *s = getenv("UEFIDOS_TRACE_STEPS");
        const char *w = getenv("UEFIDOS_TRACE_WINDOW");
        left = s ? atol(s) : 0;
        win_on = 0;
        if (w) {
            unsigned a = 0, b = 0, c = 0;
            if (sscanf(w, "%x:%x-%x", &c, &a, &b) == 3) { win_cs = c; win_lo = a; win_hi = b; win_on = 1; }
            else if (sscanf(w, "%x-%x", &a, &b) == 2) { win_lo = a; win_hi = b; win_on = 1; }
        }
        if (left || win_on) f = fopen("build/step_trace.txt", "w");
    }
    /* UEFIDOS_DUMP_AT=CS:IP: snapshot the low 640 KB the first time execution
       reaches that address (UEFIDOS_DUMP_AT_FILE names the file, default
       build/mem_at.bin).  This is how a real-DOS pmemsave taken at the same
       checkpoint is compared against ours. */
    {
        static int at_on = -1, at_done = 0;
        static u32 at_cs = 0, at_ip = 0;
        if (at_on < 0) {
            const char *a = getenv("UEFIDOS_DUMP_AT");
            at_on = 0;
            if (a && sscanf(a, "%x:%x", &at_cs, &at_ip) == 2) at_on = 1;
        }
        if (at_on && !at_done && e->cs == (u16)at_cs && (e->ip & 0xFFFF) == at_ip) {
            const char *p = getenv("UEFIDOS_DUMP_AT_FILE");
            const char *q = (p && *p) ? p : "build/mem_at.bin";
            FILE *df = fopen(q, "wb");
            at_done = 1;
            if (df) {
                /* 1 MB, not 640 KB: the kernel keeps cells at F000:DCxx and the
                   real-DOS reference dumps cover the whole first megabyte. */
                size_t n = e->ram_size < 0x100000u ? (size_t)e->ram_size : 0x100000u;
                fwrite(e->mem, 1, n, df);
                fclose(df);
                fprintf(stderr, "[dump-at] %04X:%04X step %llu -> %s  SP=%04X:%04X DS=%04X ES=%04X SS=%04X\n",
                        (unsigned)e->cs, (unsigned)(e->ip & 0xFFFF), (unsigned long long)steps, q,
                        (unsigned)e->ss, (unsigned)e->sp, (unsigned)e->ds, (unsigned)e->es, (unsigned)e->ss);
                fflush(stderr);
            }
        }
    }
    if (!f) return;
    if (win_on) {
        if (!((win_cs == 0 || e->cs == win_cs) && e->ip >= win_lo && e->ip <= win_hi)) return;
    } else {
        if (left <= 0) return;
        left--;
    }
    fprintf(f, "%6llu %04X:%04X AX=%04X BX=%04X CX=%04X DX=%04X SI=%04X DI=%04X BP=%04X SP=%04X DS=%04X ES=%04X SS=%04X  %02X %02X %02X\n",
            (unsigned long long)steps, e->cs, e->ip, e->ax, e->bx, e->cx, e->dx, e->si, e->di, e->bp, e->sp, e->ds, e->es, e->ss,
            emu_rb(e, e->cs, e->ip), emu_rb(e, e->cs, (u16)(e->ip + 1)), emu_rb(e, e->cs, (u16)(e->ip + 2)));
    fflush(f);
}
#else
static void trace_step(Emu *e, u64 steps) { (void)e; (void)steps; }
#endif

static u64 step_budget(void)
{
#ifdef UEFIDOS_HOST
    static u64 lim = 0;
    if (!lim) {
        const char *s = getenv("UEFIDOS_MAX_STEPS");
        lim = s ? (u64)strtoull(s, 0, 10) : 200000000ull;
        if (!lim) lim = 200000000ull;
    }
    return lim;
#else
    /* A real PC has no instruction quota: an operating system that boots and
     * then sits idle (Windows 1.x, which busy-polls its own message loop and
     * never HLTs) must not be killed for it.  The old 200M ceiling ended every
     * Windows session after a few minutes with "program exceeded instruction
     * limit", which the user then saw as Windows quitting by itself.  Keep a
     * finite value only so a truly runaway guest still stops eventually. */
    return UEFIDOS_UEFI_STEP_LIMIT;
#endif
}

#ifdef UEFIDOS_HOST
/* UEFIDOS_DUMP_VRAM=1: write the emulated 80x25 text screen to
 * build/vram_dump.txt with a column ruler, for exact comparison with a
 * reference screenshot. */
static void dump_vram(Emu *e)
{
    static int on = -1;
    FILE *f;
    if (on < 0) on = getenv("UEFIDOS_DUMP_VRAM") ? 1 : 0;
    if (!on) return;
    f = fopen("build/vram_dump.txt", "w");
    if (!f) return;
    fprintf(f, "     ");
    for (int x = 0; x < 80; x++) fprintf(f, "%d", x % 10);
    fprintf(f, "\n");
    for (int y = 0; y < 25; y++) {
        fprintf(f, "%3d| ", y);
        for (int x = 0; x < 80; x++) {
            u8 ch = emu_rb(e, 0xB800, (u16)((y * 80 + x) * 2));
            if (ch < 32 || ch > 126) ch = ch ? '.' : ' ';
            fputc(ch, f);
        }
        fprintf(f, " |\n");
    }
    fclose(f);
}
#else
static void dump_vram(Emu *e) { (void)e; }
#endif

/* ------------------------------------------------------------------ */
/* hardware interrupts (IRQ0 timer, IRQ1 keyboard)                     */
/* ------------------------------------------------------------------ */
/* 1 when the vector still points at UEFI-DOS' own stub/handler, i.e. the guest
 * did not install a handler of its own. */
static int vector_is_ours(Emu *e, int n)
{
    u16 off = emu_rw(e, 0, (u16)(n * 4));
    u16 seg = emu_rw(e, 0, (u16)(n * 4 + 2));
    /* unhooked vectors point at the IRET stub (F000:FFE0), hooked ones at a
     * per-vector trampoline, and the two hardware vectors at our BIOS-style
     * IRQ stubs: either way the guest installed nothing */
    if (seg == MAGIC_SEG && (off == STUB_OFF || off == MAGIC_OFF)) return 1;
    if (seg == MAGIC_SEG && (off == BIOS_IRQ8_OFF || off == BIOS_IRQ9_OFF)) return 1;
    if (hooked_int(n) && seg == TRAMP_SEG && off == TRAMP_SLOT(n)) return 1;
    return 0;
}

/* 1 when the vector points at UEFI-DOS' BIOS-style IRQ stub.  Delivery must then
 * happen too -- from "ours" alone you cannot tell a do-nothing IRET stub (no
 * point in delivering) from a real handler (the stub bumps the tick count, chains
 * INT 1Ch and sends EOI), and Windows 1.x hooks exactly that chain. */
static int vector_is_bios_irq(Emu *e, int n)
{
    u16 off = emu_rw(e, 0, (u16)(n * 4));
    u16 seg = emu_rw(e, 0, (u16)(n * 4 + 2));
    return seg == MAGIC_SEG && (off == BIOS_IRQ8_OFF || off == BIOS_IRQ9_OFF);
}

/* Deliver hardware-style: push FLAGS:CS:IP and jump to the guest handler.  The
 * loop closes it again when the handler's IRET lands back on the saved point. */
static int inject_irq(Emu *e, int vec)
{
    u16 off = emu_rw(e, 0, (u16)(vec * 4));
    u16 seg = emu_rw(e, 0, (u16)(vec * 4 + 2));
    if (!seg) return 0;
#ifdef UEFIDOS_HOST
    {
        static int on = -1;
        if (on < 0) on = getenv("UEFIDOS_TRACE_IRQ") ? 1 : 0;
        if (on)
            fprintf(stderr, "[irq] vec=%02X depth=%d from %04X:%04X to %04X:%04X\n",
                    (unsigned)vec, (int)e->irq_depth, e->cs, e->ip, seg, off);
    }
#endif
    e->irq_ip = (u16)e->eip;
    e->irq_cs = e->cs;
    e->irq_sp = (u16)e->esp;
    e->irq_ss = e->ss;
    pushv(e, e->eflags, 16);
    push16(e, e->cs);
    push16(e, (u16)e->eip);
    /* Remember where the frame sits.  An IRET only ends *this* interrupt when it
     * pops exactly this frame: a chained handler (Windows chains itself to the
     * BIOS INT 8 stub) returns through its own IRET first, and clearing the
     * depth there would let a second interrupt nest inside the guest handler. */
    e->irq_frame_ss = e->ss;
    e->irq_frame_sp = (u16)e->esp;
    /* Mark the request in service, exactly like an 8259A does before it hands
     * the vector to the CPU: the guest ISR reads this back through OCW3. */
    if (vec >= 0 && vec < 8) g_pic_isr = (u8)(g_pic_isr | (1u << vec));
    else if (vec >= 8 && vec < 16) g_pic_isr = (u8)(g_pic_isr | 0x04);  /* via IRQ2 */
    set_cs_ip(e, seg, off);
    e->irq_depth++;
    e->irq_steps = 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* INT 33h mouse: host pointer -> guest driver state                   */
/* ------------------------------------------------------------------ */
static void mouse_clamp(Emu *e)
{
    if (e->mouse_x < e->mouse_minx) e->mouse_x = e->mouse_minx;
    if (e->mouse_x > e->mouse_maxx) e->mouse_x = e->mouse_maxx;
    if (e->mouse_y < e->mouse_miny) e->mouse_y = e->mouse_miny;
    if (e->mouse_y > e->mouse_maxy) e->mouse_y = e->mouse_maxy;
}

int emu_mouse_available(void)
{
    static int cached = -1;
    if (cached < 0) cached = plat_mouse_present() ? 1 : 0;
    return cached;
}

/* Called from the instruction loop: samples the host pointer and turns it into
 * driver state plus the pending-event mask that AX=000Ch clients ask for. */
void emu_mouse_pump(Emu *e)
{
    int dx = 0, dy = 0, buttons = 0;
    if (!emu_mouse_available()) return;
    if (!plat_mouse_poll(&dx, &dy, &buttons)) return;
    if (dx || dy) {
        e->mouse_x += dx;
        e->mouse_y += dy;
        mouse_clamp(e);
        e->mouse_dx += dx;
        e->mouse_dy += dy;
        e->mouse_pending_events |= 0x01;        /* motion */
        g_video_dirty = 1;
        g_input_seq++;
    }
    for (int b = 0; b < 3; b++) {
        int bit = 1 << b;
        int was = (e->mouse_buttons & bit) != 0;
        int now = (buttons & bit) != 0;
        if (was == now) continue;
        g_input_seq++;
        if (now) {
            /* Event bits in the layout every mouse driver documents:
             * 0 = moved, 1/2 = left press/release, 3/4 = right press/release,
             * 5/6 = middle.  The old code used 2+2*b / 3+2*b, i.e. it reported
             * a left *release* where a driver reads a left press. */
            e->mouse_press[b]++;
            e->mouse_pending_events |= 1 << (1 + 2 * b);
        } else {
            e->mouse_release[b]++;
            e->mouse_pending_events |= 1 << (2 + 2 * b);
        }
        g_video_dirty = 1;
    }
    /* A Windows 1.x driver polls the InPort card from its IRQ5 handler, so the
     * card has to raise one interrupt per packet: accumulate the motion here and
     * let the handler read it out of the nibble registers.  Windows' CGA mouse
     * scaling multiplies the reported delta by 4, so the card reports a quarter
     * of the host delta (the remainder is carried, not dropped). */
    if (g_bus_ctrl) {
        int rx = 0, ry = 0;
        int scx = bus_scale(0), scy = bus_scale(1);
        if (dx || dy) {
            g_bus_acc_x += dx;
            g_bus_acc_y += dy;
            rx = g_bus_acc_x / scx;
            ry = g_bus_acc_y / scy;
            g_bus_acc_x -= rx * scx;
            g_bus_acc_y -= ry * scy;
        }
        /* A button on its own has to travel as movement.  Windows 1.x's mouse
         * driver builds its event word from the packet (bit 0 = "moved" is
         * set only when X or Y is non-zero, bits 1-4 = left/right press and
         * release) and the Windows side of the driver drops a packet whose
         * moved bit is clear -- it never looks at the button bits.  Clicks
         * therefore did nothing while the pointer moved perfectly.  Sending
         * one count with the button fixes that; the sign follows the
         * transition (press +1, release -1) so the two packets of a click
         * cancel exactly and the pointer does not creep.  One count is two
         * pixels on the 640x200 screen, i.e. it is taken out again by the
         * matching release before anyone sees it. */
        if (e->mouse_buttons != buttons && !rx && !ry) {
            int pressed = buttons & ~e->mouse_buttons & 0x07;
            rx = pressed ? 1 : -1;
        }
        if (rx || ry || e->mouse_buttons != buttons) {
            int nx = g_bus_dx + rx, ny = g_bus_dy + ry;
            if (nx > 127) nx = 127;
            if (nx < -128) nx = -128;
            if (ny > 127) ny = 127;
            if (ny < -128) ny = -128;
            g_bus_dx = nx;
            g_bus_dy = ny;
            e->bus_irq_pending = 1;
#ifdef UEFIDOS_HOST
            if (trace_mouse_env())
                fprintf(stderr, "[mouse] card dx=%d dy=%d btn=%d irq5=1\n",
                        rx, ry, buttons);
#endif
            bus_trace(e, "irq", 0x23C, 0xFF);
        }
    }
    e->mouse_buttons = buttons;
}

/* Callback bookkeeping for the mouse diagnosis: how many events the emulated
 * driver actually delivered to a client routine, and how many it had to hold
 * back because the guest was in protected mode (a real-mode far call cannot be
 * pushed there).  Printed once at session end with UEFIDOS_TRACE_MOUSE=1. */
static unsigned long g_mouse_cb_delivered;
static unsigned long g_mouse_cb_pe;

/* The handler registered with INT 33h AX=000Ch is a far procedure that returns
 * with RETF.  A frame is pushed here and the instruction loop notices the exact
 * return (CS:IP:SS:SP all back where they were) to close the callback again. */
static void mouse_inject(Emu *e)
{
    /* Two ways a client can ask for a callback: AX=000Ch (documented event
     * mask, stored in mouse_handler_*) and AX=0014h (8.x "exchange user
     * routines", stored in mouse_user_*).  The 14h routine wins when present.
     * A real-mode far call cannot be pushed while the guest sits in protected
     * mode, so those events stay pending until it comes back to real mode. */
    u16 hoff = e->mouse_user_off ? e->mouse_user_off : e->mouse_handler_off;
    u16 hseg = e->mouse_user_off ? e->mouse_user_seg : e->mouse_handler_seg;
    u16 hmask = e->mouse_user_off
                    ? (e->mouse_user_mask ? e->mouse_user_mask : 0x7F)
                    : (e->mouse_mask ? e->mouse_mask : 0x7F);
    u16 mask = (u16)(e->mouse_pending_events & hmask);
    if (!mask) {
        e->mouse_pending_events = 0;
        return;
    }
    if (!hoff || (e->cr0 & CR0_PE)) {
        if (hoff && (e->cr0 & CR0_PE)) g_mouse_cb_pe++;
        e->mouse_pending_events = 0;
        return;
    }
    e->mouse_cb_ip = (u16)e->eip;
    e->mouse_cb_cs = e->cs;
    e->mouse_cb_sp = (u16)e->esp;
    e->mouse_cb_ss = e->ss;
    push16(e, e->cs);                  /* RETF target */
    push16(e, (u16)e->eip);
    set_cs_ip(e, hseg, hoff);
    g_mouse_cb_delivered++;
    e->ax = mask;
    e->bx = (u16)e->mouse_buttons;
    e->cx = (u16)e->mouse_x;
    e->dx = (u16)e->mouse_y;
    e->si = (u16)e->mouse_dx;          /* motion since the last callback */
    e->di = (u16)e->mouse_dy;
    e->mouse_pending_events = 0;
    e->mouse_dx = 0;
    e->mouse_dy = 0;
    e->mouse_cb_active = 1;
}

int emu_run(Emu *e)
{
    u64 steps = 0;
    u64 limit = step_budget();
    u64 total = 0;              /* never reset by keystrokes (host hard cap) */
    u64 hard = 0;
#ifdef UEFIDOS_HOST
    {
        const char *s = getenv("UEFIDOS_HARD_STEPS");
        hard = s ? (u64)strtoull(s, 0, 10) : 0;
    }
#endif
    u32 input_seen = g_input_seq;
#ifdef UEFIDOS_HOST
    if (!g_ring_trace && ring_trace_env()) g_ring_trace = 1;
#endif
    while (!e->halted && !g_plat_shutdown_requested) {
        trace_step(e, steps);
        if (g_ring_trace) ring_note(e);
        if (!e->mouse_cb_active && e->mouse_pending_events) mouse_inject(e);
        step(e);
        if (e->mouse_cb_active && e->cs == e->mouse_cb_cs && e->eip == (u32)e->mouse_cb_ip &&
            e->ss == e->mouse_cb_ss && (u16)e->esp == e->mouse_cb_sp)
            e->mouse_cb_active = 0;
        steps++;
        total++;
        /* The high memory area is legitimate executable memory: Windows/286
         * asks XMS for the HMA, copies its kernel there and calls it at
         * FFFE:xxxx (linear 10BF3B), which is exactly what a real 286 does
         * with A20 open.  The runaway-execution trap stays for every other
         * segment that is not RAM. */
        int hma_code = (e->cs >= 0xFFF0u) && e->a20_on && emu_xms_hma_claimed();
        if (!(e->cr0 & CR0_PE) && !hma_code &&
            (e->cs < 0x10 || (e->cs >= 0xA000 && e->cs != 0xF000))) {
            cs_trap(e, total);
            e->halted = 1;
            e->exit_code = 0xFE;
            emu_halt_note(e, "segment trap");
            break;
        }
#ifdef UEFIDOS_HOST
        if (lowmem_watch_env() && (e->mem[0] != 0x00 || e->mem[1] != 0x01 ||
                                   e->mem[2] != 0x00 || e->mem[3] != 0xF0)) {
            fprintf(stderr, "\n[lowmem-hit] IVT[0]=%02X%02X%02X%02X after step %llu at %04X:%04X\n",
                    e->mem[0], e->mem[1], e->mem[2], e->mem[3],
                    (unsigned long long)total, e->cs, (u16)e->eip);
            cs_trap(e, total);
            e->halted = 1;
            e->exit_code = 0xFD;
            emu_halt_note(e, "low memory overwritten");
            break;
        }
#endif
        /* Frame pacing is wall-clock, not step-count.  Windows 1.x never
         * halts: its idle loop runs ~1.9M instructions per second, so flushing
         * only every 256K steps updated the screen about every 140 ms -- the
         * pointer visibly lagged the hand.  video_flush() throttles itself to
         * ~33 fps and skips frames when nothing changed. */
        if (g_video_dirty && (steps & 0x3FFull) == 0) { video_flush(e); }
        if (g_perf_log && (total & 0x1FFFFFull) == 0) {
            u64 ms = plat_ticks_ms();
            u64 ips = ms ? (total * 1000u) / ms : 0;
            plat_serial_puts("[perf] steps=");
            plat_serial_hex("", total);
            plat_serial_hex(" ms=", ms);
            plat_serial_hex(" ips=", ips);
            plat_serial_hex(" frames=", g_flush_count);
            plat_serial_puts("\n");
        }
        if ((total & 0x3FFFFull) == 0) dump_vram(e);   /* steps resets on keys */
        if ((steps & 0x3FFull) == 0) {
            emu_kbd_pump(e);
            /* The pointer is polled on wall-clock time, not on a step count.
             * Under a real UEFI every poll is a firmware call that walks the
             * USB stack; asking it 40000 times a second (what "every 1024
             * steps" becomes on a fast host) cost a third of the machine, and
             * the fraction moved with the firmware -- which is exactly the kind
             * of noise that makes a benchmark unrepeatable.  Once every 2 ms is
             * more than a mouse can use. */
            {
                u32 mnow = plat_ticks_ms();
                if ((u32)(mnow - g_mouse_pump_ms) >= 2) {
                    g_mouse_pump_ms = mnow;
                    emu_mouse_pump(e);
                }
            }
            /* Under a real UEFI the firmware only moves input packets out of its
             * drivers when its own events get dispatched (Stall/WaitForEvent at
             * TPL_APPLICATION).  Without this the guest sees a frozen keyboard
             * and a pointer that never moves, however much the user moves the
             * mouse.  The host build makes this a no-op. */
            {
                u32 now = plat_ticks_ms();
                /* 8 ms of pumping cost 1 ms of Stall each time, i.e. ~12% of
                 * the whole machine.  16 ms halves that and is still far below
                 * what a human notices on the keyboard. */
                if ((u32)(now - g_fw_pump_ms) >= 16) {
                    g_fw_pump_ms = now;
                    plat_pump_events();
                }
                timer_pace(total, now);
                cpu_throttle(total, (u32)now);
                pit_sample((u32)now);
#ifdef UEFIDOS_HOST
                force_cell(e);
#endif
            }
        }
        /* IRQ0 (timer, 18.2 Hz) and IRQ1 (keyboard) go to the guest's own
         * handlers when it installed some; interrupts stay masked while the
         * guest keeps IF clear, exactly like the hardware would */
        if ((steps & 0xFFFull) == 0 && !(e->cr0 & CR0_PE)) {
            /* The BIOS tick counter at 0040:006C belongs to the GUEST.  Our
             * INT 8 stub (MAGIC_SEG:BIOS_IRQ8_OFF) increments it on every tick
             * exactly like a real BIOS, and Windows 1.x additionally keeps its
             * own time base in that same dword -- its kernel writes all four
             * bytes from its timer code.
             *
             * The emulator used to rewrite the dword from e->bios_ticks every
             * 4096 steps as well.  Three writers, one location, and ours was by
             * far the most frequent: Windows set its time base, and a few
             * thousand instructions later it read back a smaller number, took it
             * for time running backwards and restarted its one-second window.
             * Timer messages therefore never became due, and the Clock applet
             * drew its face once and then sat there with the hands wherever they
             * were -- which on real hardware looks exactly like a freeze.  The
             * emulator only reads this location now (INT 1Ah AH=00). */
            if (e->irq_depth && e->cs == e->irq_cs && (u16)e->eip == e->irq_ip &&
                e->ss == e->irq_ss && (u16)e->esp == e->irq_sp)
                e->irq_depth = 0;
        }
        /* Interrupt delivery is sampled far more often than the tick rewrite: a
         * guest that keeps IF clear for most of its work (a DOS kernel does) only
         * opens a window of a few instructions, and sampling every 4096 steps
         * misses it -- which looked like "the guest never gets timer ticks". */
        if ((steps & 0x3Full) == 0 && !(e->cr0 & CR0_PE)) {
            /* Watchdog: a handler that never returns through IRET (a stub that
             * ends with RETF 2, or one that never returns at all) must not latch
             * irq_depth and starve the guest of every further interrupt. */
            if (e->irq_depth) {
                e->irq_steps += 0x40u;
                if (e->irq_steps > 0x30000u) e->irq_depth = 0;
            }
#ifdef UEFIDOS_HOST
            if (e->irq_depth && (u32)(total - e->irq_last_tick_ms) >= (u32)timer_period_steps()) {
                static int held = 0;
                static int told = 0;
                held++;
                if (!told && getenv("UEFIDOS_TRACE_IRQ")) {
                    fprintf(stderr, "[irq] tick held back: guest handler still open at %04X:%04X depth=%d (count %d)\n",
                            e->cs, (u16)e->eip, (int)e->irq_depth, held);
                    told = held > 400;
                }
            }
#endif
            if ((e->eflags & F_IF) && e->irq_depth == 0 && !e->wrote_ss) {
                /* The tick rate is real time (18.2 Hz, see timer_pace()); the
                 * step period it works out is what triggers the interrupt here,
                 * so the tick still lands between two instructions. */
                u32 period = (u32)timer_period_steps();
                int delivered = 0;
                if ((u32)(total - e->irq_last_tick_ms) >= period) {
                    e->irq_last_tick_ms = (u32)total;
                    e->bios_ticks++;          /* 0040:006C counts them even when
                                               * nobody hooked INT 8 */
                    /* the BIOS-style stub is a real handler, so "ours" must not
                     * suppress delivery: it bumps 0040:006C, chains INT 1Ch and
                     * EOIs, which is what a hooking program is waiting for */
                    if (!vector_is_ours(e, 8) || vector_is_bios_irq(e, 8)) {
                        inject_irq(e, 8);
                        delivered = 1;
                    }
                }
                /* Only ONE interrupt per sample.  The CPU takes an interrupt at
                 * an instruction boundary and then runs the handler; delivering
                 * a second one in the same sample pushes a frame on top of the
                 * handler's *first few instructions*, i.e. a nested interrupt the
                 * handler never sees coming.  Windows 1.x's ISR switches to its
                 * own stack a few instructions in (it saves SS:SP in a single word
                 * at cs:[0238]/[023a]) and a mouse interrupt landing there
                 * corrupts that stack -- which surfaced minutes later as a false
                 * "FatalExit code = stack overflow".  A pending keyboard/mouse
                 * packet now waits for the next sample, exactly like hardware
                 * waiting for the handler to finish (it is still pending, so
                 * nothing is lost). */
                /* A pending packet is only consumed once it is actually
                 * delivered.  The old code cleared the flag first and then
                 * skipped the injection when this sample had already delivered
                 * the timer tick, so a mouse packet could be lost outright --
                 * and a lost packet is not just a lost movement: the button
                 * state is read out of the card when the driver acknowledges
                 * the packet, so a dropped press/release packet means Windows
                 * never sees the click at all (double-click did nothing). */
                if (e->kbd_irq_pending) {
                    if (vector_is_ours(e, 9)) {
                        e->kbd_irq_pending = 0;     /* no guest handler hooked */
                        e->kbd_qh = e->kbd_qt;      /* drop whatever was queued */
                    } else if (!delivered) {
                        /* Latch ONE byte per IRQ1 so the make code and its
                         * break code arrive as two separate interrupts, the way
                         * the hardware delivers them.  The second one stays
                         * pending until the guest has EOId the first (the 8259
                         * holds it), which is what keeps them in order. */
                        if (e->kbd_qh != e->kbd_qt) {
                            e->kbd_irq_scan = e->kbd_q[e->kbd_qh];
                            e->kbd_qh = (u8)((e->kbd_qh + 1) & 7);
                            e->kbd_out_valid = 1;
                        }
                        e->kbd_irq_pending = (e->kbd_qh != e->kbd_qt);
#ifdef UEFIDOS_HOST
                        if (trace_kbd_env())
                            fprintf(stderr, "[kbd] irq1 latch=%02X queued=%d\n",
                                    e->kbd_irq_scan, e->kbd_irq_pending);
#endif
                        inject_irq(e, 9);
                        delivered = 1;
                    }
                }
                if (e->bus_irq_pending) {
                    if (vector_is_ours(e, 0x0D)) {
                        e->bus_irq_pending = 0;     /* driver has not hooked IRQ5 yet */
                    } else if (!delivered) {
                        e->bus_irq_pending = 0;
#ifdef UEFIDOS_HOST
                        if (trace_mouse_env())
                            fprintf(stderr, "[mouse] irq5 -> %04X:%04X\n",
                                    emu_rw(e, 0, 0x0D * 4 + 2), emu_rw(e, 0, 0x0D * 4));
#endif
                        bus_trace(e, "irq", 0x23D, 0x0D);
                        g_card_irq++;
                        inject_irq(e, 0x0D);
                        delivered = 1;
                    }
                }
            }
        }
#ifdef UEFIDOS_HOST
        {
            static int dbg = -1;
            if (dbg < 0) dbg = getenv("UEFIDOS_TRACE_IRQ") ? 1 : 0;
            if (dbg && (steps & 0x7FFFFull) == 0)
                fprintf(stderr,
                        "[irqdbg] step=%lu IF=%d depth=%d ours8=%d ivt8=%04X:%04X pe=%d\n",
                        (unsigned long)total, (e->eflags & F_IF) ? 1 : 0,
                        (int)e->irq_depth, vector_is_ours(e, 8), emu_rw(e, 0, 0x20),
                        emu_rw(e, 0, 0x22), (e->cr0 & CR0_PE) ? 1 : 0);
        }
#endif
        /* an interactive program that is receiving input (keys OR mouse) is
         * alive, not stuck: refill its instruction budget so it can never be
         * killed while the user is working.  A mouse-driven session such as
         * Windows 1.x never sees a keystroke, which is why refilling on keys
         * alone still ended the session when the quota ran out. */
        if (g_input_seq != input_seen) { input_seen = g_input_seq; steps = 0; }
        if (steps > limit || (hard && total > hard)) {
            trace_regs(e, steps);
            /* UEFIDOS_HALT_BYTES=n (host only): dump n bytes around CS:IP when
             * the step budget runs out.  A guest that spins forever leaves
             * nothing else behind, and a spin is exactly what "the clock stops"
             * looks like from outside -- this is how the loop gets found without
             * a debugger.  File offset 64 is CS:IP. */
#ifdef UEFIDOS_HOST
            {
                const char *bs = getenv("UEFIDOS_HALT_BYTES");
                if (bs && *bs) {
                    long n = atol(bs);
                    FILE *fp = fopen("build/halt_bytes.bin", "wb");
                    if (fp) {
                        u32 at = lin_of(e, e->cs, e->ip, 1) & MEM_MASK;
                        u32 start = (at > 64u) ? at - 64u : 0u;
                        long i;
                        fprintf(stderr, "[halt] %ld bytes from linear %05X (file 64 = CS:IP) "
                                        "cs=%04X ip=%04X ss=%04X sp=%04X ax=%04X bx=%04X\n",
                                n, start, e->cs, e->ip, e->ss, e->sp, e->ax, e->bx);
                        for (i = 0; i < n && start + (u32)i < e->ram_size; i++)
                            fputc(e->mem[start + (u32)i], fp);
                        fclose(fp);
                    }
                }
            }
#endif
            plat_puts("\nUEFI-DOS: program exceeded instruction limit; terminating\n");
            e->halted = 1;
            e->exit_code = 0xFF;
            emu_halt_note(e, "instruction limit reached");
            break;
        }
    }
    video_flush_force(e);
    dump_vram(e);
#ifdef UEFIDOS_HOST
    /* UEFIDOS_DUMP_MEM=SEG:OFF:LEN (host only): write that slice of emulated RAM
     * to build/dump_mem.bin at the end of the run.  Guest memory at runtime is
     * not the file on disk -- a DOS extender or an overlay loader is free to
     * relocate the image while loading it (Windows 2.x moves 0x6D-byte blocks
     * around), so a routine found in a ring dump can only be understood by
     * disassembling the bytes the guest actually executed. */
    {
        const char *d = getenv("UEFIDOS_DUMP_MEM");
        if (d && *d) {
            unsigned long seg = 0, off = 0, len = 0;
            if (sscanf(d, "%lx:%lx:%lx", &seg, &off, &len) == 3 && len && len < 0x100000ul) {
                FILE *fp = fopen("build/dump_mem.bin", "wb");
                if (fp) {
                    unsigned long i;
                    fprintf(stderr, "[dump] %lu bytes from %04lX:%04lX\n", len, seg, off);
                    for (i = 0; i < len; i++) {
                        u32 a = (u32)(((seg + ((off + i) >> 4)) << 4) + ((off + i) & 0xF)) & MEM_MASK;
                        fputc(e->mem[a], fp);
                    }
                    fclose(fp);
                }
            }
        }
    }
#endif
#ifdef UEFIDOS_HOST
    {
        /* UEFIDOS_DUMP_MEM=<path>: write the low 640 KB as the program ends.
           Comparing this with a real-DOS pmemsave dump is how compatibility
           differences are located. */
    #ifdef UEFIDOS_HOST
    ega_dump_planes();
#endif
    const char *dm = getenv("UEFIDOS_DUMP_MEM");
        if (dm && *dm) {
            FILE *f = fopen(dm, "wb");
            if (f) {
                /* 1 MB, not 640 KB: the kernel keeps cells at F000:DCxx and the
                   real-DOS reference dumps cover the whole first megabyte. */
                size_t n = e->ram_size < 0x100000u ? (size_t)e->ram_size : 0x100000u;
                fwrite(e->mem, 1, n, f);
                fclose(f);
            }
        }
        if (getenv("UEFIDOS_TRACE_VID"))
            fprintf(stderr,
                    "[vid] reg in  3C0=%lu 3C1=%lu 3C4=%lu 3C5=%lu 3CE=%lu 3CF=%lu "
                    "3D4=%lu 3D5=%lu 3DA=%lu 3BA=%lu\n"
                    "[vid] reg out 3C0=%lu 3C1=%lu 3C4=%lu 3C5=%lu 3CE=%lu 3CF=%lu "
                    "3D4=%lu 3D5=%lu 3DA=%lu 3BA=%lu  crtc=%02X:%02X:%02X:%02X sr=%02X%02X%02X%02X%02X gc=%02X%02X%02X%02X%02X\n",
                    g_vreg_in[0], g_vreg_in[1], g_vreg_in[2], g_vreg_in[3],
                    g_vreg_in[4], g_vreg_in[5], g_vreg_in[6], g_vreg_in[7],
                    g_vreg_in[8], g_vreg_in[9],
                    g_vreg_out[0], g_vreg_out[1], g_vreg_out[2], g_vreg_out[3],
                    g_vreg_out[4], g_vreg_out[5], g_vreg_out[6], g_vreg_out[7],
                    g_vreg_out[8], g_vreg_out[9],
                    g_crtc_reg[0x11], g_crtc_reg[0x12], g_crtc_reg[0x13], g_crtc_reg[0x14],
                    g_ega_sr[0], g_ega_sr[1], g_ega_sr[2], g_ega_sr[3], g_ega_sr[4],
                    g_ega_gc[0], g_ega_gc[1], g_ega_gc[2], g_ega_gc[3], g_ega_gc[4]);
        if (trace_mouse_env())
            fprintf(stderr,
                    "[mouse] card i/o: in=%lu/%lu/%lu/%lu out=%lu/%lu/%lu/%lu irq5 delivered=%lu"
                    " pos=%d,%d buttons=%u show=%d",
                    g_card_in[0], g_card_in[1], g_card_in[2], g_card_in[3],
                    g_card_out[0], g_card_out[1], g_card_out[2], g_card_out[3],
                    g_card_irq, e->mouse_x, e->mouse_y, e->mouse_buttons,
                    e->mouse_show_count);
        if (trace_mouse_env())
            fprintf(stderr,
                    " cb=%lu cb_pe=%lu user=%04X:%04X 0ch=%04X:%04X ivt0D=%04X:%04X ours0D=%d ctrl=%02X latch=%02X\n",
                    g_mouse_cb_delivered, g_mouse_cb_pe,
                    e->mouse_user_seg, e->mouse_user_off,
                    e->mouse_handler_seg, e->mouse_handler_off,
                    emu_rw(e, 0, 0x0D * 4 + 2), emu_rw(e, 0, 0x0D * 4),
                    vector_is_ours(e, 0x0D), g_bus_ctrl, g_bus_read);
    }
#endif
    g_dos.last_error = 0;
    e->last_exit_code = (u16)e->exit_code;
    return e->exit_code;
}

/* ------------------------------------------------------------------ */
/* program search / reading shared by shell and EXEC                   */
/* ------------------------------------------------------------------ */
static int exists_dos_file(const char *p)
{
    u8 attr;
    if (dos_attr_get(p, &attr) != FAT_OK) return 0;
    return (attr & 0x10) == 0;
}

static int build_candidate(const char *base, const char *ext, char *out, int max)
{
    int n = (int)strlen(base);
    if (n + (ext ? (int)strlen(ext) : 0) + 1 > max) return 0;
    strcpy(out, base);
    if (ext) strcat(out, ext);
    return 1;
}

static int locate_program(const char *name, char *out, int outmax)
{
    const char *exts[3] = { "", ".COM", ".EXE" };
    int has_dot = strchr(name, '.') != NULL;
    int nexts = has_dot ? 1 : 3;
    char cand[DOS_MAX_PATH];
    for (int stage = 0; stage < 2; stage++) {
        char dirs[2][DOS_MAX_PATH];
        int ndirs = 0;
        if (stage == 0) {
            dirs[0][0] = 0; /* current directory: bare name */
            ndirs = 1;
        } else {
            const char *p = g_dos.path_env[0] ? g_dos.path_env : "";
            const char *start = p;
            while (*start && ndirs < 2) {
                const char *e = start;
                while (*e && *e != ';') e++;
                int n = (int)(e - start);
                if (n > 0 && n < DOS_MAX_PATH) {
                    memcpy(dirs[ndirs], start, (size_t)n);
                    dirs[ndirs][n] = 0;
                    ndirs++;
                }
                if (!*e) break;
                start = e + 1;
            }
        }
        for (int d = 0; d < ndirs; d++) {
            for (int k = 0; k < nexts; k++) {
                if (!build_candidate(name, exts[k], cand, sizeof(cand))) continue;
                char full[DOS_MAX_PATH];
                if (dirs[d][0]) {
                    strcpy(full, dirs[d]);
                    strcat(full, "\\");
                    strcat(full, cand);
                } else {
                    strcpy(full, cand);
                }
                if (exists_dos_file(full)) {
                    strncpy(out, full, (size_t)(outmax - 1));
                    out[outmax - 1] = 0;
                    return 0;
                }
            }
        }
    }
    return -1;
}

static int read_program(const char *path, u8 **img_out, u32 *size_out)
{
    int h;
    int rc = dos_open(path, 0, &h);
    if (rc != FAT_OK) return rc;
    u32 size = g_dos.handles[h].size;
    /* A DOS program can be much larger than the 640 KB it loads into: the file
     * itself only has to fit in RAM because it is read whole.  0.10.0 capped
     * this at 400 KB, which rejected DOOM.EXE (523 KB) and SETUP.EXE. */
    if (size == 0 || size > 8u * 1024u * 1024u) {
        dos_close(h);
        return FAT_EINVAL;
    }
    u8 *img = (u8 *)plat_alloc(size);
    if (!img) {
        dos_close(h);
        return FAT_ENOSPC;
    }
    u32 got = 0;
    rc = dos_read(h, img, size, &got);
    dos_close(h);
    if (rc != FAT_OK || got != size) {
        plat_free(img);
        return rc != FAT_OK ? rc : FAT_EIO;
    }
    *img_out = img;
    *size_out = size;
    return FAT_OK;
}

int emu_shell_exec(const char *name, const char *args)
{
    char found[DOS_MAX_PATH];
    if (locate_program(name, found, sizeof(found))) {
        plat_puts(name);
        plat_puts(": Bad command or file name\n");
        return FAT_ENOENT;
    }
    u8 *img = NULL;
    u32 size = 0;
    int rc = read_program(found, &img, &size);
    if (rc != FAT_OK) {
        plat_puts(found);
        plat_puts(": cannot read program\n");
        return rc;
    }
    Emu *e = (Emu *)plat_alloc(sizeof(Emu));
    if (!e) { plat_free(img); return FAT_ENOSPC; }
    if (emu_init(e)) { plat_free(img); plat_free(e); return FAT_ENOSPC; }
    strncpy(g_prog_path, found, sizeof(g_prog_path) - 1);
    g_prog_path[sizeof(g_prog_path) - 1] = 0;
    u16 psp_seg = 0x0D00;
#ifdef UEFIDOS_HOST
    {
        const char *ps = getenv("UEFIDOS_PSP_SEG");
        if (ps) { unsigned long v = strtoul(ps, 0, 0); if (v) psp_seg = (u16)v; }
    }
#endif
    if (load_program_at(e, psp_seg, img, size, args)) {
        plat_free(img);
        emu_free(e);
        plat_free(e);
        plat_puts(found);
        plat_puts(": program too large or bad format\n");
        return FAT_EINVAL;
    }
    plat_free(img);
    emu_run(e);
    emu_free(e);
    plat_free(e);
    return FAT_OK;
}

/* ------------------------------------------------------------------ */
/* EXEC (INT 21h AH=4Bh)                                               */
/* ------------------------------------------------------------------ */
static int g_exec_depth = 0;

int emu_exec_program_ex(Emu *e, const char *prog, const char *args, const u8 *tail128)
{
    char path[DOS_MAX_PATH];
    if (locate_program(prog, path, sizeof(path))) return -1;
    strncpy(g_prog_path, path, sizeof(g_prog_path) - 1);
    g_prog_path[sizeof(g_prog_path) - 1] = 0;
    u8 *img = NULL;
    u32 size = 0;
    int rc = read_program(path, &img, &size);
    if (rc != FAT_OK) return (rc == FAT_ENOENT) ? -1 : -2;
    int depth = g_exec_depth;
    if (depth > 7) {
        plat_free(img);
        return -2;
    }
    /* DOS gives the child the first free block above the caller, so put the new
     * PSP right after the caller's own block (the caller normally shrinks its
     * block with AH=4Ah before an EXEC, exactly like WIN.COM does).  Programs
     * that walk the arena see the same layout a real DOS produces; the old
     * fixed 2000h:0010h address made real-mode Windows 1.x place its own module
     * header inside its loaded image. */
    u16 psp = (u16)(0x2000 + 0x1000 * depth);
    if (g_dos.mem_base && depth == 0) {
        u16 caller_block = (u16)(g_dos.mem_base + 1);
        u16 caller_size = emu_rw(e, g_dos.mem_base, 3);
        u32 cand = (u32)caller_block + (u32)caller_size + 1u;
        if ((cand & 1u) && cand + 1 < (u32)DOS_MEM_TOP) cand++;
        /* the image plus its PSP has to fit below the top of memory */
        u32 need = 0x10u + ((u32)size + 15u) / 16u + 0x100u;
        if (cand > (u32)caller_block && cand + need < (u32)DOS_MEM_TOP) psp = (u16)cand;
    }
#ifdef UEFIDOS_HOST
    /* Experiment knob: place the child flush against the top of memory, which is
     * where the real-mode Windows 1.x kernel ends up running (its startup code
     * copies the image to top - image_paras and switches its stack to image_seg
     * - 1).  Tests whether a program cares where DOS put it. */
    if (depth == 0 && getenv("UEFIDOS_EXEC_HIGH")) {
        u32 paras = ((u32)size + 15u) / 16u;
        if (paras + 0x30u < (u32)DOS_MEM_TOP) psp = (u16)((u32)DOS_MEM_TOP - paras - 0x20u);
    }
#endif

    /* snapshot the parent context; the child runs in a new segment */
    Emu saved;
    memcpy(&saved, e, sizeof(Emu));
    u16 s_dta_seg = g_dos.dta_seg, s_dta_off = g_dos.dta_off;
    u16 s_mem_base = g_dos.mem_base, s_mem_top = g_dos.mem_top;
    u16 s_psp = g_dos.psp_seg;
    dos_handle s_handles[DOS_HANDLE_MAX];
    memcpy(s_handles, g_dos.handles, sizeof(s_handles));

    g_exec_depth++;
    int lr = load_program_at_ex(e, psp, img, size, args, tail128);
    plat_free(img);
    if (lr) {
        g_exec_depth--;
        return -2;
    }
    g_dos.dta_seg = psp;
    g_dos.dta_off = 0x80;
    e->halted = 0;
    e->exit_code = 0;
    emu_run(e);
    int code = e->exit_code;

    memcpy(e, &saved, sizeof(Emu));
    g_dos.dta_seg = s_dta_seg;
    g_dos.dta_off = s_dta_off;
    g_dos.mem_base = s_mem_base;
    g_dos.mem_top = s_mem_top;
    g_dos.psp_seg = s_psp;
    memcpy(g_dos.handles, s_handles, sizeof(s_handles));
    g_exec_depth--;
    /* A program can exit while the real display is still in a graphics mode:
     * Windows 1.x leaves its display driver set, and AUTOBANCH's last graphics
     * test leaves mode 13h behind.  Nobody else puts the panel back -- the
     * parent shell's own gfx_w was never set -- so the shell then paints its
     * 80x25 text into that little picture.  Restore the boot console mode here,
     * once, at the boundary. */
    plat_video_text();
    return code;
}

int emu_exec_program(Emu *e, const char *prog, const char *args)
{
    return emu_exec_program_ex(e, prog, args, NULL);
}
