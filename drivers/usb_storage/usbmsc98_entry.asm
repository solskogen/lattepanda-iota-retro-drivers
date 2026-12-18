; usbmsc98_entry.asm - Open Watcom 32-bit VMM Control Thunk & VxDCall Helpers
; Target: Windows 98 / 98SE IOS Port Driver (usbmsc98.pdr)
; Assembler: Open Watcom v2 wasm (-zq -3p -mf)

.386p
.model flat

.code

extrn _UsbmscControlHandler:near

; VMM Control Dispatch:
;   Input:  EAX = VMM control message (DEVICE_INIT, SYS_DYNAMIC_DEVICE_INIT, ...)
;   Output: CF = 0 on success, CF = 1 on failure
;   Preserves EBX, ECX, EDX, ESI, EDI, EBP (per VMM contract)
public _UsbmscControlThunk
_UsbmscControlThunk proc near
    pushad
    push eax
    call _UsbmscControlHandler
    add  esp, 4
    test eax, eax
    popad
    jnz  short ctrl_fail
    clc
    ret
ctrl_fail:
    stc
    ret
_UsbmscControlThunk endp

; void __cdecl VxdIosRegister(const void *drp)
; Calls IOS_Register (Device 0x0010, Service 0x0007 -> 0x00100007, cdecl stack arg)
public _VxdIosRegister
_VxdIosRegister proc near
    push ebp
    mov  ebp, esp
    push ebx
    push esi
    push edi
    push dword ptr [ebp+8]
    int  20h
    dd   00100007h
    add  esp, 4
    pop  edi
    pop  esi
    pop  ebx
    pop  ebp
    ret
_VxdIosRegister endp

; uint32_t __cdecl VxdShellCallAtAppyTime(void *cb, uint32_t ref, uint32_t flags, uint32_t timeout)
; Calls _SHELL_CallAtAppyTime (Device 0x0017, Service 0x000E -> 0x0017000E, cdecl stack args)
public _VxdShellCallAtAppyTime
_VxdShellCallAtAppyTime proc near
    push ebp
    mov  ebp, esp
    push ebx
    push esi
    push edi
    push dword ptr [ebp+20]     ; ulTimeout
    push dword ptr [ebp+16]     ; dwFlags
    push dword ptr [ebp+12]     ; dwRefData
    push dword ptr [ebp+8]      ; pfnCallback
    int  20h
    dd   0017000Eh
    add  esp, 16
    pop  edi
    pop  esi
    pop  ebx
    pop  ebp
    ret
_VxdShellCallAtAppyTime endp

end
