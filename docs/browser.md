# BROWSE.EXE -- a browser, and the honest answer about Chrome

This is the document for the browser experiment: what was built, how to run it,
what it deliberately refuses to render, and why "port Google Chrome to Windows
1.04" is not a port at all but a category error. The last section is the part
worth reading twice.

## What runs today

`BROWSE.EXE` is a native 64-bit UEFI-DOS application (C++11, built from
`sdk/examples/netbrowse.cpp` with the SDK's own standard library). It is a text
browser over the stack that already existed in 1.26.0:

    DHCP  ->  an address            (net_dhcp, DOS API 1.03+)
    DNS   ->  an IPv4 address       (net_dns)
    ARP   ->  the next hop's MAC    (net_arp, inside net_tcp_open)
    TCP   ->  a connection on :80   (net_tcp_open/send/recv)
    HTTP  ->  a document            (HTTP/1.0 GET, redirects followed)

Then it does the part that makes it a browser rather than a downloader:

* the `Content-Type` decides text or HTML; chunked responses are de-chunked,
* tags are stripped, `<script>`/`<style>` bodies are skipped entirely,
* `<title>` becomes the page heading, `<h1>`..`<h3>`, `<p>`, `<br>`, `<div>`,
  `<li>`, `<tr>`, `<blockquote>` and `<hr>` become block breaks,
* entities are decoded (`&amp;`, `&lt;`, `&#233;`, `&#xE9;`, ~20 named ones),
* text is wrapped to 78 columns **at a space** -- a hard break at column 78
  turned "This" into "T" / "his" in the first QEMU run, which is how the
  difference between those two wrap rules got into this document,
* every `<a href>` is numbered `[n]`, listed under the page, and can be
  followed by number; `b` goes back through an eight-entry history, `r`
  reloads, `q` quits,
* `<img>` prints `[image: alt]` -- there is no image pipeline, so pretending
  otherwise would only waste bytes.

### Running it

    RUN64 TOOLS\BROWSE.EXE http://example.com/
    RUN64 TOOLS\BROWSE.EXE http://example.com/ --dump
    RUN64 TOOLS\BROWSE.EXE http://10.0.2.2/ --link 1
    RUN64 TOOLS\BROWSE.EXE http://example.com/ --dump --log \BROWSE.TXT

`--dump` renders one page, prints the link table and exits -- that is what the
automated runs use, because a browser that needs a human cannot be a
regression test. `--link N` follows link N without a keyboard, for the same
reason. `--log FILE` tees every line into a file, so a run on a machine we do
not own can be handed back as a text file instead of a photograph.

### The keyboard had to come first

Until 1.27.0 a native application could write to the console but not read from
it: `putc` existed, a blocking `getkey` did not. A browser without a keyboard
is a downloader, so DOS API **1.06** adds

    u16 (*getkey)(u8 *scan);        /* ASCII back (0 = extended), scan code out */

implemented in the kernel as `emu_key_wait()`, which reads the same BIOS
keyboard buffer `INT 16h AH=00` gives a 16-bit guest (`emu_kbd_get_full()`),
with the harness's existing guard timer so an unattended run cannot hang. The
shell already had `MOUSE`, `TYPE` and friends writing through the service
table; this is the missing read half, and `sdk/include/uefidos/runtime.h`
wraps it as `rt_getkey()` / `rt_getkey_scan()` / `rt_wait_any_key()`.

## Where it was verified

Three media, on purpose, because a browser that only ever sees one of them is
not tested:

| Where | Server | What it proves |
| --- | --- | --- |
| host harness, virtual LAN | the emulator's own `vnet` HTTP server at 10.0.2.2 (HTML index + two linked pages) | DHCP, DNS, TCP, HTTP, the renderer, the link table, `--link` |
| host harness, `UEFIDOS_WIRE=1` | the synthetic wire's HTTP server at 192.168.1.1 (different wording, different address) | the same pipeline through `plat_net_send`/`plat_net_recv` |
| QEMU + EDK2, e1000 and virtio-net | the **real internet** through QEMU's user-mode network | the firmware NIC path end to end: `DNS: example.com -> 172.66.147.243`, `HTTP 200`, 892 bytes, `Example Domain` |

`python tools\verify_browse_vm.py` runs the QEMU half and exits non-zero unless
every assertion holds on every NIC. It is the same tool shape as
`verify_net_vm.py`, and it earned its keep immediately (see the wrap bug above
and the virtio finding at the end of `docs/network.md`).

## Chrome on Windows 1.04: why this cannot be a port

Windows 1.04 (April 1987) is 16-bit real-mode Windows running on top of MS-DOS.
It is the same machine the emulator presents as a guest, and our own work on it
(`docs/windows1x.md`) is a good place to see exactly what it can do: the
MS-DOS Executive desktop, EGA colour, a working mouse, `.EXE` applications in
the Windows 1.x "new executable" format, cooperative multitasking across
Windows applications, and DOS applications that take the screen.

Here is the same list as constraints, next to what Chrome needs:

| Windows 1.04 has | Chrome needs |
| --- | --- |
| 16-bit real mode on an 8086-compatible CPU; 1 MB of address space, ~640 KB usable | a 64-bit address space; V8's compiler writes code pages and then executes them (`RW` -> `RX`), which needs an MMU |
| no protected mode, no paging, no memory protection between processes | process-per-site isolation, a sandbox, and a kernel that enforces it |
| no preemption; Windows 1.x task switching is cooperative and only among Windows apps | threads, futexes, deadlines, a scheduler |
| no network stack at all without a DOS-level driver and a driver model Windows 1.x never had for TCP | TLS, HTTP/2, QUIC, a proxy layer |
| a 16-colour EGA/VGA framebuffer driven by GDI | Skia, a compositor, usually a GPU or at least a 32-bpp surface and shaders |
| application binaries limited to segmentation and to the conventional/EMS memory model | gigabytes of heap, `mmap`-style allocation, a large C++ runtime |

Chrome is roughly 10^8 bytes of code and needs hundreds of megabytes of RAM
before it draws anything. Windows 1.04 cannot *address* one tenth of that, so
there is no subset of Chrome -- not the renderer, not V8, not even the
`base/` support library -- that can be built for a 16-bit real-mode target.
This is not a difficulty rating; the addressing, the protection and the
concurrency primitives it is written against do not exist on the machine.

The same objection, one size smaller, applies to Lynx, Links or Dillo: each of
them expects a 32-bit protected-mode OS with a C library and a socket API,
2-10 MB of RAM, and (for the graphical ones) a window system. None has a
Windows 1.x port, and the reason is the same list.

## What Windows 1.04 *can* run, and the route that exists

The part of the user's request that is right: **Windows 1.04 does support
colour** -- our guest reaches its desktop in EGA colour with a working mouse --
and Windows 1.x can run DOS applications full-screen. So the honest
"browser in Windows 1.04" is a **16-bit DOS-mode browser launched from the
MS-DOS Executive**, talking to the emulated NE2000 through the `INT 7Fh`
packet driver that 1.19.0 shipped.

That route is real but not free: it needs a 16-bit implementation of ARP, TCP
and HTTP plus a renderer, in assembly, inside a 640 KB machine. What exists
today is the first step:

* `NETWIRE.COM` (1.20.0) already does a DHCP DISCOVER/OFFER exchange from
  16-bit code through `INT 7Fh`, and prints the address, mask, router and DNS
  it was offered,
* `NET16.COM` (1.19.0) drives the DP8390 registers directly and proves the
  ring transmit/receive path from real-mode code.

So the 16-bit side stops at "the card works and the LAN answers". A DOS browser
is the next project in that direction, not a smaller version of this one -- and
even when it exists it will be a text browser, because that is what a 16-colour
640 KB machine can render.

## What this round did not do

* No images, no CSS layout, no JavaScript, no forms, no `POST`, no cookies,
  no `https` (there is no TLS in the stack -- the browser says so and suggests
  the `http://` form instead of failing silently).
* No caching and no partial pages: a 24 KB response limit, and a longer page is
  reported as truncated rather than silently rewritten.
* Only one connection at a time, and it closes the way HTTP/1.0 says.

## A graphical browser: the pixels come from DOS API 1.07 (1.28.0)

BROWSE.EXE prints a page into the console.  A console is not a user interface,
and the ask was for one with a picture in it, so 1.28.0 adds the missing half of
the native API: **the framebuffer**.

### The service

Three calls, the same shape a 1990s graphics library had, and no more:

```
u16  gfx_begin(u16 w, u16 h);    -- 0 = ok; w*h <= 640*480
void *gfx_frame(void);           -- w*h bytes, palette index per pixel
void gfx_flip(void);             -- hand the buffer to the display
u16  gfx_end(void);              -- back to the 80x25 text screen
```

The palette is the sixteen EGA/VGA colours in the card's 6-bit space, so a
picture looks the same in a harness frame dump, on a panel, and in a QEMU
screendump -- which is exactly what makes it testable.  Kernel side the three
calls are `dapi_gfx_*` in `src/api/dosapi.c`: they call `plat_video_gfx_begin()`
/ `plat_video_gfx_show()` / `plat_video_text()`, the plumbing the emulated EGA
modes already used.  `sdk/include/uefidos/gfx.h` wraps them with the helpers a
program actually wants (fill, box, bevel, one character, a string, a dithered
desktop); `sdk/include/uefidos/font8x8.h` carries the kernel's own 8x8 font, so
text drawn by an application matches text drawn by the console.

### The browser

`BROWSEG.EXE` (36 KB, C++11, `sdk/examples/netgfx.cpp`) fetches a page with the
same tiny TCP stack and draws it:

* a dithered desktop, a raised window, a blue title bar with the URL, a menu row,
  a white page area with a sunken border, a scroll bar and a status bar;
* the page text in the kernel font, wrapped to 76 columns, links marked `[n]`;
* the page buffer comes from the **64-bit native heap** (`new unsigned char[24576]`)
  -- the same arena the C++11 SDK allocates from;
* keys: SPACE page down, ENTER one line, arrows one line, B back, R reload,
  1..9 follow that link, Q quit; `--once` draws one page and leaves on the next
  key, so an automated run terminates;
* `--log FILE` mirrors the console half of the run into a file, like NETBOOT.

Harness runs (virtual LAN `10.0.2.2`, and `UEFIDOS_WIRE=1` for the synthetic
wire) both fetch and render: `478 bytes, 2 link(s)` on the virtual LAN, the
`UEFI-DOS virtual LAN` page with its two links; `build/browseg2.png` is the
640x350 frame the emulator handed to the platform.

### The bug the picture found

The first render came out **mirrored**, glyph by glyph.  The font table in
`src/common/font8x8.c` is `font8x8_basic`, where **bit 0 is the leftmost pixel**;
both `gfx_char()` and -- this is the interesting part -- the kernel's own
`cga_glyph()` in `src/emu/int21.c` walked the bits the other way round
(`0x80 >> col`).  So every character the emulator drew *inside a CGA graphics
mode* had been mirrored since that renderer was written; text mode was fine
because it does not use this table at all.  Both now read bit 0 as the leftmost
pixel.  A picture is a test that prose is not.
