/* net16.asm -- NET16: drive the emulated NE2000 the way a 16-bit DOS program
 * would, from inside the emulated 8086, and prove both entry points work.
 *
 * Two independent paths, both against the same silicon model (src/emu/nic.c):
 *
 *   1. DP8390 register programming -- what a real packet driver or an
 *      mTCP-style stack does: stop the card, program page 1 (physical address,
 *      CURR), program page 0 (PSTART/PSTOP/BNRY/TPSR), remote-DMA a whole
 *      Ethernet frame into card memory through the data port, arm TBCR/TXP,
 *      wait for PTX in ISR, then read the ring back through BNRY/CURR and
 *      remote-DMA the reply out.  Register numbers, the little-endian ring
 *      header and the 0x22 restart are the ones a real driver uses.
 *
 *   2. INT 7Fh -- the packet-driver-shaped gate: AH=00 probe (MAC in BX/DX/SI),
 *      AH=02 send (DS:SI, CX), AH=03 receive (ES:DI, CX), AH=04 counters.
 *
 * The virtual LAN answers ARP for 10.0.2.2, ICMP echo to 10.0.2.2 and UDP port 7
 * (see docs/network.md), so an echo request built byte by byte here comes back
 * as a real frame through the ring.
 *
 * Build (same toolchain detour as AUTOBANCH/XMSTEST, see build/mknet16.ps1):
 *   as --32 -o net16.o tools/net16.asm
 *   ld -m i386pe -Ttext 0x100 --image-base 0 -nostdlib -o net16.exe net16.o
 *   objcopy -O binary --only-section=.text net16.exe NET16.COM
 */

        .code16
        .intel_syntax noprefix
        .text
        .globl _start

        .set BASE,     0x300
        .set MEM,      0x4000            /* card buffer window 4000h..7FFFh */
        .set TXPAGE,   0x40
        .set RXPAGE,   0x46
        .set STOPAGE,  0x80

        .set R_CR,     0x00
        .set R_ISR,    0x07
        .set R_RSAR0,  0x08
        .set R_RSAR1,  0x09
        .set R_RBCR0,  0x0A
        .set R_RBCR1,  0x0B
        .set R_DATA,   0x10

        .set CR_STP,   0x01
        .set CR_TXP,   0x04
        .set CR_RREAD, 0x0A              /* page 0, start, NIC -> host */
        .set CR_RWRITE,0x12              /* page 0, start, host -> NIC */
        .set CR_START, 0x22              /* page 0, start, no DMA */
        .set CR_PAGE1, 0x61              /* page 1, stopped */

        .set ISR_PTX,  0x02

        .set MYIP3,    15
        .set GWIP3,    2

_start:
        mov     ax, cs
        mov     ds, ax
        mov     es, ax
        cld
        mov     dx, offset msg_banner
        call    puts

/* ================================================================== */
/* 1. register path                                                    */
/* ================================================================== */
        mov     dx, offset msg_init
        call    puts
        call    nic_init
        mov     dx, offset msg_init_ok
        call    puts

        call    build_ping
        mov     ax, TXPAGE
        mov     cl, 8
        shl     ax, cl                   /* AX = 4000h */
        mov     [g_dma_addr], ax
        mov     ax, [g_tx_len]
        mov     [g_dma_len], ax
        mov     si, offset tx_frame
        call    dma_write
        mov     ax, [g_tx_len]
        mov     [g_tbcr], ax
        mov     ax, TXPAGE
        mov     dx, BASE + 0x04          /* TPSR */
        call    outb
        call    nic_transmit
        test    ax, ax
        jz      reg_tx_fail
        mov     dx, offset msg_tx_ok
        call    puts

        mov     cx, 400
.Lwait:
        call    ring_pending
        test    ax, ax
        jnz     .Lgot
        dec     cx
        jnz     .Lwait
        mov     dx, offset msg_rx_timeout
        call    puts
        jmp     reg_done
.Lgot:
        call    ring_read
        mov     [g_rx_len], ax
        mov     dx, offset msg_ring
        call    puts
        mov     dl, [g_bnry]
        xor     dh, dh
        call    put_hex16
        mov     dx, offset msg_ring2
        call    puts
        mov     dl, [g_cur]
        xor     dh, dh
        call    put_hex16
        mov     dx, offset msg_ring3
        call    puts
        mov     al, [g_hdr]
        call    put_hex8
        mov     al, [g_hdr + 1]
        call    put_hex8
        mov     al, [g_hdr + 2]
        call    put_hex8
        mov     al, [g_hdr + 3]
        call    put_hex8
        mov     dx, offset msg_ring4
        call    puts
        mov     dx, [g_rx_len]
        call    put_hex16
        call    crlf
        mov     ax, [g_rx_len]
        test    ax, ax
        jz      reg_done
        mov     dx, offset msg_rx_ok
        call    puts
        mov     si, offset rx_frame
        call    check_ping
        test    ax, ax
        jz      .Lreg_pass
        mov     dx, offset msg_rx_bad
        call    puts
        jmp     reg_done
.Lreg_pass:
        mov     dx, offset msg_pass_a
        call    puts
        inc     word ptr [g_pass]
        jmp     reg_done
reg_tx_fail:
        mov     dx, offset msg_tx_fail
        call    puts
reg_done:

/* ================================================================== */
/* 2. INT 7Fh packet driver                                            */
/* ================================================================== */
        xor     ax, ax
        int     0x7f                     /* AH=00 probe */
        cmp     ax, 0x7F01
        je      .Lprobe_ok
        mov     dx, offset msg_no_pd
        call    puts
        jmp     pd_done
.Lprobe_ok:
        mov     dx, offset msg_pd_mac
        call    puts
        mov     dx, bx
        call    put_hex16
        mov     dx, si
        call    put_hex16
        call    crlf

        mov     ax, cs                   /* the probe returns its answer in
                                          * BX/CX/SI; make sure ES is ours again */
        mov     es, ax
        mov     ax, 0x0200
        mov     si, offset tx_frame
        mov     cx, [g_tx_len]
        int     0x7f
        test    ax, ax
        jz      .Lsend_ok
        mov     dx, offset msg_pd_send_fail
        call    puts
        jmp     pd_done
.Lsend_ok:
        mov     cx, 400
.Lpdwait:
        mov     ax, cs
        mov     es, ax
        mov     ax, 0x0300
        mov     di, offset pd_frame
        mov     dx, 1514
        int     0x7f
        test    ax, ax
        jnz     .Lpdgot
        dec     cx
        jnz     .Lpdwait
        mov     dx, offset msg_pd_timeout
        call    puts
        jmp     pd_done
.Lpdgot:
        mov     [g_rx_len], ax
        mov     dx, offset msg_pd_rx
        call    puts
        mov     si, offset pd_frame
        call    check_pd
        test    ax, ax
        jz      .Lpd_pass
        mov     dx, offset msg_pd_bad
        call    puts
        jmp     pd_done
.Lpd_pass:
        mov     dx, offset msg_pass_b
        call    puts
        inc     word ptr [g_pass]
        mov     ax, 0x0400
        int     0x7f
        mov     [g_txcnt], ax
        mov     [g_rxcnt], bx
        mov     dx, offset msg_pd_count
        call    puts
        mov     dx, [g_txcnt]
        call    put_hex16
        mov     dx, offset msg_pd_count2
        call    puts
        mov     dx, [g_rxcnt]
        call    put_hex16
        call    crlf
pd_done:

        mov     dx, offset msg_total
        call    puts
        mov     dx, [g_pass]
        call    put_hex16
        mov     dx, offset msg_total2
        call    puts
        mov     ax, 0x4c00
        int     0x21

/* ================================================================== */
/* card primitives                                                     */
/* ================================================================== */
outb:                                   /* AL = value, DX = port */
        out     dx, al
        ret

inb:                                    /* DX = port -> AL */
        in      al, dx
        ret

reg_w:                                  /* AL = value, DX = BASE + offset */
        out     dx, al
        ret

nic_init:
        mov     dx, BASE + 0x00          /* CR: stop, page 0 */
        mov     al, CR_STP
        call    reg_w
        mov     dx, BASE + 0x01          /* PSTART */
        mov     al, RXPAGE
        call    reg_w
        mov     dx, BASE + 0x02          /* PSTOP */
        mov     al, STOPAGE
        call    reg_w
        mov     dx, BASE + 0x03          /* BNRY */
        mov     al, RXPAGE
        call    reg_w
        mov     dx, BASE + 0x04          /* TPSR */
        mov     al, TXPAGE
        call    reg_w
        mov     dx, BASE + 0x07          /* ISR: clear every flag */
        mov     al, 0xFF
        call    reg_w
        mov     dx, BASE + 0x0F          /* IMR: polled only */
        xor     al, al
        call    reg_w
        mov     dx, BASE + 0x00          /* CR: page 1, stopped */
        mov     al, CR_PAGE1
        call    reg_w
        mov     dx, BASE + 0x01          /* PAR0..5 */
        mov     al, 0x52
        call    reg_w
        inc     dx
        mov     al, 0x54
        call    reg_w
        inc     dx
        mov     al, 0x46
        call    reg_w
        inc     dx
        mov     al, 0x44
        call    reg_w
        inc     dx
        mov     al, 0x4F
        call    reg_w
        inc     dx
        mov     al, 0x53
        call    reg_w
        mov     dx, BASE + 0x07          /* CURR: our model starts it on PSTART */
        mov     al, RXPAGE
        call    reg_w
        mov     dx, BASE + 0x00          /* CR: page 0, start */
        mov     al, CR_START
        call    reg_w
        ret

/* remote DMA setup shared by read and write; AL = CR value to arm it */
dma_setup:
        push    ax
        mov     dx, BASE + 0x07          /* clear ISR */
        mov     al, 0xFF
        call    reg_w
        mov     dx, BASE + R_RBCR0       /* count first: 0, then the real value
                                          * after RSAR, like the datasheet */
        xor     al, al
        call    reg_w
        mov     dx, BASE + R_RBCR1
        xor     al, al
        call    reg_w
        mov     dx, BASE + R_RSAR0
        mov     ax, [g_dma_addr]
        call    reg_w
        mov     dx, BASE + R_RSAR1
        mov     ax, [g_dma_addr]
        xchg    al, ah
        call    reg_w
        mov     dx, BASE + R_RBCR0
        mov     ax, [g_dma_len]
        call    reg_w
        mov     dx, BASE + R_RBCR1
        mov     ax, [g_dma_len]
        xchg    al, ah
        call    reg_w
        pop     ax
        mov     dx, BASE + 0x00
        call    reg_w
        ret

dma_write:                              /* DS:SI source */
        mov     [g_dma_src], si
        mov     al, CR_RWRITE
        call    dma_setup
        mov     cx, [g_dma_len]
        mov     si, [g_dma_src]
        mov     dx, BASE + R_DATA
.Ldw:
        lodsb
        out     dx, al
        dec     cx
        jnz     .Ldw
        ret

dma_read:                               /* ES:DI destination */
        mov     [g_dma_dst], di
        push    es
        mov     ax, cs
        mov     es, ax
        mov     di, [g_dma_dst]
        mov     al, CR_RREAD
        call    dma_setup
        mov     cx, [g_dma_len]
        mov     dx, BASE + R_DATA
.Ldr:
        in      al, dx
        stosb
        dec     cx
        jnz     .Ldr
        pop     es
        ret

nic_transmit:                           /* returns AX=1 when PTX came back */
        push    bx
        push    cx
        push    dx
        mov     dx, BASE + 0x05          /* TBCR0 */
        mov     ax, [g_tbcr]
        call    reg_w
        mov     dx, BASE + 0x06          /* TBCR1 */
        mov     ax, [g_tbcr]
        xchg    al, ah
        call    reg_w
        mov     dx, BASE + 0x00
        mov     al, CR_START | CR_TXP
        call    reg_w
        mov     cx, 200
.Ltxw:
        mov     dx, BASE + 0x07          /* reading ISR clears it */
        in      al, dx
        test    al, ISR_PTX
        jnz     .Lptx
        dec     cx
        jnz     .Ltxw
        xor     ax, ax
        jmp     .Ltxend
.Lptx:
        mov     ax, 1
.Ltxend:
        pop     dx
        pop     cx
        pop     bx
        ret

ring_pending:                           /* AX = 1 when BNRY != CURR */
        push    bx
        push    dx
        mov     dx, BASE + 0x03          /* BNRY (page 0) */
        in      al, dx
        mov     bl, al
        mov     dx, BASE + 0x00          /* flip to page 1 for CURR */
        mov     al, CR_PAGE1
        call    reg_w
        mov     dx, BASE + 0x07
        in      al, dx
        mov     bh, al
        mov     [g_cur], al
        mov     dx, BASE + 0x00
        mov     al, CR_START
        call    reg_w
        xor     ax, ax
        cmp     bl, bh
        je      .Lpend
        mov     ax, 1
.Lpend:
        pop     dx
        pop     bx
        ret

ring_read:                              /* AX = frame length, rx_frame filled */
        push    bx
        push    cx
        push    dx
        mov     dx, BASE + 0x03
        in      al, dx                   /* BNRY page */
        mov     [g_bnry], al
        xor     ah, ah
        mov     cl, 8
        shl     ax, cl                   /* AX = page << 8 == the bus address of
                                          * the ring header (0x4600 for page 46h);
                                          * the window base is NOT added -- that
                                          * address is already absolute, only
                                          * card memory 4000h..7FFFh is reachable */
        mov     [g_dma_addr], ax
        mov     word ptr [g_dma_len], 4
        mov     di, offset g_hdr
        call    dma_read
        mov     ax, [g_hdr + 2]          /* little-endian length */
        or      ax, ax
        jz      .Lrr_zero
        mov     [g_rx_len], ax
        sub     ax, 4
        mov     [g_dma_len], ax
        mov     ax, [g_dma_addr]
        add     ax, 4
        mov     [g_dma_addr], ax
        mov     di, offset rx_frame
        call    dma_read
        mov     al, [g_hdr + 1]          /* header: next page -> new BNRY */
        mov     dx, BASE + 0x00          /* page 0 first */
        push    ax
        mov     al, CR_START
        call    reg_w
        pop     ax
        mov     dx, BASE + 0x03
        call    reg_w
        mov     ax, [g_rx_len]
        sub     ax, 4
        jmp     .Lrr_end
.Lrr_zero:
        xor     ax, ax
.Lrr_end:
        pop     dx
        pop     cx
        pop     bx
        ret

/* ================================================================== */
/* frame construction and checking                                     */
/* ================================================================== */
build_ping:
        push    di
        push    si
        push    cx
        mov     di, offset tx_frame
        mov     cx, 50
        xor     al, al
        rep     stosb
        mov     di, offset tx_frame
        mov     si, offset gw_mac
        mov     cx, 6
        rep     movsb                    /* destination: the gateway */
        mov     si, offset my_mac
        mov     cx, 6
        rep     movsb                    /* source: us */
        mov     byte ptr [di], 0x08      /* ethertype IPv4, big-endian */
        mov     byte ptr [di + 1], 0x00
        add     di, 2
/* IPv4, 20 bytes, total length 36 */
        mov     byte ptr [di], 0x45
        mov     byte ptr [di + 1], 0x00
        mov     word ptr [di + 2], 0x2400
        mov     word ptr [di + 4], 0x0100
        mov     word ptr [di + 6], 0x0000
        mov     byte ptr [di + 8], 64
        mov     byte ptr [di + 9], 1
        mov     word ptr [di + 10], 0
        mov     byte ptr [di + 12], MYIP3 - 5   /* 10 */
        mov     byte ptr [di + 13], 0
        mov     byte ptr [di + 14], 2
        mov     byte ptr [di + 15], MYIP3
        mov     byte ptr [di + 16], MYIP3 - 5
        mov     byte ptr [di + 17], 0
        mov     byte ptr [di + 18], 2
        mov     byte ptr [di + 19], GWIP3
        mov     si, di
        mov     cx, 20
        call    cksum
        mov     [di + 10], ax
        add     di, 20
/* ICMP echo request, 16 bytes */
        mov     byte ptr [di], 8
        mov     byte ptr [di + 1], 0
        mov     word ptr [di + 2], 0
        mov     word ptr [di + 4], 0x3412   /* id 1234h ON THE WIRE: the field is
                                             * big-endian, so the little-endian
                                             * store has to write 34 12 */
        mov     word ptr [di + 6], 0x0100   /* seq 0001h on the wire */
        mov     byte ptr [di + 8], 'U'
        mov     byte ptr [di + 9], 'E'
        mov     byte ptr [di + 10], 'F'
        mov     byte ptr [di + 11], 'I'
        mov     byte ptr [di + 12], '-'
        mov     byte ptr [di + 13], 'D'
        mov     byte ptr [di + 14], 'O'
        mov     byte ptr [di + 15], 'S'
        mov     si, di
        mov     cx, 16
        call    cksum
        mov     [di + 2], ax
        mov     word ptr [g_tx_len], 50
        pop     cx
        pop     si
        pop     di
        ret

/* cksum: SI = buffer, CX = even byte count -> AX = one's complement sum with
 * its bytes swapped, so "mov [field], ax" stores it big-endian. */
cksum:
        push    si
        push    cx
        push    bx
        xor     bx, bx
.Lck:
        mov     ax, [si]
        xchg    al, ah
        add     bx, ax
        adc     bx, 0
        add     si, 2
        sub     cx, 2
        jnz     .Lck
.Lfold:
        mov     ax, bx
        and     ax, 0xF000
        jz      .Ldone
        and     bx, 0x0FFF
        mov     cl, 12
        shr     ax, cl
        add     bx, ax
        jmp     .Lfold
.Ldone:
        mov     ax, bx
        not     ax
        xchg    al, ah
        pop     bx
        pop     cx
        pop     si
        ret

/* check_ping: SI -> frame; AX = 0 when it is our ICMP echo reply */
check_ping:
        mov     ax, [g_rx_len]
        cmp     ax, 50
        jb      .Lcp_bad
        cmp     byte ptr [si + 12], 0x08
        jne     .Lcp_bad
        cmp     byte ptr [si + 13], 0x00
        jne     .Lcp_bad
        cmp     byte ptr [si + 23], 1    /* protocol = ICMP */
        jne     .Lcp_bad
        cmp     byte ptr [si + 34], 0    /* type 0 = echo reply */
        jne     .Lcp_bad
        cmp     byte ptr [si + 38], 0x12 /* our id, big-endian */
        jne     .Lcp_bad
        cmp     byte ptr [si + 39], 0x34
        jne     .Lcp_bad
        xor     ax, ax
        ret
.Lcp_bad:
        mov     ax, 1
        ret

/* check_pd: SI -> frame from INT 7Fh; AX = 0 when it is an IPv4 echo reply */
check_pd:
        mov     ax, [g_rx_len]
        cmp     ax, 50
        jb      .Lcpd_bad
        cmp     byte ptr [si + 12], 0x08
        jne     .Lcpd_bad
        cmp     byte ptr [si + 13], 0x00
        jne     .Lcpd_bad
        cmp     byte ptr [si + 23], 1
        jne     .Lcpd_bad
        cmp     byte ptr [si + 34], 0
        jne     .Lcpd_bad
        cmp     byte ptr [si + 38], 0x12
        jne     .Lcpd_bad
        cmp     byte ptr [si + 39], 0x34
        jne     .Lcpd_bad
        xor     ax, ax
        ret
.Lcpd_bad:
        mov     ax, 1
        ret

/* ================================================================== */
/* console                                                             */
/* ================================================================== */
puts:                                   /* DX -> '$' terminated string */
        mov     ah, 0x09
        int     0x21
        ret

crlf:
        mov     dx, offset msg_crlf
        mov     ah, 0x09
        int     0x21
        ret

/* Both printers format into g_hexbuf and hand the whole string to INT 21h
 * AH=09.  Emitting the digits one at a time with AH=02 put them out of order
 * (the two console paths do not share a buffer), which made every number land
 * one line late and turned the ring dump into nonsense. */
put_hex8:                               /* AL = byte, two hex digits */
        xor     ah, ah
        mov     bx, ax
        mov     cl, 8
        shl     bx, cl                   /* byte -> top of the 16-bit rotate */
        mov     cx, 2
        jmp     put_digits
put_hex16:                              /* DX = value, four hex digits */
        mov     bx, dx
        mov     cx, 4
put_digits:                             /* BX = value, CX = digit count */
        push    ax
        push    bx
        push    cx
        push    dx
        push    si
        mov     si, offset g_hexbuf
.Lhx:
        rol     bx, 4
        mov     ax, bx
        and     ax, 0x000F
        add     al, '0'
        cmp     al, '9'
        jbe     .Lhd
        add     al, 7
.Lhd:
        mov     [si], al
        inc     si
        loop    .Lhx
        mov     byte ptr [si], '$'
        mov     dx, offset g_hexbuf
        mov     ah, 0x09
        int     0x21
        pop     si
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        ret

/* ================================================================== */
/* data (must live in .text: PE pads sections to 4 KB)                 */
/* ================================================================== */
msg_banner:       .asciz  "NET16 -- emulated NE2000 driven from a 16-bit DOS program\r\n$"
msg_init:         .asciz  "net16: programming DP8390 registers (page 0/1, ring 46h..7Fh) ... $"
msg_init_ok:      .asciz  "done\r\n$"
msg_tx_ok:        .asciz  "net16: frame remote-DMA'd to 4000h, TBCR/TXP armed, PTX seen.\r\n$"
msg_tx_fail:      .asciz  "net16: transmit never reported PTX -- FAIL\r\n$"
msg_rx_timeout:   .asciz  "net16: no reply in the ring (BNRY == CURR) -- FAIL\r\n$"
msg_rx_ok:        .asciz  "net16: frame in the ring, header read, BNRY advanced.\r\n$"
msg_ring:         .asciz  "net16: ring bnry=$"
msg_ring2:        .asciz  " cur=$"
msg_ring3:        .asciz  " hdr=$"
msg_ring4:        .asciz  " read=$"
msg_rx_bad:       .asciz  "net16: reply frame is not our ICMP echo -- FAIL\r\n$"
msg_pass_a:       .asciz  "net16: [ok] register path: transmit, ring read, ICMP echo reply\r\n$"
msg_no_pd:        .asciz  "net16: INT 7Fh did not answer 7F01h -- FAIL\r\n$"
msg_pd_mac:       .asciz  "net16: packet driver MAC words $"
msg_pd_send_fail: .asciz  "net16: INT 7Fh send failed -- FAIL\r\n$"
msg_pd_timeout:   .asciz  "net16: INT 7Fh receive timed out -- FAIL\r\n$"
msg_pd_rx:        .asciz  "net16: INT 7Fh delivered a frame.\r\n$"
msg_pd_bad:       .asciz  "net16: INT 7Fh frame is not an IPv4 echo reply -- FAIL\r\n$"
msg_pass_b:       .asciz  "net16: [ok] packet driver path: probe, send, receive\r\n$"
msg_pd_count:     .asciz  "net16: counters: tx frames $"
msg_pd_count2:    .asciz  ", rx frames $"
msg_total:        .asciz  "net16: checks passed $"
msg_total2:       .asciz  " of 2\r\n$"
msg_crlf:         .asciz  "\r\n$"

my_mac:           .byte   0x52, 0x54, 0x46, 0x44, 0x4F, 0x53
gw_mac:           .byte   0x52, 0x55, 0x44, 0x4F, 0x53, 0x01

        .align  2
g_dma_addr:       .word   0
g_dma_len:        .word   0
g_dma_src:        .word   0
g_dma_dst:        .word   0
g_tbcr:           .word   0
g_tx_len:         .word   0
g_rx_len:         .word   0
g_pass:           .word   0
g_txcnt:          .word   0
g_rxcnt:          .word   0
g_hexbuf:         .space  8, 0
g_bnry:           .byte   0
g_cur:            .byte   0
        .align  2
g_hdr:            .space  8, 0
tx_frame:         .space  64, 0
rx_frame:         .space  1600, 0
pd_frame:         .space  1600, 0
