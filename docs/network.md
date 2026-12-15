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

## `NETBOOT.EXE`: the test that does not assume the LAN (1.22.0)

Everything above answers the same question -- *does the wire work* -- with
addresses baked in: `NETPROBE` pings 10.0.2.2, `NETWIRE` prints whatever DHCP
offers it.  On a real machine those numbers mean nothing, so 1.22.0 adds the
missing piece in the SDK: a **DHCP client**, and a program built on it that
knows no addresses at all.

`NETBOOT.EXE` (and its 32-bit twin) runs five steps:

```
[ok]   card reachable through svc->net_*
       card MAC 52:54:46:44:4F:AA  (from the card)
[ok]   the card reports its own address
[ok]   DHCP: DISCOVER -> OFFER
       address 192.168.1.50  mask 255.255.255.0  router 192.168.1.1  dns 192.168.1.1
[ok]   the lease carries a usable mask
[ok]   ARP resolves the next hop
       192.168.1.1 is at 52:54:46:44:4F:AA
       echo reply #1 in 8 poll(s), 64 bytes on the wire
[ok]   ICMP: echo request/reply through the card
[ok]   frames went out and came back
[ok]   nothing dropped on the way
NETBOOT: 8 ok, 0 failed
```

The same binary on the virtual LAN prints `10.0.2.15 / 255.255.255.0 /
10.0.2.2`, on the harness wire (`UEFIDOS_WIRE=1`) `192.168.1.50 ... 192.168.1.1`,
and on a home router whatever that router hands out.  That is the whole point:
one program, three media, no address in common, and the only way it can pass is
if a frame really left the card and a frame really came back.

### The MAC had to come from the card (`DOSAPI_VERSION` 1.04)

`net_if` used to invent a MAC (`52:54:46:44:4F:53`) because the frame API never
exposed one.  Against the emulated card that is harmless -- it accepts any source
address -- but on real silicon a DHCP server answers the **chaddr** it was given,
and the NIC then drops a reply addressed to somebody else.  So the service table
grew one entry, `net_mac(mac)`, and `net_probe()` asks for it when the version is
`0x0104` or newer.  `sdk/include/uefidos/dosapi.h` and `src/api/dosapi.h` carry
the same layout, and both must change together.

### `net_dhcp()` and `net_lease`

Header-only, in `sdk/include/uefidos/net.h`, next to the rest of the stack:

* a raw BOOTP `DISCOVER`, Ethernet broadcast, `0.0.0.0 -> 255.255.255.255`,
  sport 68 / dport 67, `xid` "UED1", `flags = 0x8000`, 300-byte BOOTP body;
* retransmit about once a second (18 BIOS ticks) until `max_ticks` (180 ≈ 10 s);
* parse an `OFFER` (option 53 = 2) and the options that matter: 1 mask, 3 router,
  6 DNS, 54 server;
* returns a `net_lease`, which the caller then feeds to `net_if.ip` -- after that
  ARP and ICMP work exactly as they did with a static address.

The virtual LAN's DHCP server (1.20.0) answers this unchanged; that is not a
coincidence, `NETWIRE.COM` has been sending the same packet from 16-bit code
since then, and this is the native-side twin of it.

### The harness wire learned ARP and ICMP

`plat_net_send()` in `src/host/host_plat.c` used to answer DHCP only, which was
enough for `NETWIRE` and not enough for `NETBOOT`.  The synthetic peer at
192.168.1.1 now answers three protocols: ARP for itself, ICMP echo addressed to
itself (addresses swapped, both checksums recomputed), and DHCP DISCOVER.  It is
still one `h_wire_respond()` call per transmitted frame, so an answer is queued
before the guest asks for it.

### The bug this round found: a poll throttle that could not make progress

`nic_wire_poll()` moves frames from the wire into the ring, and it was throttled
to one poll per millisecond so a guest hammering the data port does not turn
every port read into a firmware call.  A native client calling `net_recv()` in a
tight loop, however, burns its whole poll budget inside *one* millisecond: the
millisecond stamp never changes, the wire is never touched again, and the reply
that arrives 3 ms later is never picked up.  `NETBOOT` failed at ARP with
`tx 2, rx 1` -- the DISCOVER had been slow enough to let time pass, the ARP
request that followed had not.

The fix is a skip counter, not a bigger timeout:
`#define WIRE_SKIP_EVERY 8` lets a repeat inside the same millisecond through
every eighth call.  Callers stay cheap (at most one firmware call per eight
polls), progress is guaranteed (any 64-poll budget gets 8 real polls), and the
reply now arrives in `8 poll(s)`.  This is why the shipped test prints the poll
count: it is the number that would have shown the throttle.

**Lesson:** a time-based throttle on a poll path is a silent liveness bug
waiting for the first caller that is faster than the clock.  Bound the
*skipped* work, not just the elapsed time.

### The medium line: a green run in the emulator's own LAN proves the emulator

`NETBOOT` asks `svc->net_media()` (new in `DOSAPI_VERSION` 0x0105) where the card
is and prints it before anything else:

```
       medium: PHYSICAL WIRE -- frames go through the firmware NIC, link up
       firmware NIC: opened (Start + Initialize + filters)
```

or, on a machine whose firmware publishes no NIC:

```
       medium: virtual LAN inside the emulator  <-- NOT your cable
       firmware NIC: no boot services (host build)
```

That second line used to be silent, and the silence was the problem: the
in-emulator LAN answers ARP, ICMP and DHCP all by itself, so `NETBOOT` printed
eight `[ok]` lines and an address on a machine with no cable at all.  A test that
cannot tell the emulator from the wire is a test that lies.  Now it says which
one it is, and when it is the emulator it adds:

```
NOTE: this ran on the in-emulator LAN (10.0.2.0/24).  Every check above is
      real code, but no frame reached a cable.  On a machine whose firmware
      has a NIC the medium line reads PHYSICAL WIRE and the lease comes from
      your own router.
```

`net_media()` packs three answers into one word -- bit 0 wire/virtual, bit 1 link
up, bits 8-13 the open stage -- because they are always wanted together and a
service call per bit would be silly.

### `plat_net_stage()`: "no network" is not a diagnosis

The stage is the second half of the same idea.  `plat_net_present()` returning 0
used to mean *anything*: no boot services, no `EFI_SIMPLE_NETWORK` instance, an
incomplete protocol, or an address that is not six bytes.  Those need different
fixes, so `snp_open()` now records where it stopped:

| stage | meaning | what it tells you |
| --- | --- | --- |
| 1 | no boot services | host build (the harness) |
| 2 | `LocateProtocol` found no `EFI_SIMPLE_NETWORK` | the firmware binds no NIC driver, or none of its drivers is SNP-based |
| 3 | instance found, `Start`/`Initialize`/`Transmit`/`Receive`/`Mode` missing | a probe-only or broken SNP driver |
| 4 | `HwAddressSize < 6` | not an Ethernet-style address |
| 5 | opened | `Start` + `Initialize` + filters all returned |

`NET` prints the stage and, when open, the raw `EFI_STATUS` of `Start` and
`Initialize` (`Start=0x00000000 Initialize=0x00000000` = both `EFI_SUCCESS`).
This exists because the alternative -- "the network did not work on the laptop"
-- wastes a round guessing.

## `net_dns()`: the name, not just the address (1.24.0)

Everything the stack did until now started from an address: an ARP target, a ping
target, an echo service port.  The one protocol every program touches first is
the one that turns a *name* into an address, so the SDK now has a resolver and
the two media learned to answer it.

```
net_ip server = lease.dns;                  /* DHCP option 6 */
net_ip addr;
if (net_dns(&ni, server, "www.example.com", &addr, 64) == 0) { ... }
```

`net_dns_build()` writes a plain A query (recursion desired, one question, QNAME
labels, QTYPE 1, QCLASS 1) into 264 bytes; `net_dns_parse()` walks the question
section and then the answer section, skipping compressed names
(`(d[p] & 0xC0) == 0xC0`) and returning the first `type 1, rdlen 4` RDATA.
Compression is the only part that needs care: an answer's name is usually a
pointer back to the question, so a parser that insists on reading labels sees
"no answer" on every real server.

`net_dns()` captures `ni->sport` **before** calling `net_udp_send()`, because that
function does `net_wr16(u, ni->sport++)` -- the port the reply will come back on
is the value the send consumed, not the value after it.

Its wait is measured in **BIOS ticks**, not in polls (1.24.1 changed this).  A
poll is microseconds and a real resolver is tens of milliseconds, so a
poll-bounded wait spends its entire budget before an answer could physically
arrive: against the harness's canned reply it passes, against a real server it
prints "no A record came back" -- a verdict about our own impatience.  The query
is retried once per second until the budget (55 ticks, ~3 s) expires.

### The bug the two servers shared

Both the virtual LAN and the harness wire built their reply by copying the
query's IP and UDP headers and then swapping the ports.  Both swapped the wrong
field:

```c
u16 sport = rd16be(ou + 2);   /* this is the DESTINATION port: 53 */
wr16be(ou, 53);
wr16be(ou + 2, sport);        /* so the reply went to port 53 as well */
```

The reply left, arrived, was counted (`tx 4, rx 4`) and was thrown away by the
client, which was polling its own ephemeral port.  `NETBOOT` printed
`DNS: uefidos.test -- no A record came back` on both media while a frame-level
counter said the answer had arrived -- a good reminder that "the frame came back"
and "the payload reached the right socket" are different claims.  The source port
of the query is at offset 0 of the UDP header; the destination is at offset 2.

### What the harness answers

Neither the virtual LAN nor the wire can know a real name, so both resolve
**any** A query to their own peer address (`10.0.2.2` / `192.168.1.1`).  The point
of the test is not the address: it is that a well-formed query left as UDP, a
well-formed answer came back as UDP, and the parser walked real labels and a
compression pointer to find it.

That is also why `NETBOOT` counts the DNS step as a *check* only when it is told a
name:

```
RUN64 TOOLS\NETBOOT.EXE --dns www.example.com
```

Without `--dns`, the line is information (`DNS: uefidos.test -> 192.168.1.1` on the
harness, `-- no A record came back` on a real LAN, where that name does not
exist).  A test that fails because it invented a name for somebody else's network
would be a worse test than one that says nothing.

## When the firmware says no: three bugs only real firmware could find (1.24.1)

The harness wire from 1.21.0 answers whatever is sent to it, which is exactly
why it could not find the bugs below: it never *validates*.  Running the same
BOOTX64.EFI under QEMU + EDK2 with an e1000 -- a genuine `EFI_SIMPLE_NETWORK`
driver, the same code a laptop runs -- turned three silent failures into
`EFI_STATUS` values in about an hour.

### 1. `Transmit()` with a non-zero `HeaderSize` means "build the header for me"

`src/uefi/efi_plat.c` called

```c
g_snp->Transmit(g_snp, (UINTN)g_snp_hdr, (UINTN)len, g_snp_tx_buf, 0, 0, 0);
```

with `g_snp_hdr` = `Mode->MediaHeaderSize` = 14, thinking it was describing the
frame we had already built.  EDK2's `SnpUndi32Transmit` reads it the other way
round:

```c
if (HeaderSize != 0) {
  if ((HeaderSize != Snp->Mode.MediaHeaderSize) || (DestAddr == 0) || (Protocol == 0)) {
    Status = EFI_INVALID_PARAMETER;      /* <- every frame we sent */
    goto ON_EXIT;
  }
  ...PxeFillHeader(...)                  /* and treats Buffer as payload only */
}
```

Non-zero `HeaderSize` is a request: *fill in the media header, here is the
destination and the ethertype*.  Since we build complete frames, the correct
call is `HeaderSize = 0`.  The symptom was `errors tx 1` and
`last tx status 0x00000002` next to `wire state 2` -- a NIC that was initialized,
had the right MAC, and refused everything.

### 2. `ReceiveFilters(MULTICAST)` with an empty list poisons every `Receive()`

The open path asked for `UNICAST | MULTICAST | BROADCAST`:

```c
if (((Enable & EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST) != 0) && (MCastFilterCnt == 0)) {
  Status = EFI_INVALID_PARAMETER;        /* -> Mode.ReceiveFilterSetting stays 0 */
}
```

and `SnpUndi32Receive` starts with

```c
if (Snp->Mode.ReceiveFilterSetting == 0) {
  Status = EFI_DEVICE_ERROR;             /* -> every receive fails, for ever */
}
```

One bit that "looks harmless" therefore produced two separate failures: the
filter call was rejected, and then all reception returned `EFI_DEVICE_ERROR`
while the counters said `rx 0`.  Asking only for `UNICAST | BROADCAST` (all this
stack needs: DHCP and ARP are broadcast, replies are unicast) makes both go away;
if even that is refused, the code retries with `PROMISCUOUS_MULTICAST`, which
needs no address list.

### 3. A poll-bounded wait is a wall-clock bug

`net_dns()` used to wait `timeout_polls` = 64 `Receive()` calls -- microseconds.
A real resolver takes tens of milliseconds, so the answer arrived after the loop
had already given up.  It now waits on `net_ticks()` and retransmits once a
second, like `net_dhcp()` does.  The general lesson is cheap to state and
expensive to learn: **an I/O wait must be bounded by something that advances
while the CPU spins**.  A poll counter only measures how fast we are at being
impatient.

### The verification that found them

QEMU 11.1 ships an EDK2 x86_64 build split into `edk2-x86_64-code.fd` plus
`edk2-i386-vars.fd` (they add up to exactly 4 MiB, and QEMU wants them as two
`if=pflash` drives, the code one read-only):

```
qemu-system-x86_64 -machine q35 -m 1024 -display none -vga std \
  -drive if=pflash,format=raw,readonly=on,file=vmcode.fd \
  -drive if=pflash,format=raw,file=vmvars.fd \
  -drive file=vmsnp.img,format=raw,if=none,id=d0 -device ide-hd,drive=d0,bus=ide.0 \
  -netdev user,id=n0 -device e1000,netdev=n0 \
  -serial file:vmsnp.serial.txt -qmp tcp:127.0.0.1:5599,server,nowait
```

Two details make this usable without a screen: `-serial file:` captures the
whole UEFI-DOS console as text (BdsDxe's own messages included), and QMP's
`screendump` still works under `-display none` for the frames that matter.
`NETBOOT.EXE` is put in the image's AUTOEXEC.BAT, so each boot is one unattended
run.

Results after the three fixes, on genuine firmware:

```
NET: wire mode: hdr 14 maxpkt 1500 iftype 1 state 2 hwaddr 6 filters mask 0x00000007 status 0x00000000
NET: wire frames tx 12 rx 12, errors tx 0 rx 0
NETBOOT: 8 ok, 0 failed                          (DHCP 10.0.2.15/24, ARP, ICMP)
NETBOOT: 9 ok, 0 failed
       DNS: www.example.com -> 172.66.147.243      (--dns through slirp to the real internet)
```

That is the whole hardware path -- SNP open, receive filters, station address,
transmit, receive, DHCP, ARP, ICMP and DNS -- executing against a real driver.
It is not a laptop with a cable in it, and the difference matters, but a fake
peer that accepts everything can never catch "the driver rejected every frame",
and this did.

## A run you can hand back (1.25.0)

Everything up to 1.24.1 ended the same way: a green screen on a machine I do not
have, described to me in words.  Three small things fix that.

### `--log FILE`

`rt_write_stdout()` in `sdk/include/uefidos/runtime.h` now tees.  With
`--log FILE` every byte the app prints goes to the console *and* into that file
(`rt_log_open()` / `rt_log_close()`: create, write, close through the DOS
service table).  Because the tee sits in the runtime header, every SDK app gets
it -- not just the network tests, and not just C++.

    RUN64 TOOLS\NETBOOT.EXE --log \NETLOG.TXT --dns www.example.com

`NETLOG.TXT` then holds the same text as the screen, from the banner down to
`NETBOOT: 9 ok, 0 failed`, medium line included.  Scan it before assuming
anything: `medium: virtual LAN ...` means the run never touched a cable.

### `NETTEST.BAT`

One command on the stick runs the whole set: `NET` (medium, MAC, link, wire
counters), `RUN64 TOOLS\NETBOOT.EXE --log \NETLOG.TXT`, then the same with
`--dns www.example.com` into `NETDNS.TXT`, then `TYPE`s both.  The batch lives
in `tools/nettest.bat` in the tree, exactly like `tools/bench.bat`, and
`tools/stage_usb.ps1` copies it to the stick's root -- a batch file that only
exists on the stick cannot be reviewed.

### `tools/verify_net_vm.py`

Round 87's QEMU + EDK2 recipe was a pile of shell commands.  It is a tool now:
it assembles `build\vmsnp\` from `build\BOOTX64.EFI` and
`build\sdk\NETBOOT.EXE`, builds the FAT image, boots it once per NIC (e1000 and
virtio-net, each behind QEMU's user-mode network -- a DHCP server, a DNS relay
and an ICMP responder that we did *not* write), reads the console off COM1 and
asserts each expected line, exiting non-zero on any miss:

    python tools\verify_net_vm.py
    e1000    PASS
    virtio   PASS
    verify_net_vm: PASS -- the firmware NIC path works on e1000, virtio

This is the closest thing to hardware the repository can check by itself, and
it is the regression that would have caught all three 1.24.1 bugs in a minute.

### Three bugs found during this round

1. **A frame under 60 bytes never leaves the virtio NIC.**  `plat_net_send()`
   handed the firmware whatever length the stack had built.  Ethernet's minimum
   frame is 60 bytes (46 of payload) and an ARP request is 42, so on virtio-net
   the driver passed the buffer through unchanged and the user-mode stack
   behind it dropped it as malformed -- nothing came back.  The guest's other
   frames are big enough by accident (DHCP 342 bytes, a DNS query exactly 60),
   which made the symptom absurdly specific: on virtio, DHCP and DNS worked and
   ARP did not, while the same binary passed on e1000.  `plat_net_send()` pads
   to 60 now, where a NIC would.  This is the bug `tools/verify_net_vm.py`
   caught on its very first run, which is the whole argument for having it.
2. **`puts(buf)` on a `char` array picked the std::string overload.**  The
   template in `sdk/include/uefidos/cxx.h` has to be written
   `template <typename S> inline auto puts(const S &s) -> decltype(s.c_str(), void())`
   -- without the trailing return type, `S` deduces to `char[64]` for a plain
   buffer, the template is an exact match and beats the `const char *` overload,
   and the build stops at `request for member 'c_str' in 's', which is of
   non-class type 'const char [64]'`.
3. **`TYPE` double-spaced every log file.**  The DOS write path stores a text
   file as CRLF, and `plat_putc()` already expands LF into CRLF, so the old
   "emit a CR before a lone LF" rule sent `<CR><CR><LF>` to the console and each
   line appeared twice with a blank line between.  `type_one()` in
   `src/shell/shell.c` now decides a pending CR from the next byte and emits a
   single LF per source line break: CRLF, a lone CR and a lone LF each give one
   break, and a CR split across a 512-byte read still works.

## TCP: a real conversation, and the server that made it testable (1.26.0)

`net_udp_send()` proves that datagrams leave and come back; nothing proved that
a *stream* works, and a stream is what a program that talks to a network
actually needs.  1.26.0 adds the client half of TCP to
`sdk/include/uefidos/net.h` -- `net_tcp_open()`, `net_tcp_send()`,
`net_tcp_recv()`, `net_tcp_close()` and `net_http_get()` on top of them.

* **`net_conn`** (`peer`, `dport`, `sport`, `snd_nxt`, `rcv_nxt`, `state`) keeps
  the sequence space, with one rule: `snd_nxt` is the number of the *next byte
  we will send*, so a SYN or a FIN consumes one number and data consumes its
  length.
* **No options, no window scaling, no reassembly.**  MSS 1400, a 2048-byte
  advertised window, and a segment that is not the next expected one is answered
  with the ACK we already have and dropped -- the peer retransmits.  A
  three-way handshake, `PSH|ACK` data in both directions and a `FIN|ACK` close
  is the whole state machine (`state`: 0 closed, 1 SYN sent, 2 established,
  3 peer closed).
* **Every wait is bounded by the BIOS tick**, not by a poll counter: that was
  1.24.1's DNS bug in one sentence.  `net_tcp_open()` retransmits its SYN every
  18 ticks until `max_ticks` (110 = ~6 s) runs out.
* **The checksum needs the IPv4 pseudo-header**, so `net_tcp_cksum()` sums the
  two addresses, the protocol number and the segment length before the segment
  itself; `net_cksum()` cannot carry that.

### Two servers, so the client is testable at all

A client with no server is a client nobody can test, and neither medium had one.
Both got the smallest useful answer:

* `vnet_tcp()` in `src/emu/nic.c` -- the in-emulator LAN (10.0.2.2:80) answers
  `SYN` with `SYN|ACK`, sends one canned page (`HTTP/1.0 200 OK`, body
  `UEFI-DOS virtual LAN: hello`) and closes the way an HTTP/1.0 server does.
* `h_wire_tcp_reply()` in `src/host/host_plat.c` -- the synthetic wire
  (192.168.1.1:80, `UEFIDOS_WIRE=1`) does the same with a body naming the wire,
  so a run says which medium answered.

Each keeps one connection at a time (`g_tcp_srv` / `h_tcp`), which is all a test
needs.  `NETBOOT --http HOST [--path /x]` drives the whole conversation:

```
RUN64 TOOLS\NETBOOT.EXE --http 10.0.2.2        virtual LAN: HTTP/1.0 200 OK
RUN64 TOOLS\NETBOOT.EXE --http 192.168.1.1     harness wire: HTTP/1.0 200 OK
RUN64 TOOLS\NETBOOT.EXE --http www.example.com real hardware: the internet
```

`--http` accepts a name or a dotted quad (`net_parse_ip()`), so a hardware run
can skip the resolver, and `--path` picks the request target.  The check is not
"something came back" but "the first five bytes are `HTTP/`": a RST, a stray ARP
reply and a firmware error all fail it, while a page from a real server passes.

### What the internet found that a canned answer never would

The client passed on the virtual LAN and on the harness wire on the first
attempt, and `tools/verify_net_vm.py` -- QEMU + EDK2 with an e1000 behind a
stack we did not write -- passed the DHCP, ARP, ICMP and DNS runs and then
failed the new TCP one: `TCP: GET / from www.example.com -- no HTTP answer`,
with `tcp debug: segments 3, first 0 byte(s)`.  The handshake had worked (the
server acknowledged the request), so the request was on the wire and the answer
was not arriving.

The cause was in `net_tcp_recv()`: it handed the caller's buffer straight to the
poll, so a segment larger than the caller's remaining space was *dropped* --
and a dropped segment is never acknowledged, so the peer retransmitted it for
ever.  Neither test server could have shown this: they send 93 and 94 bytes,
while a real server sends a full MSS, and this page's first segment was 1400
bytes into the 512-byte request buffer.

The fix is a receive buffer belonging to the connection: `net_conn.rx[NET_TCP_MSS]`.
`net_tcp_recv()` takes one whole segment off the wire, acknowledges it, and then
serves the caller's buffer out of `rx` in as many pieces as it takes; the
advertised window is `NET_TCP_MSS`, so the peer cannot exceed that buffer.
After the fix the same binary reports `TCP: GET / from www.example.com ->
HTTP/1.1 200 OK  (511 bytes)` -- a real page, from a real server, over real
firmware.

The lesson is not "test earlier".  It is that **the shape of a test decides
which bugs are reachable**: a canned answer is never bigger than the caller's
buffer, so it cannot find a buffer-size bug.  The two small servers were still
worth writing -- they let the harness test TCP at all, in six seconds, and they
keep the client honest about the handshake -- but the bug was found by the
server we did not write.

## What is deliberately not done yet

* **A DHCP client on the 16-bit side.**  `NETWIRE.COM` sends a DISCOVER and
  prints the OFFER; it does not adopt the address or keep a lease.  `NETBOOT.EXE`
  does both, from the native side, but a real-mode TSR-less client would need the
  same code written twice.
* **TCP beyond one connection.**  The client in `sdk/include/uefidos/net.h`
  opens one connection: in order, no options, no window scaling, no reassembly,
  no retransmission of *data* (only the SYN is retried) and no server side.  It
  is sized for a request/response conversation such as HTTP, not for a
  long-lived stream over a lossy link.
* **Interrupt-driven operation.**  `IMR` is stored but nothing raises IRQ 5, so
  a driver that waits for an interrupt will hang.  Polling is the contract; the
  `WIRE_SKIP_EVERY` fix above is part of keeping that contract honest.
* **A Windows network driver.**  2.03/2.10 still open no `.DRV` for the card
  (they never ask for one, see `docs/windows1x.md`), so Windows does not see a
  network.  `mTCP`-style DOS programs and our own SDK can use it today.

## Shell and stick

| | |
| --- | --- |
| `NET` | card registers, MAC, ring pointers, counters, last ARP target, last frame head |
| `RUN64 TOOLS\NETPROBE.EXE` | the six-check network probe, native 32/64-bit (on the USB stick) |
| `RUN64 TOOLS\NETBOOT.EXE [--dns NAME] [--http HOST [--path /x]]` | DHCP -> ARP -> ICMP, then a name and a TCP page: no address assumed, so it is the test for real hardware |
| `TOOLS\NET16.COM` | the same card from 16-bit DOS: DP8390 registers + `INT 7Fh` |
| `docs/cpp11.md` | the C++11 side of the same SDK the probe is written in |

## When the firmware NIC has no carrier: the first real-machine report (1.28.1)

The first run of NETBOOT.EXE on a real laptop came back with the most
informative sentence this project has produced:

> 系统成功接管了主板固件的物理网卡，看到mac地址了，但是是link DOWN
> (the system took over the firmware's NIC and read its MAC, but the link is DOWN)

That is the firmware path working and the medium not existing: the machine is a
Wi-Fi one, and SNP knows nothing about association, so `MediaPresent` is false
while `CurrentAddress` is perfectly readable. Two things were wrong with how we
answered that.

**The medium line did not name it.**  `nic_pick_media()` set `g_wire = 1`
whenever an SNP instance answered, so packets went to a NIC with no carrier --
every DHCP retransmit died and the run ended with a silent timeout.  Now a NIC
that is present but has no link keeps its MAC (it is the real one, and seeing it
is how the user knew the firmware path worked) and puts the frames back on the
in-emulator LAN, so the programs still run on that laptop.  The medium line says
so, in the shell (`NET`) and in the browser/boot test:

```
medium: virtual LAN inside the emulator, because the firmware NIC has NO LINK
       (a Wi-Fi adapter reports no carrier under SNP; the MAC above is that
       card's real one.  Plug in Ethernet or a USB Ethernet adapter to reach
       your own router.)
```

`svc->net_media()` grew **bit 2 = `NET_MEDIUM_NIC_DOWN`** for it (DOS API stays
1.07 -- the word was already a bit field), and the closing NOTE of NETBOOT
explains the same thing where the verdict is printed.

**A machine can publish more than one interface.**  `snp_open()` used
`LocateProtocol()`, which returns one arbitrary SNP instance.  On a laptop with a
dock or a USB Ethernet adapter that is how a working wire gets missed: the
Wi-Fi instance is found first, its link is down, and the live interface right
beside it is never looked at.  The firmware path now enumerates every handle
with `LocateHandleBuffer(ByProtocol)` and `HandleProtocol`, opens the first one
whose `MediaPresent` is true, and only falls back to "anything that opens" when
none reports a carrier.  `LocateProtocol` remains the fallback for firmware
without a handle list.

The harness can reproduce the reported state exactly: `UEFIDOS_WIRE=down`
presents the card (MAC `52:54:46:44:4F:AA`, SNP "opened") with no carrier, which
is what `MediaPresent = false` looks like from the guest.  All three paths are
now checked:

| `UEFIDOS_WIRE` | medium line | lease |
|---|---|---|
| unset | `virtual LAN inside the emulator  <-- NOT your cable` | 10.0.2.15 (vnet) |
| `1` | `PHYSICAL WIRE -- frames go through the firmware NIC, link up` | 192.168.1.50 (wire) |
| `down` | `virtual LAN ... because the firmware NIC has NO LINK` | 10.0.2.15 (vnet) |

`NETBOOT: 8 ok, 0 failed` in all three, and the medium line says which one it
was -- which is the whole point of printing it.

## Which card was that? (1.28.2)

"MAC read, link DOWN" is not a diagnosis until you know *which* interface was
read.  This laptop has two, and now that the host OS could be asked, here is the
inventory the firmware sits on top of:

| adapter | MAC | state |
|---|---|---|
| Realtek PCIe GbE Family Controller (wired) | `30-C5-99-0F-F9-4C` | media disconnected -- no cable |
| Realtek 8852CE WiFi 6E PCI-E NIC | `9C-C7-D3-8B-CC-CE` | connected, 192.168.1.228/24 |

The wireless one carries the LAN: gateway and DHCP server `192.168.1.1`,
netmask `255.255.255.0`.  The wired port is present with **no cable in it**, so
the firmware NIC we opened reported no carrier for the simplest possible reason.
SNP knows nothing about Wi-Fi association, so on this machine neither interface
can be up until a cable goes into the GbE port.

`NET` now lists the interfaces instead of only the one it took:

```
NET: firmware interfaces: 2
NET:   #0  MAC 9c:c7:d3:8b:cc:ce  media: no carrier
NET:   #1  MAC 30:c5:99:0f:f9:4c  media: no carrier
```

`plat_net_ifaces()` / `plat_net_iface(idx, mac6, media, chosen)` in `src/plat.h`
carry it; `snp_open()` fills them while it enumerates, so the table also says
`<- this run uses it` on the chosen line.  Harness check with the synthetic wire:

| `UEFIDOS_WIRE` | `NET` output |
|---|---|
| unset | `firmware NIC: no boot services (host build)` -- no interface list |
| `1` | `firmware interfaces: 1` / `#0  MAC 52:54:46:44:4f:aa  media: present   <- this run uses it` |
| `down` | `firmware interfaces: 1` / `#0  MAC 52:54:46:44:4f:aa  media: no carrier   <- this run uses it` |
