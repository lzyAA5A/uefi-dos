/* arena.asm -- ARENA.COM: print the DOS memory chain the way a program sees it.
 *
 * A guest that says "out of memory" is nearly always looking at a chain that
 * is not shaped the way it expects, and the classic way to find out is to walk
 * it yourself: INT 21h AH=52h returns ES:BX = the DOS list of lists, whose
 * first word is the first memory control block (MCB).  Each MCB is
 *
 *   +0     'M' (more blocks follow) or 'Z' (last block)
 *   +1..2  owner PSP (0000 = free)
 *   +3..4  size in paragraphs (16-byte units)
 *   +8..15 the owner's program name, space padded
 *
 * and a block covering segments X..X+size has its MCB at X-1.
 *
 * This tool exists because Windows 2.x walks exactly this chain itself instead
 * of calling AH=48h, so when 2.03 claims there is no memory the chain is the
 * first thing to look at -- on the host harness and on real hardware alike.
 *
 * Built by build/mkbench.ps1 (as --32 / ld -m i386pe / objcopy -O binary):
 * this mingw binutils has no 16-bit ELF emulation.  All data lives in .text,
 * because objcopy --only-section=.text would drop a separate data section.
 */
    .code16
    .intel_syntax noprefix
    .section .text,"ax"
    .global _start

_start:
    mov ax, cs
    mov ds, ax
    cld

    lea si, msg_banner
    call puts

    /* where does DOS say the chain starts? */
    mov ah, 0x52
    int 0x21
    mov ax, word ptr es:[bx]
    mov word ptr [g_seg], ax
    test ax, ax
    jnz .Lhave

    lea si, msg_nochain
    call puts
    jmp .Ldone

.Lhave:
    lea si, msg_first
    call puts
    mov ax, word ptr [g_seg]
    call put_hex4
    call crlf
    lea si, msg_head
    call puts

    mov word ptr [g_blocks], 0
    mov word ptr [g_freekb], 0
    mov word ptr [g_frees], 0
    mov byte ptr [g_bad], 0

.Liter:
    mov ax, word ptr [g_seg]
    test ax, ax
    jz .Lsummary
    inc word ptr [g_blocks]

    call put_hex4                    /* the MCB segment */
    mov al, ' '
    call put_ch

    mov es, word ptr [g_seg]
    mov al, byte ptr es:[0]
    mov byte ptr [g_tag], al
    cmp al, 'M'
    jae .Ltag1
    mov al, '.'
.Ltag1:
    cmp al, 'Z'
    jbe .Ltag2
    mov al, '.'
.Ltag2:
    call put_ch
    mov al, ' '
    call put_ch

    /* owner: 0000 means this block is free */
    lea si, msg_owner
    call puts
    mov es, word ptr [g_seg]
    mov ax, word ptr es:[1]
    mov word ptr [g_owner], ax
    call put_hex4

    /* size in paragraphs, then the same size in KB (paragraphs >> 6) */
    lea si, msg_size
    call puts
    mov es, word ptr [g_seg]
    mov ax, word ptr es:[3]
    mov word ptr [g_size], ax
    call put_hex4
    mov al, '('
    call put_ch
    mov ax, word ptr [g_size]
    mov cl, 6
    shr ax, cl
    call put_dec
    mov al, 'K'
    call put_ch
    mov al, ')'
    call put_ch
    mov al, ' '
    call put_ch

    /* the owner's name, eight bytes, space padded */
    lea si, msg_name
    call puts
    xor bx, bx
.Lname:
    mov es, word ptr [g_seg]
    mov al, byte ptr es:[bx + 8]
    cmp al, 0x20
    jb .Lnamedot
    cmp al, 0x7E
    jbe .Lnameout
.Lnamedot:
    mov al, '.'
.Lnameout:
    call put_ch
    inc bx
    cmp bx, 8
    jb .Lname
    mov al, 0x27
    call put_ch
    call crlf

    mov ax, word ptr [g_owner]
    test ax, ax
    jnz .Lnotfree
    inc word ptr [g_frees]
    mov ax, word ptr [g_size]
    mov cl, 6
    shr ax, cl
    add word ptr [g_freekb], ax
.Lnotfree:

    mov al, byte ptr [g_tag]
    cmp al, 'Z'
    je .Lsummary

    /* advance: next MCB = this one + 1 + size */
    mov es, word ptr [g_seg]
    mov ax, word ptr es:[3]
    add ax, word ptr [g_seg]
    inc ax
    cmp ax, word ptr [g_seg]
    jbe .Lbroken
    mov word ptr [g_seg], ax
    cmp word ptr [g_blocks], 200
    jae .Lbroken
    jmp .Liter

.Lbroken:
    mov byte ptr [g_bad], 1
    lea si, msg_broken
    call puts
    jmp .Lsummary

.Lsummary:
    lea si, msg_blocks
    call puts
    mov ax, word ptr [g_blocks]
    call put_dec
    lea si, msg_freepart
    call puts
    mov ax, word ptr [g_frees]
    call put_dec
    lea si, msg_freekb
    call puts
    mov ax, word ptr [g_freekb]
    call put_dec
    lea si, msg_freekbend
    call puts

    cmp byte ptr [g_bad], 0
    jne .Lverdictbad
    cmp word ptr [g_frees], 0
    jne .Lverdictok
    cmp word ptr [g_blocks], 1
    jne .Lverdictnofree
    lea si, msg_single
    call puts
    jmp .Ldone
.Lverdictnofree:
    lea si, msg_nofree
    call puts
    jmp .Ldone
.Lverdictbad:
    lea si, msg_badverdict
    call puts
    jmp .Ldone
.Lverdictok:
    lea si, msg_ok
    call puts

.Ldone:
    lea si, msg_footer
    call puts
    mov ax, 0x4C00                  /* leave through the shell */
    int 0x21

/* ---------------- helpers ---------------- */

put_ch:
    /* print AL, keeping the registers a caller may care about */
    push ax
    push dx
    mov dl, al
    mov ah, 0x02
    int 0x21
    pop dx
    pop ax
    ret

crlf:
    mov al, 0x0D
    call put_ch
    mov al, 0x0A
    call put_ch
    ret

puts:
    /* print the '$'-terminated string at DS:SI */
    push ax
    push si
.Lputs1:
    mov al, byte ptr [si]
    inc si
    cmp al, '$'
    je .Lputs2
    call put_ch
    jmp .Lputs1
.Lputs2:
    pop si
    pop ax
    ret

put_hex4:
    /* print AX as four hex digits */
    push ax
    push bx
    push cx
    mov bx, ax
    mov cx, 4
.Lhex1:
    rol bx, 1
    rol bx, 1
    rol bx, 1
    rol bx, 1
    mov al, bl
    and al, 0x0F
    cmp al, 10
    jb .Lhex2
    add al, 'A' - 10 - '0'
.Lhex2:
    add al, '0'
    call put_ch
    loop .Lhex1
    pop cx
    pop bx
    pop ax
    ret

put_dec:
    /* print AX as unsigned decimal */
    push ax
    push bx
    push cx
    push dx
    mov bx, 10
    xor cx, cx
.Ldec1:
    xor dx, dx
    div bx
    push dx
    inc cx
    test ax, ax
    jnz .Ldec1
.Ldec2:
    pop ax
    add al, '0'
    call put_ch
    loop .Ldec2
    pop dx
    pop cx
    pop bx
    pop ax
    ret

/* ---------------- data (all inside .text) ---------------- */

msg_banner:
    .asciz "ARENA: the DOS memory chain a program gets from INT 21h AH=52h$"
msg_first:
    .asciz "\r\nfirst MCB . $"
msg_head:
    .asciz "  MCB tag owner size(kb) name\r\n$"
msg_owner:
    .asciz " owner=$"
msg_size:
    .asciz " size=$"
msg_name:
    .asciz " name='$"
msg_blocks:
    .asciz "blocks=$"
msg_freepart:
    .asciz " free blocks=$"
msg_freekb:
    .asciz " free $"
msg_freekbend:
    .asciz " KB\r\n$"
msg_nochain:
    .asciz "AH=52h returned no chain at all (DOS has not built one)$"
msg_broken:
    .asciz "\r\nchain does not advance -- the arena is corrupt\r\n$"
msg_nofree:
    .asciz "the arena is split into several blocks but none is free, so a\r\n"
    .asciz "program that walks this chain itself (Windows 2.x does) sees no\r\n"
    .asciz "memory at all, however much is left.\r\n$"
msg_single:
    .asciz "normal start-up state: this program owns all of conventional memory\r\n"
    .asciz "(DOS gives it one block; AH=4Ah splits the free tail off, which is\r\n"
    .asciz "what every DOS program does before it allocates).\r\n$"
msg_badverdict:
    .asciz "the chain is broken, so any memory manager walking it is lost.\r\n$"
msg_ok:
    .asciz "at least one block is free, so the chain is walkable.\r\n$"
msg_footer:
    .asciz "(layout: +0 tag, +1 owner PSP, +3 size in paragraphs, data at MCB+1)\r\n$"

    .align 2
g_seg:      .word 0
g_blocks:   .word 0
g_frees:    .word 0
g_freekb:   .word 0
g_owner:    .word 0
g_size:     .word 0
g_tag:      .byte 0
g_bad:      .byte 0
