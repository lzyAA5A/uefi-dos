# Networking in UEFI-DOS

UEFI-DOS has a network card, and it is a card the guest programs — not a socket
API pretending to be one.  The machine model is an **NE2000 (DP8390)** at I/O
base `0x300` wired to a small virtual LAN that lives inside the emulator:

| | |
| --- | --- |
| Guest | 10.0.2.15/24, MAC `52:54:46:44:4F:53` (`"RTFDOS"`) |
| Gateway (in-emulator responder) | 10.0.2.2, MAC `52:55:44:4F:53:01` |
| Answers | ARP requests for `10.0.2.2`, ICMP echo to `10.0.2.2`, UDP datagrams to port 7 |
| IRQ | none — the card is polled, so a guest driver cannot wedge the timer |

The addressing copies QEMU's user-mode network on purpose: `10.0.2.15` /
`10.0.2.2` is what every `ping` tutorial and packet capture out there shows, so
screenshots and captures from UEFI-DOS read like the common case.

Because the whole segment is deterministic and inside the emulator,
`RUN64 TOOLS\NETPROBE.EXE` gives the same answer on a laptop with no cable, in a
VM, or on the office desktop — which is what makes the network testable at all.

## What it proves today

    RUN64 TOOLS\NETPROBE.EXE

    UEFI-DOS network probe (emulated NE2000, virtual LAN 10.0.2.0/24)
    API version: 0103
    [ok]   DOS API exposes net_send/net_recv (1.03+)
           our address 10.0.2.15  MAC 52:54:46:44:4F:53
    [ok]   ARP: gateway 10.0.2.2 resolved
           gateway MAC 52:55:44:4F:53:01
           echo reply #1 in 1 poll(s), 64 bytes on the wire
    [ok]   ICMP: echo request/reply through the card
    [ok]   UDP: datagram echoed by 10.0.2.2:7, payload identical
           echoed: "UEFI-DOS C++11 says hello over UDP:7"
           card counters: tx 3 (was 0), rx 3 (was 0), dropped 0
    [ok]   card counters advanced in both directions
    [ok]   no frames dropped by the receive ring

    network probe: 6 ok, 0 failed

`NET` in the shell prints the card's state:

    NET: NE2000 (DP8390) at I/O 300h, no IRQ, polling
    NET: MAC 52:54:46:44:4F:53
    NET: virtual LAN 10.0.2.0/24 -- guest .15, gateway .2, echo (ARP/ICMP/UDP:7
         answer inside the emulator)
    NET: tx 3 frames / 168 bytes, rx 3 frames / 138 bytes
    NET: last arp target 10.0.2.2 answered 1, frames queued for the guest 3
    NET: seen arp 1, icmp 1, udp 1, dropped 0
    NET: ring bnry=49 cur=49 pstart=46 pstop=80, driving svc->net_* and INT 7Fh
    NET: last tx 78 bytes: 52 55 44 4F 53 01 52 54 46 44 4F 53 08 00 45 00 ...

## The card, register by register

Three ways in, all reaching the same silicon model:

### 1. DP8390 register programming (`emu/nic.c`)

    page 0 (CR bits 6-7 = 00)
      CR      00  stop/start, TXP, remote-DMA select
      PSTART  01  ring start page (0x46)
      PSTOP   02  ring end page   (0x80)
      BNRY    03  boundary: the page the reader is looking at
      TPSR    04  transmit page start
      TBCR0/1 05/06  transmit byte count
      ISR     07  PRX PTX RXE TXE OVW ... (write 1 to clear)
      RSAR0/1 08/09  remote DMA address (0x4000..0x7FFF)
      RBCR0/1 0A/0B  remote DMA byte count
      RCR/TCR/DCR/IMR 0C..0F
    page 1 (CR bits 6-7 = 01)
      PAR0..5 01..06  physical address
      CURR    07      next page to write
      MAR0..7 08..0F  multicast filter
    data port 0x310, direction from CR: 0x08 = NIC->host, 0x10 = host->NIC,
    and the controller returns to 0x22 (page 0, start) when the count expires.

A receive frame is written at `CURR` as `[status][next page][length lo][length
hi][frame…]` (the length word is little-endian, everything on the wire is
big-endian), then `CURR` advances and `ISR` gets `PRX`.  A transmit is
`RSAR/RBCR` + remote DMA into the buffer, then `TPSR`/`TBCR` and `TXP`.

Two deliberate deviations from the datasheet, both documented in the source:

* `CURR` starts equal to `PSTART` instead of `PSTART+1`.  On real hardware the
  driver's first read then lands on a page the card never filled; our own two
  clients are the only readers, so the pointers start aligned.  `ring_pop()`
  resynchronises (`BNRY = CURR`) if a foreign driver programs `CURR` itself.
* No interrupt line.  `IMR` is stored and ignored; the clients poll `ISR` or ask
  the driver for the ring state.

### 2. `INT 7Fh` — packet driver for 16-bit guests

A small, documented subset of the FTP/Crynwr interface (no handles, no upcalls):

| AH | call | returns |
| --- | --- | --- |
| 00h | probe | `AX=7F01h`, `BX`/`DX`/`SI` = the three MAC words |
| 01h | reset card | `AX=0` |
| 02h | send | `DS:SI` frame, `CX` length; `AX=0` ok, `1` error |
| 03h | receive | `ES:DI` buffer, `CX` max; `AX` = length, `0` = empty |
| 04h | counters | `AX` tx frames, `BX` rx frames, `CX` dropped, `DX` pending |
| 05h | ring state | `AX` BNRY, `BX` CURR, `CX` PSTART, `DX` PSTOP |

A real-mode guest reaches this gate through the IVT, so `INT 7Fh` has to be
listed in `hooked_int()` in `src/emu/emu.c`.  It was not, until 1.19.0: every
vector the emulator does not service points at a lone `IRET`, so a guest's
`int 7Fh` returned immediately with `AX` untouched and the packet driver was
unreachable from DOS — while the native `svc->net_*` path (which does not use
the IVT) worked fine and hid the bug.  `NET16.COM` below is what found it.

### 3. `svc->net_*` — the native (32/64-bit) API

    u16  net_send(const void *frame, u16 len);   /* 0 = ok */
    u16  net_recv(void *buf, u16 max);           /* length, 0 = ring empty */
    void net_info(u16 *tx, u16 *rx, u16 *dropped, u16 *pending);
    u16  net_reset(void);

Appended to the DOS API in `DOSAPI_VERSION 0x0103`, so an older kernel simply
does not report `0x0103` and a program can check before calling.
`sdk/include/uefidos/net.h` wraps them in a header-only IPv4 stack (ARP, ICMP
echo, UDP) that works from C and C++11 alike:

```cpp
net_if ni;
net_probe(&ni, net_make_ip(10, 0, 2, 15));      // service table present?
net_arp(&ni, net_make_ip(10, 0, 2, 2), 64);     // resolve the gateway
int rtt = 0;
net_ping(&ni, net_make_ip(10, 0, 2, 2), payload, 56, &rtt, 64);
net_udp_echo(&ni, gw, 7, "hello", 5, buf, sizeof buf, 64);
```

The stack is honest about its scope: no TCP, no fragmentation, no
retransmission, no routing, and `at()`-style clamping instead of exceptions
(there are none in this SDK).

## `NET16.COM` — the same card, driven from 16-bit DOS

`tools/net16.asm` (built by `build/mkbench.ps1`, shipped as `TOOLS\NET16.COM`)
is the test that a real-mode program can actually use the card, and it walks
both entry points:

    NET16 -- emulated NE2000 driven from a 16-bit DOS program
    net16: programming DP8390 registers (page 0/1, ring 46h..7Fh) ... done
    net16: frame remote-DMA'd to 4000h, TBCR/TXP armed, PTX seen.
    net16: ring bnry=0046 cur=0047 hdr=01474000 read=003C
    net16: frame in the ring, header read, BNRY advanced.
    net16: [ok] register path: transmit, ring read, ICMP echo reply
    net16: packet driver MAC words 52544F53
    net16: INT 7Fh delivered a frame.
    net16: [ok] packet driver path: probe, send, receive
    net16: counters: tx frames 0002, rx frames 0002
    net16: checks passed 0002 of 2

* **Register path.**  Nothing is a shortcut: the program stops the card, writes
  page 1 (`PAR0..5`, `CURR`), page 0 (`PSTART`/`PSTOP`/`BNRY`/`TPSR`), forces a
  whole 50-byte Ethernet frame into card memory through the data port with a
  remote DMA, arms `TBCR`+`TXP`, waits for `PTX` in `ISR`, then flips to page 1
  to read `CURR`, compares it with `BNRY`, remote-DMAs the 4-byte ring header
  (`01 47 40 00` = status, next page, length 64), reads the frame out and
  advances `BNRY` to the header's `next` page.
* **Packet driver path.**  `AH=00` probe (MAC words `5254`/`4644`/`4F53`), `AH=02`
  send, `AH=03` receive, `AH=04` counters — the frame it gets back must be an
  IPv4 echo reply with our ICMP id.

Both paths build the ICMP echo request byte by byte and check the reply, so a
pass means the ring, the DMA engine, the checksum handling and the virtual LAN
all agree.  Two bugs came out of writing it:

1. **`hooked_int()` did not list `0x7F`** (see above) — the documented packet
   driver was unreachable from real mode.  Fixed in `src/emu/emu.c`.
2. The first version of the test added the card's window base (`4000h`) to an
   address that is already absolute, so every remote-DMA read of the ring
   returned zeros; the diagnostic line the test prints (`ring bnry=.. cur=..
   hdr=....  read=....`) is what showed it, and it is worth keeping —
   `hdr=01474000 read=003C` is the whole ring handshake in one line.

## The wire: bridging the card to the firmware's NIC (1.20.0)

Everything above runs on a virtual LAN inside the emulator.  Since 1.20.0 the
same card model can put frames on the *physical* wire when the firmware
publishes an `EFI_SIMPLE_NETWORK_PROTOCOL`:

| `src/plat.h` hook | UEFI (`uefi/efi_plat.c`) | host (`host/host_plat.c`) |
| --- | --- | --- |
| `int plat_net_present(void)` | `LocateProtocol(EFI_SIMPLE_NETWORK_PROTOCOL_GUID)` + `Start()` + `Initialize(0,0)` + `ReceiveFilters(UNICAST\|MULTICAST\|BROADCAST)` | returns 0 |
| `int plat_net_mac(u8 mac6[6])` | `Mode->CurrentAddress` | returns 0 |
| `int plat_net_send(const void *, int)` | `GetStatus()` drain, copy into an aligned staging buffer, `Transmit(HeaderSize, len)` | returns -1 |
| `int plat_net_recv(void *, int)` | `Receive()` into an aligned staging buffer; `EFI_NOT_READY` means 0 | returns -1 |

`emu/nic.c` decides once per reset (`nic_reset()` -> `nic_pick_media()`): with a
firmware NIC the card is *wired* -- `g_wire` becomes 1, the card's MAC becomes the
hardware MAC, `nic_do_transmit()` / `nic_packet_send()` call `plat_net_send()`
instead of `vnet_send()`, and `nic_wire_poll()` moves received frames into the
ring with `nic_ring_put()`.  The poll runs from every NIC port access, every
`INT 7Fh` call and every `svc->net_recv`, and `plat_ticks_ms()` throttles it to one
`Receive()` per millisecond so a guest hammering the data port cannot turn every
port read into a firmware call.  In that mode the in-emulator LAN answers nothing
(`NET` says which medium is live); the host build has no firmware to ask, so the
harness keeps the virtual LAN and both media share the same code path.

## A DHCP server on the virtual LAN (1.20.0)

The virtual LAN answers UDP port 67 the way QEMU's user-mode network does: a
broadcast DISCOVER (`op=1`, magic cookie `63 82 53 63`, option 53 = 1) comes back
as an OFFER with `yiaddr` 10.0.2.15, option 1 `255.255.255.0`, option 3 router
10.0.2.2, option 6 DNS 10.0.2.2, option 54 server id 10.0.2.2 and option 51 lease
86400 s, addressed to the client's MAC with a broadcast destination.

That makes a DHCP client an *address-independent* test: no static address, no
gateway and no knowledge of the LAN -- so the same program exercises TX and RX in
the harness and on a real wire, where a real server (or none at all) is waiting.

## `NETWIRE.COM` -- the DHCP DISCOVER test (1.20.0)

`tools/netwire.asm` (built by `build/mknetwire.ps1`, and as part of
`build/mkbench.ps1`) assembles Ethernet + IPv4 + UDP + BOOTP byte by byte, sends
the DISCOVER through `INT 7Fh AH=02`, and polls `AH=03` once per BIOS timer tick
(~3 s) until an OFFER arrives, then prints the offered address, mask, router and
DNS.  Harness output:

```text
netwire: card MAC 52:54:46:44:4F:53
netwire: broadcasting DHCP DISCOVER, 0156 bytes
netwire: frame accepted by the driver, waiting for an OFFER
netwire: DHCP OFFER received
netwire:   transaction id 44494655
netwire:   your address   10.0.2.15
netwire:   subnet mask    255.255.255.0
netwire:   router         10.0.2.2
netwire:   dns            10.0.2.2
netwire: [ok] DISCOVER -> OFFER: the card transmitted and received
```

On hardware the addresses are that LAN's, and `NET` afterwards reports
`media: physical wire` plus the wire frame counters.  A wire without a DHCP server
answers nothing, which is *not* proof of failure -- pair the tool with the
transmit/receive counters.

## Two bugs the DHCP test found (1.20.0)

1. `ring_pop()` in `emu/nic.c` returned `u8`, and `INT 7Fh AH=03` copied that
   value as the frame length: any frame longer than 255 bytes was truncated to
   `len & 0xFF` (a 322-byte DHCP OFFER arrived as 66 bytes and was rejected).
   `NET16` had only ever exchanged 60-byte frames, so the packet driver looked
   correct.  The pop now returns `int`.
2. In `tools/netwire.asm`, mixing `INT 10h AH=0Eh` with `INT 21h AH=09` printed
   the two halves of a line on different cursor rows (and `put_hex8` clobbered
   `CX`, the loop counter).  Every value is now formatted into a buffer and
   printed with a single DOS write.

## The harness wire: the SNP path, exercised without hardware (1.21.0)

1.20.0 shipped the bridge from the emulated card to the firmware's
`EFI_SIMPLE_NETWORK` -- `plat_net_present()` / `plat_net_mac()` /
`plat_net_send()` / `plat_net_recv()`, MAC taken from `Mode->CurrentAddress`,
frames relayed raw in both directions.  It compiled, it was released, and **no
test had ever executed it**.  The harness has no firmware to ask for a NIC, and
QEMU+OVMF cannot address the emulated USB mouse well enough to be a verification
path.  A code path that only ever compiled is a hope, not a feature.

So the host platform now presents a wire.  `UEFIDOS_WIRE=1` makes
`src/host/host_plat.c`:

* report `plat_net_present() == 1`, `plat_net_link() == 1` and hand out the MAC
  `52:54:46:44:4F:AA` -- so `nic_pick_media()` inside `nic_reset()` takes the
  wired branch, exactly as it would on a machine with a real NIC;
* record every frame the card transmits (`plat_host_wire_tx()` etc. expose the
  counters to the harness);
* answer a DHCP DISCOVER from a server at **192.168.1.1** offering
  **192.168.1.50/24**, and queue that reply for the next `plat_net_recv()`.

The addresses matter.  They are deliberately *not* the virtual LAN's 10.0.2.x,
so a passing test says something specific: the packet left through
`plat_net_send()`, the medium produced the answer, and the answer came back
through polled `plat_net_recv()` into the receive ring.  Nothing inside the
emulator can answer 192.168.1.x, so `vnet_send()` -- the in-emulator LAN -- is
provably not involved.

Verified with the shipped 16-bit client, one binary, two mediums:

```
> NETWIRE                       (UEFIDOS_WIRE=1)
netwire: card MAC 52:54:46:44:4F:AA
netwire: broadcasting DHCP DISCOVER, 0156 bytes
netwire: frame accepted by the driver, waiting for an OFFER
netwire: DHCP OFFER received
netwire:   your address   192.168.1.50
netwire:   subnet mask    255.255.255.0
netwire:   router         192.168.1.1
netwire:   dns            192.168.1.1
netwire: [ok] DISCOVER -> OFFER: the card transmitted and received

> NET
NET: media: physical wire -- frames go through the firmware NIC, link up
NET: MAC 52:54:46:44:4F:AA
NET: wire frames tx 1 rx 1, errors tx 0 rx 0
```

With the wire off the same binary prints `your address 10.0.2.15` and `NET`
says `virtual LAN inside the emulator`, so the medium is visible and the guest
does not need to know which one it is on.

`plat_net_link()` is new in the platform layer: on UEFI it returns
`Mode->MediaPresent`, and a firmware that reports `MediaPresentSupported = 0` is
counted as *up* rather than as a refusal to send -- a NIC that cannot sense the
link must still be allowed to transmit.  The host answers with the wire state.
`NET` prints it next to the medium.

The lesson is worth writing down, because it cost the previous round its
verification: **a platform hook that only one build configuration reaches needs
a fake on the other side before it ships.**  The same trick already existed for
SMOOTH (`UEFIDOS_SMOOTH` plus `gfx_write_ppm()`), and it is why the smoothing
work could be checked without a screen.

## What is deliberately not done yet

* **Bridging to the real wire.**  The firmware already has `SNP` (raw Ethernet
  in, raw Ethernet out), which is exactly what this card needs: transmit →
  `SNP->Transmit`, and pump `SNP->Receive` into `nic_ring_put()`.  Nothing above
  the card changes.  The host harness has no SNP, so that path can only be
  tested on real hardware; it is the next round.
* **DHCP, DNS, TCP.**  The virtual LAN needs none of them (the address is
  fixed), and a real implementation is a project per protocol.
* **Interrupt-driven operation.**  `IMR` is stored but nothing raises IRQ 5, so
  a driver that waits for an interrupt will hang.  Polling is the contract.
* **A Windows network driver.**  2.03/2.10 still open no `.DRV` for the card
  (they never ask for one, see `docs/windows1x.md`), so Windows does not see a
  network.  `mTCP`-style DOS programs and our own SDK can use it today.

## Shell and stick

| | |
| --- | --- |
| `NET` | card registers, MAC, ring pointers, counters, last ARP target, last frame head |
| `RUN64 TOOLS\NETPROBE.EXE` | the six-check network probe, native 32/64-bit (on the USB stick) |
| `TOOLS\NET16.COM` | the same card from 16-bit DOS: DP8390 registers + `INT 7Fh` |
| `docs/cpp11.md` | the C++11 side of the same SDK the probe is written in |
