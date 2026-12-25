; The start code of an MBR disk (`mbr_code`). It loads the first sector of the active partition and starts it.
; Assemble: nasm -f bin -o mbr.bin mbr.asm. The bytes are in `repair.rs` (MBR_CODE), and a test runs them in a small model of the processor.
; The BIOS loads the code to 0000:7C00, with the number of the disk in DL. The first sector of a partition gets the same, with its entry at DS:SI.
bits 16
org 0x600

        cli
        xor ax, ax
        mov ss, ax
        mov sp, 0x7C00
        mov ds, ax
        mov es, ax
        sti
        cld
        mov si, 0x7C00          ; the code makes room for the sector of the partition
        mov di, 0x600
        mov cx, 256
        rep movsw
        jmp 0:start
start:
        mov bp, 0x600 + 446     ; the first entry of the table
        mov cx, 4
.next:
        cmp byte [bp], 0x80
        je .active
        add bp, 16
        loop .next
        mov si, no_active
        jmp stop
.active:
        mov ax, [bp + 8]        ; the first sector of the partition
        mov [dap.sector], ax
        mov ax, [bp + 10]
        mov [dap.sector + 2], ax
        mov di, 3               ; three tries
.try:
        mov ah, 0x41            ; can the BIOS read by sector number?
        mov bx, 0x55AA
        push dx
        int 0x13
        pop dx
        jc .old
        cmp bx, 0xAA55
        jne .old
        test cl, 1
        jz .old
        mov word [dap + 2], 1   ; a BIOS can change the count after an error
        mov ah, 0x42
        mov si, dap
        push dx
        int 0x13
        pop dx
        jnc .loaded
        jmp .again              ; the other way can't reach each sector of a large disk
.old:
        mov ax, 0x0201          ; one sector by cylinder, head and sector
        mov bx, 0x7C00
        mov cx, [bp + 2]
        push dx
        mov dh, [bp + 1]
        int 0x13
        pop dx
        jnc .loaded
.again:
        xor ax, ax              ; reset the disk
        push dx
        int 0x13
        pop dx
        dec di
        jnz .try
        mov si, no_read
        jmp stop
.loaded:
        cmp word [0x7DFE], 0xAA55
        mov si, no_system
        jne stop
        mov si, bp
        jmp 0:0x7C00
stop:
        lodsb
        test al, al
        jz .end
        mov ah, 0x0E
        mov bx, 7
        int 0x10
        jmp stop
.end:
        int 0x18                ; the next device of the BIOS
        hlt
        jmp .end

no_active: db "No active partition.", 13, 10, 0
no_read:   db "The disk can't be read.", 13, 10, 0
no_system: db "The active partition has no system.", 13, 10, 0

align 4
dap:    db 16, 0
        dw 1
        dw 0x7C00, 0
.sector: dd 0, 0
end:
%if end - $$ > 440
%error "too long"
%endif
