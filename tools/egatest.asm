/* egatest.asm -- EGATEST.COM: drive the EGA planar pipeline with known patterns.
 *
 * Why this exists: Windows 2.03 draws its desktop through INT 10h mode 10h
 * (640x350x16, four planes at A0000) and the emulator grew that support in
 * 1.15.x.  "The 2.03 screen looks wrong" is then a question about the card, not
 * about Windows, and the only way to answer it is to exercise every write mode
 * with data whose expected picture is obvious:
 *
 *   rows   0.. 99  16 colour bars, one store per byte column, write mode 2
 *                  (the data byte's low nibble IS the pixel colour)
 *   rows 100..199  solid index 15, write mode 0, data FF
 *   rows 200..219  write mode 2 + bit mask F0: the left four pixels of every
 *                  byte become index 5, the right four stay black
 *   rows 300..319  write mode 1 (latch copy) after reading one white byte, so
 *                  the whole band must come out index 15
 *
 * The palette is programmed through INT 10h AX=1002h with the standard BIOS
 * 16-colour table, so the bars must appear as the familiar EGA colours.
 *
 * Built by build/mkbench.ps1 (as --32 / ld -m i386pe / objcopy -O binary).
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

    /* --- mode 10h: 640x350x16 --- */
    mov ax, 0x0010
    int 0x10

    /* --- standard 16-colour BIOS palette through INT 10h AX=1002h --- */
    push ds
    pop es
    lea dx, pal17
    mov ax, 0x1002
    int 0x10

    /* --- sequencer: map mask = 0Fh so one store reaches all four planes --- */
    mov dx, 0x3C4
    mov al, 2
    out dx, al
    inc dx
    mov al, 0x0F
    out dx, al

    /* --- graphics controller: write mode 2, bit mask FF --- */
    mov dx, 0x3CE
    mov al, 5
    out dx, al
    inc dx
    mov al, 2
    out dx, al

    mov dx, 0x3CE
    mov al, 8
    out dx, al
    inc dx
    mov al, 0xFF
    out dx, al

    /* --- rows 0..99: colour bars, write mode 2 (data low nibble = colour) --- */
    mov ax, 0xA000
    mov es, ax
    xor bx, bx                      /* plane byte offset */
    mov cx, 100                     /* rows */
.Lbarsrow:
    push cx
    lea si, bartab
    mov cx, 80                      /* 80 bytes = 640 pixels */
.Lbarscol:
    mov al, byte ptr [si]
    mov byte ptr es:[bx], al
    inc si
    inc bx
    loop .Lbarscol
    pop cx
    loop .Lbarsrow

    /* --- write mode 0 again --- */
    mov dx, 0x3CE
    mov al, 5
    out dx, al
    inc dx
    xor al, al
    out dx, al

    /* --- rows 100..199: solid FF (index 15 everywhere) --- */
    mov ax, 0xA000
    mov es, ax
    mov bx, 8000                    /* row 100 * 80 */
    mov cx, 8000                    /* 100 rows * 80 bytes */
    mov al, 0xFF
.Lfill:
    mov byte ptr es:[bx], al
    inc bx
    loop .Lfill

    /* --- rows 200..219: clear to 0 first --- */
    mov bx, 16000                   /* row 200 * 80 */
    mov cx, 1600                    /* 20 rows * 80 bytes */
    xor al, al
.Lclear:
    mov byte ptr es:[bx], al
    inc bx
    loop .Lclear

    /* --- then write mode 2 + bit mask F0 + colour 5 --- */
    mov dx, 0x3CE
    mov al, 5
    out dx, al
    inc dx
    mov al, 2
    out dx, al

    mov dx, 0x3CE
    mov al, 8
    out dx, al
    inc dx
    mov al, 0xF0
    out dx, al

    mov ax, 0xA000
    mov es, ax
    mov bx, 16000
    mov cx, 1600
    mov al, 0x05
.Lmask:
    mov byte ptr es:[bx], al
    inc bx
    loop .Lmask

    /* --- bit mask back to FF, write mode 0, load the latches from white --- */
    mov dx, 0x3CE
    mov al, 8
    out dx, al
    inc dx
    mov al, 0xFF
    out dx, al

    mov dx, 0x3CE
    mov al, 5
    out dx, al
    inc dx
    xor al, al
    out dx, al

    mov ax, 0xA000
    mov es, ax
    mov bx, 8000                    /* a byte of the white band */
    mov al, byte ptr es:[bx]        /* reading loads all four latches */

    /* --- write mode 1: latch copy into rows 300..319 --- */
    mov dx, 0x3CE
    mov al, 5
    out dx, al
    inc dx
    mov al, 1
    out dx, al

    mov bx, 24000                   /* row 300 * 80 */
    mov cx, 1600
    mov al, 0x00                    /* ignored in mode 1 */
.Llatch:
    mov byte ptr es:[bx], al
    inc bx
    loop .Llatch

    /* --- wait for a key so a frame dump can be taken --- */
    lea si, msg_ready
    call puts
    xor ah, ah
    int 0x16

    /* --- back to text mode and say so --- */
    mov ax, 0x0003
    int 0x10
    mov ax, cs
    mov ds, ax
    lea si, msg_done
    call puts
    mov ax, 0x4C00
    int 0x21

/* ---------------- helpers ---------------- */

put_ch:
    push ax
    push dx
    mov dl, al
    mov ah, 0x02
    int 0x21
    pop dx
    pop ax
    ret

puts:
    push ax
    push si
.Lputs1:
    mov al, byte ptr [si]
    cmp al, '$'
    je .Lputs2
    call put_ch
    inc si
    jmp .Lputs1
.Lputs2:
    pop si
    pop ax
    ret

/* ---------------- data (all inside .text) ---------------- */

msg_banner:
    .asciz "EGATEST: mode 10h planar writes\r\n$"
msg_ready:
    .asciz "patterns drawn -- press a key\r\n$"
msg_done:
    .asciz "EGATEST finished\r\n$"

    .align 2
/* the standard EGA BIOS palette: 16 registers plus the overscan byte */
pal17:
    .byte 0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x24, 0x2A
    .byte 0x15, 0x17, 0x1D, 0x1F, 0x35, 0x37, 0x3D, 0x3F
    .byte 0x00

/* five byte columns per colour, sixteen colours: 80 bytes */
bartab:
    .byte 0,0,0,0,0, 1,1,1,1,1, 2,2,2,2,2, 3,3,3,3,3
    .byte 4,4,4,4,4, 5,5,5,5,5, 6,6,6,6,6, 7,7,7,7,7
    .byte 8,8,8,8,8, 9,9,9,9,9, 10,10,10,10,10, 11,11,11,11,11
    .byte 12,12,12,12,12, 13,13,13,13,13, 14,14,14,14,14, 15,15,15,15,15
