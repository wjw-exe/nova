; =====================================================================
;  NovaOS -- Stage 2 Bootloader  (loaded at 0x8000 by stage1)
;
;  Responsibilities
;    1. enable the A20 line
;    2. build an E820 memory map
;    3. pick a VBE graphics mode (32 bpp, linear framebuffer)
;    4. load the kernel flat binary  (LBA 65)  -> physical 0x100000
;    5. load the NovaFS ramdisk image (LBA 1024) -> physical 0x00400000
;    6. enter 32-bit protected mode and jump to 0x100000
;
;  Kernel header sector (LBA 64):
;      +0  u32   kernel size in sectors
;      +4  u32   ramdisk size in sectors
;      +8  u32   magic 'NVH1'
;
;  On entry to the kernel:  ebx = address of struct boot_info (0x6000)
; =====================================================================

BITS 16
ORG 0x8000

%define HDR_LBA        64
%define KERNEL_LBA     65
%define KERNEL_PHYS    0x00100000
%define RAMDISK_LBA    1024
%define RAMDISK_PHYS   0x00400000
%define BOOT_INFO      0x6000
%define E820_BUF       0x5000
%define VBE_INFO       0x2000
%define MODE_INFO      0x3000
%define STAGE_SEG      0x1000          ; 64 KiB staging buffer
%define STACK_TOP      0x200000

start:
    mov [boot_drive], dl

    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    call ser_init

    mov si, msg_stage2
    call print_str
    call enable_a20
    mov si, msg_a20ok
    call print_str
    call enter_unreal
    mov si, msg_unreal
    call print_str
    call do_e820
    mov si, msg_e820
    call print_str
    call setup_vbe
    call load_kernel
    call load_ramdisk
    call fill_boot_info
    mov si, msg_bi
    call print_str

    mov si, msg_pm
    call print_str
    call enter_pm

; =====================================================================
;  Text output (teletype, BIOS)
; =====================================================================
print_str:
    lodsb
    or al, al
    jz .done
    push ax
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    pop ax
    call ser_putc
    jmp print_str
.done:
    ret

; ---- 16550 UART at 0x3F8, 115200 8N1 ----
ser_init:
    push ax
    push dx
    mov dx, 0x3FB
    mov al, 0x80
    out dx, al
    mov dx, 0x3F8
    mov al, 0x01
    out dx, al
    mov dx, 0x3F9
    mov al, 0x00
    out dx, al
    mov dx, 0x3FB
    mov al, 0x03
    out dx, al
    mov dx, 0x3F9
    mov al, 0x00
    out dx, al
    mov dx, 0x3FA
    mov al, 0xC7
    out dx, al
    pop dx
    pop ax
    ret

ser_putc:                     ; al = character
    push dx
    push ax
    mov dx, 0x3FD
.wait:
    in al, dx
    test al, 0x20
    jz .wait
    pop ax
    mov dx, 0x3F8
    out dx, al
    pop dx
    ret

print_hex32:
    pusha
    mov ecx, 8
.loop:
    rol eax, 4
    push eax
    and al, 0x0F
    add al, '0'
    cmp al, '9'
    jbe .ok
    add al, 'A' - '0' - 10
.ok:
    push ax
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    pop ax
    call ser_putc
    pop eax
    loop .loop
    popa
    ret

; =====================================================================
;  A20
; =====================================================================
enable_a20:
    ; try the fast A20 port first
    in al, 0x92
    test al, 2
    jnz .done
    or al, 2
    and al, 0xFE
    out 0x92, al
    ; then the keyboard controller as a belt-and-braces measure
    call kbd_wait
    mov al, 0xAD
    out 0x64, al
    call kbd_wait
    mov al, 0xD0
    out 0x64, al
    call kbd_wait2
    in al, 0x60
    push ax
    call kbd_wait
    mov al, 0xD1
    out 0x64, al
    call kbd_wait
    pop ax
    or al, 2
    out 0x60, al
    call kbd_wait
    mov al, 0xAE
    out 0x64, al
    call kbd_wait
.done:
    ret

kbd_wait:
    in al, 0x64
    test al, 2
    jnz kbd_wait
    ret
kbd_wait2:
    in al, 0x64
    test al, 1
    jz kbd_wait2
    ret

; =====================================================================
;  Unreal mode -- FS becomes a flat 4 GiB data segment
; =====================================================================
enter_unreal:
    cli
    lgdt [tmp_gdt_desc]
    mov eax, cr0
    or al, 1
    mov cr0, eax
    mov bx, 0x10                      ; flat data selector
    mov fs, bx
    and al, 0xFE
    mov cr0, eax
    sti
    ret

; =====================================================================
;  E820 memory map
; =====================================================================
do_e820:
    mov di, E820_BUF
    xor ebx, ebx
    xor bp, bp
    mov edx, 0x0534D4150
    mov eax, 0xE820
    mov ecx, 24
    int 0x15
    jc .fail
    cmp eax, 0x534D4150
    jne .fail
    test ebx, ebx
    je .fail
    jmp .first

.next:
    mov eax, 0xE820
    mov ecx, 24
    int 0x15
    jc .done
    mov edx, 0x0534D4150

.first:
    ; skip zero length entries
    jcxz .skip
    cmp dword [di + 8], 0             ; length low
    jne .keep
    cmp dword [di + 12], 0            ; length high
    je .skip
.keep:
    inc bp
    add di, 24
.skip:
    test ebx, ebx
    jne .next
.done:
    mov [e820_count], bp
    ret

.fail:
    mov word [e820_count], 0
    ret

; =====================================================================
;  VBE graphics
; =====================================================================
setup_vbe:
    mov si, msg_vbe
    call print_str

    ; --- get controller info ---
    mov di, VBE_INFO
    mov ax, 0x4F00
    int 0x10
    cmp ax, 0x004F
    jne vbe_fallback
    cmp dword [VBE_INFO], 'VESA'
    jne vbe_fallback

    ; --- for each preferred resolution, walk the mode list ---
    mov byte [pref_idx], 0

.next_pref_all:
    movzx bx, byte [pref_idx]
    shl bx, 1
    mov ax, [pref_w + bx]
    mov [want_w], ax
    mov ax, [pref_h + bx]
    mov [want_h], ax

    ; Cache the mode list pointer.  The BIOS call inside try_mode can
    ; clobber ES, and pusha/popa does not save segment registers, so ES
    ; has to be reloaded on every iteration.
    mov ax, [VBE_INFO + 0x10]         ; segment of the mode list
    mov [mode_seg], ax
    mov ax, [VBE_INFO + 0x0E]         ; offset
    mov [mode_off], ax
    mov bx, [mode_off]

.scan:
    mov ax, [mode_seg]
    mov es, ax                        ; reload: try_mode's BIOS call may have changed ES
    mov ax, [es:bx]
    cmp ax, 0xFFFF
    je .next_pref
    push bx
    call try_mode
    pop bx
    jc .match
    add bx, 2
    jmp .scan

.next_pref:
    inc byte [pref_idx]
    cmp byte [pref_idx], 4
    jb .next_pref_all
    jmp vbe_fallback

.match:
    ; the accepted mode info is already in MODE_INFO, number in mode_found
    mov ax, [mode_found]
    and ax, 0x01FF
    or ax, 0x4000                     ; request the linear framebuffer
    mov bx, ax
    mov ax, 0x4F02
    int 0x10
    cmp ax, 0x004F
    jne vbe_fallback
    jmp vbe_grab

    ; try_mode: ax = mode number, carry set if it matches want_w/want_h
try_mode:
    pusha
    and eax, 0x01FF
    mov [cur_mode], eax
    mov cx, ax
    mov di, MODE_INFO
    mov ax, 0x4F01
    int 0x10
    cmp ax, 0x004F
    jne .no

    mov al, [MODE_INFO + 0x00]        ; attributes
    test al, 0x10                     ; graphics mode?
    jz .no
    test al, 0x80                     ; linear framebuffer?
    jz .no
    cmp byte [MODE_INFO + 0x19], 32   ; 32 bits per pixel
    jne .no
    ; memory model: 4 = direct colour, 6 = YUV/direct.  Some BIOSes
    ; fill in 6, so accept both rather than rejecting a good mode.
    mov al, [MODE_INFO + 0x1B]
    cmp al, 4
    je .mmok
    cmp al, 6
    jne .no
.mmok:
    mov ax, [MODE_INFO + 0x12]        ; width
    cmp ax, [want_w]
    jne .no
    mov ax, [MODE_INFO + 0x14]        ; height
    cmp ax, [want_h]
    jne .no

    mov ax, [cur_mode]
    mov [mode_found], ax
    popa
    stc
    ret
.no:
    popa
    clc
    ret

vbe_fallback:
    ; no usable mode list: try the classic mode numbers instead
    mov si, fallback_modes
.fb_loop:
    lodsw
    or ax, ax
    jz vbe_fb_fail
    push si
    push ax
    and ax, 0x01FF
    mov cx, ax
    mov di, MODE_INFO
    mov ax, 0x4F01
    int 0x10
    pop bx                            ; bx = original mode word
    pop si
    cmp ax, 0x004F
    jne .fb_loop
    test byte [MODE_INFO], 0x90
    jz .fb_loop
    cmp byte [MODE_INFO + 0x19], 32
    jb .fb_loop

    mov ax, bx
    and ax, 0x01FF
    or ax, 0x4000
    mov bx, ax
    mov ax, 0x4F02
    int 0x10
    cmp ax, 0x004F
    jne .fb_loop
    jmp vbe_grab

vbe_grab:
    mov si, msg_vbeok
    call print_str
    movzx eax, word [MODE_INFO + 0x12]
    mov [boot_info_fb_w], eax
    movzx eax, word [MODE_INFO + 0x14]
    mov [boot_info_fb_h], eax
    movzx eax, word [MODE_INFO + 0x10]
    mov [boot_info_fb_pitch], eax
    movzx eax, byte [MODE_INFO + 0x19]
    mov [boot_info_fb_bpp], eax
    mov eax, [MODE_INFO + 0x28]
    mov [boot_info_fb_addr], eax
    ret

vbe_fb_fail:
    mov si, msg_novesa
    call print_str
    mov dword [boot_info_fb_addr], 0
    mov dword [boot_info_fb_w], 0
    mov dword [boot_info_fb_h], 0
    mov dword [boot_info_fb_bpp], 0
    mov dword [boot_info_fb_pitch], 0
    ret

; =====================================================================
;  Disk loading
;
;  read_sectors:  eax = LBA, cx = count, es:di = buffer
; =====================================================================
read_sectors:
    pushad
    mov [dap_count], cx
    mov [dap_off], di
    mov [dap_seg], es
    mov [dap_lba], eax
    mov ah, 0x42
    mov dl, [boot_drive]
    mov si, dap
    int 0x13
    jnc .rs_ok
    push ax
    push si
    mov si, msg_rserr
    call print_str
    pop si
    pop ax
    call print_hex32
    push si
    mov si, msg_nl
    call print_str
    pop si
    popad
    stc
    ret
.rs_ok:
    popad
    clc
    ret

dap:
    db 0x10
    db 0x00
dap_count:  dw 0
dap_off:    dw 0
dap_seg:    dw 0
dap_lba:    dd 0
            dd 0

; ---------------------------------------------------------------
;  load_kernel: read the header sector, then the kernel to 1 MiB
; ---------------------------------------------------------------
load_kernel:
    mov si, msg_load
    call print_str

    ; header sector -> STAGE_SEG:0
    mov ax, STAGE_SEG
    mov es, ax
    xor di, di
    mov eax, HDR_LBA          ; set EAX last: the segment writes clobber AX
    mov cx, 1
    call read_sectors
    jc .fail

    ; read the header fields into registers first: while DS points at
    ; the staging segment, a store would land there instead of here
    push ds
    mov ax, STAGE_SEG
    mov ds, ax
    mov eax, [0]              ; kernel size in sectors
    mov ebx, [4]              ; ramdisk size in sectors
    pop ds
    mov [kernel_sectors], eax
    mov [ramdisk_sectors], ebx

    cmp dword [kernel_sectors], 0
    je .fail
    cmp dword [kernel_sectors], 2048        ; sanity: <= 1 MiB
    ja .fail

    mov eax, KERNEL_PHYS
    mov edx, KERNEL_LBA
    mov ecx, [kernel_sectors]
    call read_high
    jc .fail
    mov si, msg_kdone
    call print_str

    mov si, msg_kok
    call print_str
    ret
.fail:
    mov si, msg_kfail
    call print_str
    jmp hang

; ---------------------------------------------------------------
;  load_ramdisk: NovaFS image -> 4 MiB
; ---------------------------------------------------------------
load_ramdisk:
    mov eax, [ramdisk_sectors]
    or eax, eax
    jz .none
    cmp eax, 8192                            ; <= 4 MiB
    ja .none

    mov eax, RAMDISK_PHYS
    mov edx, RAMDISK_LBA
    mov ecx, [ramdisk_sectors]
    call read_high
    jc .none
    mov si, msg_rok
    call print_str
    ret
.none:
    mov dword [ramdisk_sectors], 0
    mov si, msg_rnone
    call print_str
    ret

; ---------------------------------------------------------------
;  read_high:  eax = destination linear, edx = LBA, ecx = sectors
;              carry set on failure
; ---------------------------------------------------------------
read_high:                      ; eax = dest, edx = LBA, ecx = sectors
    mov [read_dest], eax
.next:
    or ecx, ecx
    jz .ok
    cmp ecx, 32
    jbe .last
    push ecx
    mov ecx, 32
    jmp .do
.last:
    push ecx
.do:
    ; read into the staging buffer
    mov [tmp_sectors], ecx
    mov ax, STAGE_SEG
    mov es, ax
    xor di, di
    mov eax, edx              ; LBA, after the segment writes
    mov cx, [tmp_sectors]
    call read_sectors
    jc .fail

    ; copy staging -> high memory through FS
    mov edi, [read_dest]
    mov ecx, [tmp_sectors]
    shl ecx, 9
    shr ecx, 2                       ; dwords
    push ds
    mov ax, STAGE_SEG
    mov ds, ax
    xor si, si
.copy:
    mov eax, [ds:si]
    mov [fs:edi], eax
    add si, 4
    add edi, 4
    dec ecx
    jnz .copy
    pop ds

    mov eax, [tmp_sectors]
    shl eax, 9
    add [read_dest], eax
    add edx, [tmp_sectors]
    pop ecx
    sub ecx, [tmp_sectors]
    jmp .next
.ok:
    clc
    ret
.fail:
    pop ecx
    stc
    ret

; =====================================================================
;  Boot info block
; =====================================================================
fill_boot_info:
    mov edi, BOOT_INFO
    mov eax, 'NOVA'
    mov [fs:edi + 0], eax

    mov eax, [boot_info_fb_addr]
    mov [fs:edi + 4], eax
    mov eax, [boot_info_fb_pitch]
    mov [fs:edi + 8], eax
    mov eax, [boot_info_fb_w]
    mov [fs:edi + 12], eax
    mov eax, [boot_info_fb_h]
    mov [fs:edi + 16], eax
    mov eax, [boot_info_fb_bpp]
    mov [fs:edi + 20], eax

    ; conventional + extended memory (fall back to E820 on failure)
    mov eax, 0
    mov [fs:edi + 24], eax
    mov eax, [e820_count]
    mov [fs:edi + 40], eax
    mov dword [fs:edi + 44], E820_BUF

    ; sum the usable regions above 1 MiB from the map
    call sum_memory
    mov eax, [mem_high_kb]
    mov [fs:edi + 28], eax

    mov eax, RAMDISK_PHYS
    mov [fs:edi + 32], eax
    mov eax, [ramdisk_sectors]
    shl eax, 9
    mov [fs:edi + 36], eax
    mov dword [fs:edi + 36], 0
    mov eax, [ramdisk_sectors]
    shl eax, 9
    mov [fs:edi + 36], eax

    movzx eax, byte [boot_drive]
    mov [fs:edi + 48], eax
    mov eax, [kernel_sectors]
    mov [fs:edi + 52], eax
    ret

sum_memory:
    pusha
    mov dword [mem_high_kb], 0
    mov cx, [e820_count]
    or cx, cx
    jz .bios_fallback
    mov ebx, E820_BUF
.loop:
    cmp dword [ebx + 16], 1           ; type 1 = usable
    jne .skip
    mov eax, [ebx]                    ; base low
    mov edx, [ebx + 4]                ; base high
    or edx, edx
    jnz .skip                         ; ignore > 4 GiB
    cmp eax, 0x00100000
    jae .add_all
    mov eax, 0x00100000
    jmp .add_all
.add_all:
    ; length = min(end, 4 GiB) - start
    mov esi, [ebx + 8]
    mov edi, [ebx + 12]
    or edi, edi
    jnz .skip
    add esi, [ebx]                    ; end = base + length (low 32 bits)
    jc .skip
    cmp esi, eax
    jbe .skip
    sub esi, eax
    shr esi, 10                       ; bytes -> KiB
    add [mem_high_kb], esi
.skip:
    add ebx, 24
    dec cx
    jnz .loop
    cmp dword [mem_high_kb], 1024
    jae .done
.bios_fallback:
    ; INT 15h AX=E801h
    mov ax, 0xE801
    int 0x15
    jc .no_e801
    cmp ax, 0
    je .no_e801
    movzx eax, ax
    shl eax, 10                       ; 1 KiB blocks -> KiB
    mov [mem_high_kb], eax
.done:
    popa
    ret
.no_e801:
    mov dword [mem_high_kb], 32768    ; assume 32 MiB
    popa
    ret

; =====================================================================
;  Protected mode
; =====================================================================
enter_pm:
    cli
    lgdt [gdt32_desc]

    mov eax, cr0
    or eax, 1
    mov cr0, eax

    jmp 0x08:pm_entry

BITS 32
pm_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, STACK_TOP
    mov ebp, esp

    ; clear the direction flag and hand over
    cld
    mov ebx, BOOT_INFO
    jmp 0x08:KERNEL_PHYS

BITS 16
hang:
    cli
    hlt
    jmp hang

; =====================================================================
;  Data
; =====================================================================
boot_drive:      db 0
pref_idx:        db 0
e820_count:      dw 0
cur_mode:        dw 0
mode_seg:        dw 0
mode_off:        dw 0
want_w:          dw 1024
want_h:          dw 768
mode_found:      dw 0
tmp_sectors:     dd 0
read_dest:       dd 0
kernel_sectors:  dd 0
ramdisk_sectors: dd 0
mem_high_kb:     dd 0

boot_info_fb_addr:  dd 0
boot_info_fb_pitch: dd 0
boot_info_fb_w:     dd 1024
boot_info_fb_h:     dd 768
boot_info_fb_bpp:   dd 32

pref_w:  dw 1024, 1280, 800, 640
pref_h:  dw  768, 1024, 600, 480

fallback_modes:
    dw 0x0118, 0x011B, 0x0142, 0x0115, 0x0112, 0x0101, 0x0000

msg_a20ok:  db ' a20', 13, 10, 0
msg_unreal: db ' unreal', 13, 10, 0
msg_e820:   db ' e820', 13, 10, 0
msg_bi:     db ' bootinfo', 13, 10, 0
msg_nl:     db 13, 10, 0
msg_stage2: db 'NovaOS stage2', 13, 10, 0
msg_vbe:    db 'video...', 0
msg_vbeok:  db 'ok', 13, 10, 0
msg_novesa: db 'none', 13, 10, 0
msg_load:   db 'kernel...', 0
msg_kok:    db 'ok', 13, 10, 0
msg_khdr:   db ' hdr ', 0
msg_kdone:  db ' loaded', 13, 10, 0
msg_rserr:  db ' read13 err ', 0
msg_kfail:  db 'KERNEL LOAD FAILED', 13, 10, 0
msg_rok:    db 'fs ok', 13, 10, 0
msg_rnone:  db 'no fs', 13, 10, 0
msg_pm:     db 'pm...', 13, 10, 0

; ---- GDT used only for unreal mode ----
tmp_gdt:
    dq 0x0000000000000000
    dq 0x0000000000000000
    dq 0x008F92000000FFFF        ; 0x10: flat data, 4 GiB
tmp_gdt_end:
tmp_gdt_desc:
    dw tmp_gdt_end - tmp_gdt - 1
    dd tmp_gdt

; ---- GDT for protected mode ----
gdt32:
    dq 0x0000000000000000        ; null
    dq 0x00CF9A000000FFFF        ; 0x08: code, 4 GiB, DPL 0
    dq 0x00CF92000000FFFF        ; 0x10: data, 4 GiB, DPL 0
    dq 0x00CFFA000000FFFF        ; 0x18: code, DPL 3
    dq 0x00CFF2000000FFFF        ; 0x20: data, DPL 3
gdt32_end:
gdt32_desc:
    dw gdt32_end - gdt32 - 1
    dd gdt32                     ; physical address (identity mapped)

times (63*512)-($-$$) db 0
