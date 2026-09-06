; ===============================================================
;  NovaOS -- Stage 1 Bootloader (MBR, 512 bytes)
;  BIOS loads this at 0x7C00. It loads Stage 2 from LBA 1..63
;  to 0x8000 and jumps to it.
; ===============================================================
BITS 16
ORG 0x7C00

%define STAGE2_LBA    1
%define STAGE2_SECT   63
%define STAGE2_LOAD   0x8000

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00
    sti
    mov [boot_drive], dl

    mov si, msg_boot
    call print_str


    ; ---- read stage 2, 16 sectors per BIOS call for safety ----
    mov dword [dap_lba], STAGE2_LBA
    mov word [remaining], STAGE2_SECT
    mov di, STAGE2_LOAD

.rloop:
    cmp word [remaining], 0
    je .done

    mov ax, [remaining]
    cmp ax, 16
    jbe .chunk
    mov ax, 16
.chunk:
    mov [chunk], ax
    mov cx, ax
    call read_sectors              ; [dap_lba], cx sectors -> es:di
    jc .diskerr

    ; advance the LBA by the chunk size
    xor eax, eax
    mov ax, [chunk]
    add [dap_lba], eax
    ; advance the destination by chunk * 512 bytes
    mov ax, [chunk]
    shl ax, 9
    add di, ax
    ; remaining -= chunk
    mov ax, [remaining]
    sub ax, [chunk]
    mov [remaining], ax
    jmp .rloop

.diskerr:
    mov si, msg_diskerr
    call print_str
    jmp halt

.done:
    mov si, msg_ok
    call print_str
    ; hand over: dl = boot drive
    mov dl, [boot_drive]
    jmp 0x0000:STAGE2_LOAD

halt:
    cli
.h: hlt
    jmp .h

; ---------------------------------------------------------------
; read_sectors : count in CX, dest ES:DI. Uses value in [dap_lba]
; ---------------------------------------------------------------
read_sectors:
    pusha
    mov [dap_count], cx
    mov [dap_off], di
    mov ax, es
    mov [dap_seg], ax
    mov ah, 0x42
    mov dl, [boot_drive]
    mov si, dap
    int 0x13
    popa
    ret

; ---------------------------------------------------------------
print_str:
    lodsb
    or al, al
    jz .done
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    jmp print_str
.done:
    ret

; ---------------------------------------------------------------
boot_drive: db 0
remaining:  dw 0
chunk:      dw 0

dap:
    db 0x10
    db 0x00
dap_count: dw 0
dap_off:   dw 0
dap_seg:   dw 0
dap_lba:   dd 0
           dd 0

msg_boot:    db 'NovaOS stage1', 13, 10, 0
msg_ok:      db 'ok', 13, 10, 0
msg_diskerr: db 'disk error!', 13, 10, 0

times 510 - ($ - $$) db 0
    dw 0xAA55
