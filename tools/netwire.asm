/* netwire.asm -- NETWIRE: prove the card can reach the *wire*, not just the
 * virtual LAN, from a 16-bit DOS program.
 *
 * The test is deliberately address-independent: it does not know (or need) its
 * own IP address, a subnet or a gateway.  It broadcasts a DHCP DISCOVER through
 * INT 7Fh and waits for an OFFER.  That works in both media this machine can
 * have:
 *
 *   - virtual LAN (host harness, no firmware NIC): src/emu/nic.c answers
 *     itself -- an OFFER of 10.0.2.15/24, router and DNS 10.0.2.2, the same
 *     hand-out QEMU's user-mode network makes.
 *   - physical wire (UEFI build with a firmware NIC): the frame leaves through
 *     EFI_SIMPLE_NETWORK_PROTOCOL.Transmit() and the OFFER comes back through
 *     Receive(), so a pass means real TX and real RX on real hardware.
 *
 * Nothing here needs a working IP stack: the frame is assembled byte by byte
 * (Ethernet + IPv4 + UDP + BOOTP) and the reply is picked apart by hand.
 *
 * Build (same toolchain detour as AUTOBANC/NET16, see build/mknet16.ps1):
 *   as --32 -o netwire.o tools/netwire.asm
 *   ld -m i386pe -Ttext 0x100 --image-base 0 -nostdlib -o netwire.exe netwire.o
 *   objcopy -O binary --only-section=.text netwire.exe NETWIRE.COM
 */

        .code16
        .intel_syntax noprefix
        .text
        .globl _start

/* frame layout: Ethernet 14, IPv4 20, UDP 8, BOOTP 300 */
        .set LEN_ETH,   14
        .set LEN_IP,    20
        .set LEN_UDP,   8
        .set LEN_BOOTP, 300
        .set OFF_IP,    LEN_ETH
        .set OFF_UDP,   LEN_ETH + LEN_IP
        .set OFF_BOOTP, LEN_ETH + LEN_IP + LEN_UDP
        .set UDP_LEN,   LEN_UDP + LEN_BOOTP              /* 308 */
        .set IP_LEN,    LEN_IP + UDP_LEN                 /* 328 */
        .set FRAME_LEN, LEN_ETH + IP_LEN                 /* 342 */

        .set WAIT_TICKS, 55              /* ~3 s of BIOS timer ticks */

_start:
        mov     ax, cs
        mov     ds, ax
        mov     es, ax
        cld
        mov     dx, offset msg_banner
        call    puts

/* ---- 1. is there a packet driver at all? -------------------------- */
        mov     ah, 0x00
        int     0x7F
        cmp     ax, 0x7F01
        je      .have_pd
        mov     dx, offset msg_no_pd
        call    puts
        jmp     .fail
.have_pd:
        /* BX/DX/SI = MAC words, most significant byte first */
        mov     ax, bx
        xchg    al, ah
        mov     word ptr [my_mac], ax
        mov     ax, dx
        xchg    al, ah
        mov     word ptr [my_mac + 2], ax
        mov     ax, si
        xchg    al, ah
        mov     word ptr [my_mac + 4], ax
        mov     dx, offset msg_mac
        call    puts
        mov     si, offset my_mac
        call    put_mac
        mov     dx, offset msg_crlf
        call    puts

/* ---- 2. build the DISCOVER ---------------------------------------- */
        call    build_discover
        mov     dx, offset msg_send
        call    puts
        mov     dx, FRAME_LEN
        call    put_hex16
        mov     dx, offset msg_send2
        call    puts

        mov     cx, FRAME_LEN
        mov     si, offset tx_frame
        mov     ah, 0x02
        int     0x7F
        or      ax, ax
        jz      .sent
        mov     dx, offset msg_send_fail
        call    puts
        jmp     .fail
.sent:
        mov     dx, offset msg_sent
        call    puts

/* ---- 3. wait for an OFFER, one poll per timer tick ---------------- */
        call    get_tick
        mov     [g_t0], ax
        mov     [g_lastseen], ax
.poll:
        call    get_tick
        cmp     ax, [g_lastseen]
        je      .delay
        mov     [g_lastseen], ax
        call    try_offer
        jc      .offer
        call    get_tick
        sub     ax, [g_t0]
        cmp     ax, WAIT_TICKS
        jb      .poll
        jmp     .timeout
.delay:
        mov     cx, 0x0800               /* ~keep the spin cheap */
.delay2:
        loop    .delay2
        jmp     .poll

/* ---- 4. no answer ------------------------------------------------- */
.timeout:
        mov     dx, offset msg_timeout
        call    puts
        mov     dx, offset msg_timeout2
        call    puts
        mov     dx, offset msg_fail
        call    puts
        jmp     .fail

/* ---- 5. parse the OFFER ------------------------------------------- */
.offer:
        mov     dx, offset msg_offer
        call    puts
        mov     dx, offset msg_magic
        call    puts
        mov     dx, [g_xid + 2]
        call    put_hex16
        mov     dx, [g_xid]
        call    put_hex16
        mov     dx, offset msg_crlf
        call    puts

        mov     dx, offset msg_yourip
        call    puts
        mov     si, offset g_yiaddr
        call    put_ip

        mov     dx, offset msg_mask
        call    puts
        mov     si, offset g_mask
        call    put_ip

        mov     dx, offset msg_router
        call    puts
        mov     si, offset g_router
        call    put_ip

        mov     dx, offset msg_dns
        call    puts
        mov     si, offset g_dns
        call    put_ip

        mov     dx, offset msg_pass
        call    puts
        mov     dx, offset msg_pass2
        call    puts
        mov     ax, 0x4C00               /* DOS exit code 0 */
        int     0x21

.fail:
        mov     ax, 0x4C01               /* DOS exit code 1 */
        int     0x21

/* ================================================================== */
/* build_discover: fill tx_frame with Ethernet/IPv4/UDP/BOOTP         */
/* ================================================================== */
build_discover:
        mov     di, offset tx_frame
        mov     al, 0xFF                 /* dst: broadcast */
        mov     cx, 6
        rep     stosb
        mov     si, offset my_mac        /* src: our MAC */
        mov     cx, 6
        rep     movsb
        mov     byte ptr [di], 0x08      /* ethertype 0800 */
        mov     byte ptr [di + 1], 0x00
        add     di, 2                    /* -> OFF_IP */

        mov     byte ptr [di], 0x45      /* IPv4, 20-byte header */
        mov     byte ptr [di + 1], 0x00
        mov     word ptr [di + 2], 0x4801   /* total 328 (01 48) */
        mov     word ptr [di + 4], 0x0001   /* id */
        mov     byte ptr [di + 6], 0x40     /* don't fragment */
        mov     byte ptr [di + 7], 0x00
        mov     byte ptr [di + 8], 64      /* ttl */
        mov     byte ptr [di + 9], 17      /* UDP */
        mov     word ptr [di + 10], 0      /* checksum, filled below */
        mov     byte ptr [di + 12], 0      /* src 0.0.0.0 */
        mov     byte ptr [di + 13], 0
        mov     byte ptr [di + 14], 0
        mov     byte ptr [di + 15], 0
        mov     byte ptr [di + 16], 255    /* dst 255.255.255.255 */
        mov     byte ptr [di + 17], 255
        mov     byte ptr [di + 18], 255
        mov     byte ptr [di + 19], 255
        add     di, LEN_IP               /* -> OFF_UDP */

        mov     word ptr [di], 0x4400     /* sport 68 (00 44) */
        mov     word ptr [di + 2], 0x4300 /* dport 67 (00 43) */
        mov     word ptr [di + 4], 0x3401 /* length 308 (01 34) */
        mov     word ptr [di + 6], 0x0000 /* UDP checksum off */
        add     di, LEN_UDP              /* -> OFF_BOOTP */

        xor     al, al                   /* zero the BOOTP body */
        mov     cx, LEN_BOOTP
        rep     stosb

        mov     byte ptr [tx_frame + OFF_BOOTP], 1        /* BOOTREQUEST */
        mov     byte ptr [tx_frame + OFF_BOOTP + 1], 1    /* Ethernet */
        mov     byte ptr [tx_frame + OFF_BOOTP + 2], 6    /* hlen */
        mov     byte ptr [tx_frame + OFF_BOOTP + 3], 0    /* hops */
        mov     byte ptr [tx_frame + OFF_BOOTP + 4], 0x55 /* xid "UFID" */
        mov     byte ptr [tx_frame + OFF_BOOTP + 5], 0x46
        mov     byte ptr [tx_frame + OFF_BOOTP + 6], 0x49
        mov     byte ptr [tx_frame + OFF_BOOTP + 7], 0x44
        mov     byte ptr [tx_frame + OFF_BOOTP + 10], 0x80 /* broadcast flag */
        mov     byte ptr [tx_frame + OFF_BOOTP + 11], 0x00
        mov     si, offset my_mac
        mov     di, offset tx_frame + OFF_BOOTP + 28       /* chaddr */
        mov     cx, 6
        rep     movsb
        mov     byte ptr [tx_frame + OFF_BOOTP + 236], 0x63 /* magic cookie */
        mov     byte ptr [tx_frame + OFF_BOOTP + 237], 0x82
        mov     byte ptr [tx_frame + OFF_BOOTP + 238], 0x53
        mov     byte ptr [tx_frame + OFF_BOOTP + 239], 0x63
        mov     byte ptr [tx_frame + OFF_BOOTP + 240], 53   /* DHCP message */
        mov     byte ptr [tx_frame + OFF_BOOTP + 241], 1
        mov     byte ptr [tx_frame + OFF_BOOTP + 242], 1    /* DISCOVER */
        mov     byte ptr [tx_frame + OFF_BOOTP + 243], 55   /* param request */
        mov     byte ptr [tx_frame + OFF_BOOTP + 244], 3
        mov     byte ptr [tx_frame + OFF_BOOTP + 245], 1
        mov     byte ptr [tx_frame + OFF_BOOTP + 246], 3
        mov     byte ptr [tx_frame + OFF_BOOTP + 247], 6
        mov     byte ptr [tx_frame + OFF_BOOTP + 248], 255  /* end */

        mov     si, offset tx_frame + OFF_IP
        mov     cx, LEN_IP
        call    cksum
        mov     [tx_frame + OFF_IP + 10], ax
        ret

/* ================================================================== */
/* try_offer: poll INT 7Fh once.  Carry set = OFFER parsed.            */
/* ================================================================== */
try_offer:
        push    si
        push    di
        push    cx
        push    ax
        mov     cx, 1500
        mov     di, offset rx_frame
        mov     ah, 0x03
        int     0x7F
        or      ax, ax
        jz      .no
        cmp     ax, OFF_BOOTP + 240      /* need the cookie at least */
        jb      .no
        mov     [g_rx_len], ax
        mov     si, offset rx_frame
        cmp     byte ptr [si + 12], 0x08 /* ethertype 0800 */
        jne     .no
        cmp     byte ptr [si + 13], 0x00
        jne     .no
        cmp     byte ptr [si + OFF_IP], 0x45
        jne     .no
        cmp     byte ptr [si + OFF_IP + 9], 17   /* UDP */
        jne     .no
        cmp     byte ptr [si + OFF_UDP], 0x00    /* sport 67 */
        jne     .no
        cmp     byte ptr [si + OFF_UDP + 1], 0x43
        jne     .no
        cmp     byte ptr [si + OFF_UDP + 2], 0x00 /* dport 68 */
        jne     .no
        cmp     byte ptr [si + OFF_UDP + 3], 0x44
        jne     .no
        cmp     byte ptr [si + OFF_BOOTP], 2     /* BOOTREPLY */
        jne     .no
        cmp     byte ptr [si + OFF_BOOTP + 236], 0x63
        jne     .no
        cmp     byte ptr [si + OFF_BOOTP + 237], 0x82
        jne     .no
        cmp     byte ptr [si + OFF_BOOTP + 238], 0x53
        jne     .no
        cmp     byte ptr [si + OFF_BOOTP + 239], 0x63
        jne     .no
        /* copy the interesting fixed fields out first */
        push    si
        mov     di, offset g_xid
        add     si, OFF_BOOTP + 4
        mov     cx, 4
        rep     movsb
        mov     si, offset rx_frame + OFF_BOOTP + 16
        mov     di, offset g_yiaddr
        mov     cx, 4
        rep     movsb
        pop     si
        /* defaults in case the server omits an option */
        mov     byte ptr [g_mask], 255
        mov     byte ptr [g_mask + 1], 255
        mov     byte ptr [g_mask + 2], 255
        mov     byte ptr [g_mask + 3], 0
        mov     byte ptr [g_router], 0
        mov     byte ptr [g_router + 1], 0
        mov     byte ptr [g_router + 2], 0
        mov     byte ptr [g_router + 3], 0
        mov     byte ptr [g_dns], 0
        mov     byte ptr [g_dns + 1], 0
        mov     byte ptr [g_dns + 2], 0
        mov     byte ptr [g_dns + 3], 0
        mov     word ptr [g_offer], 0
        /* walk the option list */
        mov     bx, offset rx_frame + OFF_BOOTP + 240
        mov     cx, LEN_BOOTP - 240
.opt:
        cmp     cx, 2
        jb      .opt_done
        mov     al, [bx]
        cmp     al, 255                  /* end */
        je      .opt_done
        or      al, al                   /* pad */
        jz      .opt_pad
        mov     ah, [bx + 1]             /* option length */
        cmp     al, 53                   /* DHCP message type */
        jne     .opt_mask
        cmp     ah, 1
        jb      .opt_next
        cmp     byte ptr [bx + 2], 2     /* OFFER */
        jne     .opt_next
        mov     word ptr [g_offer], 1
        jmp     .opt_next
.opt_mask:
        cmp     al, 1                    /* subnet mask */
        jne     .opt_router
        cmp     ah, 4
        jb      .opt_next
        call    copy4
        mov     di, offset g_mask
        call    store4
        jmp     .opt_next
.opt_router:
        cmp     al, 3                    /* router */
        jne     .opt_dns
        cmp     ah, 4
        jb      .opt_next
        call    copy4
        mov     di, offset g_router
        call    store4
        jmp     .opt_next
.opt_dns:
        cmp     al, 6                    /* DNS */
        jne     .opt_next
        cmp     ah, 4
        jb      .opt_next
        call    copy4
        mov     di, offset g_dns
        call    store4
.opt_next:
        mov     al, [bx + 1]             /* option length, zero-extended */
        xor     ah, ah
        add     bx, ax
        add     bx, 2
        sub     cx, ax
        sub     cx, 2
        jmp     .opt
.opt_pad:
        inc     bx
        dec     cx
        jmp     .opt
.opt_done:
        cmp     word ptr [g_offer], 0
        je      .no
        pop     ax
        pop     cx
        pop     di
        pop     si
        stc
        ret
.no:
        pop     ax
        pop     cx
        pop     di
        pop     si
        clc
        ret

/* copy4: BX+2 -> the four bytes at [bx+2], into g_tmp4 */
copy4:
        push    si
        push    cx
        mov     si, bx
        add     si, 2
        mov     di, offset g_tmp4
        mov     cx, 4
        rep     movsb
        pop     cx
        pop     si
        ret
store4:                                  /* DI <- g_tmp4 */
        push    si
        push    cx
        mov     si, offset g_tmp4
        mov     cx, 4
        rep     movsb
        pop     cx
        pop     si
        ret

/* ================================================================== */
/* helpers                                                            */
/* ================================================================== */
get_tick:                                /* AX = low word of 0040:006Ch */
        push    es
        push    bx
        mov     bx, 0x40
        mov     es, bx
        mov     ax, es:[0x6C]
        pop     bx
        pop     es
        ret

cksum:                                   /* SI, CX -> AX (store as-is) */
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

/* hex2buf: AL -> two hex chars at [DI], DI advances two */
hex2buf:
        push    ax
        push    cx
        mov     ah, al
        mov     cl, 4
        shr     al, cl
        and     ah, 0x0F
        add     al, '0'
        cmp     al, '9'
        jbe     .Lh1
        add     al, 7
.Lh1:
        mov     [di], al
        inc     di
        add     ah, '0'
        cmp     ah, '9'
        jbe     .Lh2
        add     ah, 7
.Lh2:
        mov     [di], ah
        inc     di
        pop     cx
        pop     ax
        ret

/* dec2buf: AL -> 1..3 decimal chars at [DI], DI advances */
dec2buf:
        push    ax
        push    bx
        push    cx
        push    dx
        mov     ah, 0
        mov     bl, 100
        div     bl                       /* AL = hundreds, AH = rest */
        mov     cl, al
        mov     al, ah
        xor     ah, ah
        mov     bl, 10
        div     bl                       /* AL = tens, AH = ones */
        mov     bh, al
        mov     bl, ah                   /* BX = tens:ones */
        or      cl, cl
        jz      .Ld_tens
        mov     al, cl
        add     al, '0'
        mov     [di], al
        inc     di
        jmp     .Ld_always
.Ld_tens:
        or      bh, bh
        jz      .Ld_ones
.Ld_always:
        mov     al, bh
        add     al, '0'
        mov     [di], al
        inc     di
.Ld_ones:
        mov     al, bl
        add     al, '0'
        mov     [di], al
        inc     di
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        ret

/* put_mac: SI -> 6 bytes, printed as one string (no INT 10h: mixing the BIOS
 * teletype with INT 21h AH=09 puts the two halves on different cursor rows) */
put_mac:
        push    si
        push    di
        push    bp
        mov     di, offset g_line
        mov     bp, 6
.Lpm:
        mov     al, [si]
        call    hex2buf
        inc     si
        dec     bp
        jz      .Lpm_done
        mov     al, ':'
        mov     [di], al
        inc     di
        jmp     .Lpm
.Lpm_done:
        mov     byte ptr [di], '$'
        mov     dx, offset g_line
        call    puts
        pop     bp
        pop     di
        pop     si
        ret

put_ip:                                  /* SI -> 4 bytes, dotted decimal */
        push    si
        push    di
        push    bp
        mov     di, offset g_line
        mov     bp, 4
.Lpi:
        mov     al, [si]
        call    dec2buf
        inc     si
        dec     bp
        jz      .Lpi_done
        mov     al, '.'
        mov     [di], al
        inc     di
        jmp     .Lpi
.Lpi_done:
        mov     byte ptr [di], '$'
        mov     dx, offset g_line
        call    puts
        mov     dx, offset msg_crlf
        call    puts
        pop     bp
        pop     di
        pop     si
        ret

put_dec8:                                /* AL = 0..255 in decimal */
        push    ax
        push    bx
        push    cx
        push    dx
        mov     ah, 0
        mov     bl, 100
        div     bl                       /* AL = hundreds */
        mov     cl, al
        mov     al, ah
        mov     ah, 0
        mov     bl, 10
        div     bl                       /* AL = tens, AH = ones */
        mov     bx, ax                   /* BL = tens, BH = ones */
        or      cl, cl
        jz      .Lpd_tens
        mov     al, cl
        add     al, '0'
        mov     ah, 0x0E
        int     0x10
.Lpd_tens:
        or      cl, cl
        jnz     .Lpd_always
        or      bl, bl
        jz      .Lpd_ones
.Lpd_always:
        mov     al, bl
        add     al, '0'
        mov     ah, 0x0E
        int     0x10
.Lpd_ones:
        mov     al, bh
        add     al, '0'
        mov     ah, 0x0E
        int     0x10
        pop     dx
        pop     cx
        pop     bx
        pop     ax
        ret

puts:                                    /* DX -> '$' terminated string */
        push    ax
        mov     ah, 0x09
        int     0x21
        pop     ax
        ret

put_hex8:                                /* AL = byte, two hex digits */
        xor     ah, ah
        mov     bx, ax
        mov     cl, 8
        shl     bx, cl
        mov     cx, 2
        jmp     put_digits
put_hex16:                               /* DX = value, four hex digits */
        mov     bx, dx
        mov     cx, 4
put_digits:                              /* BX = value, CX = digit count */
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
msg_banner:    .asciz  "NETWIRE -- DHCP DISCOVER through the packet driver\r\n$"
msg_no_pd:     .asciz  "netwire: INT 7Fh did not answer 7F01h -- no packet driver\r\n$"
msg_mac:       .asciz  "netwire: card MAC $"
msg_send:      .asciz  "netwire: broadcasting DHCP DISCOVER, $"
msg_send2:     .asciz  " bytes\r\n$"
msg_send_fail: .asciz  "netwire: send failed -- the card refused the frame\r\n$"
msg_sent:      .asciz  "netwire: frame accepted by the driver, waiting for an OFFER\r\n$"
msg_offer:     .asciz  "netwire: DHCP OFFER received\r\n$"
msg_magic:     .asciz  "netwire:   transaction id $"
msg_yourip:    .asciz  "netwire:   your address   $"
msg_mask:      .asciz  "netwire:   subnet mask    $"
msg_router:    .asciz  "netwire:   router         $"
msg_dns:       .asciz  "netwire:   dns            $"
msg_pass:      .asciz  "netwire: [ok] DISCOVER -> OFFER: the card transmitted and received\r\n$"
msg_pass2:     .asciz  "netwire: [ok] DHCP path works on this medium\r\n$"
msg_timeout:   .asciz  "netwire: no DHCP OFFER within 3 seconds\r\n$"
msg_timeout2:  .asciz  "netwire: (no DHCP server on this wire, no link, or the frame never left)\r\n$"
msg_fail:      .asciz  "netwire: [fail] no offer received\r\n$"
msg_crlf:      .asciz  "\r\n$"

my_mac:        .byte   0x52, 0x54, 0x46, 0x44, 0x4F, 0x53
g_tmp4:        .space  4, 0
g_yiaddr:      .space  4, 0
g_mask:        .space  4, 0
g_router:      .space  4, 0
g_dns:         .space  4, 0
g_xid:         .space  4, 0
        .align  2
g_offer:       .word   0
g_t0:          .word   0
g_lastseen:    .word   0
g_rx_len:      .word   0
g_hexbuf:      .space  8, 0
g_line:        .space  40, 0
tx_frame:      .space  FRAME_LEN + 8, 0
rx_frame:      .space  1600, 0
