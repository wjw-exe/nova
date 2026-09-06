; NovaOS -- kernel entry point (32 bit protected mode)
;
; The linker places .text.entry at 0x100000 and stage2 jumps straight
; there, so _start MUST be the very first thing in this section.
; Keep it that way -- any helper goes after _start.

BITS 32

section .text.entry
global _start
extern kmain
extern __bss_start
extern __bss_end
extern __stack_top

%define COM1 0x3F8

_start:
    mov esp, __stack_top
    mov ebp, esp

    mov al, 'A'                  ; reached the kernel entry
    call serc

    ; clear the BSS
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    shr ecx, 2
    xor eax, eax
    rep stosd

    mov al, 'B'                  ; bss cleared
    call serc

    call kmain

.hang:
    cli
    hlt
    jmp .hang

; ------------------------------------------------------------------
;  serial debug helper -- always keep this AFTER _start
; ------------------------------------------------------------------
serc:                            ; al = character, preserves everything
    push edx
    push eax
    mov edx, COM1 + 5
.w: in  al, dx
    test al, 0x20
    jz   .w
    pop  eax
    mov  edx, COM1
    out  dx, al
    pop  edx
    ret
