.intel_syntax noprefix
.text

.globl asm_parse_udp_packet
.globl asm_find_jpeg_bounds
.globl asm_mirror_bgra32

# int asm_parse_udp_packet(const uint8_t* pkt [rcx], uint32_t len [edx], ParsedPacket* out [r8])
# Returns 1 if valid packet parsed, 0 if invalid/too short.
asm_parse_udp_packet:
    test    rcx, rcx
    jz      .parse_invalid
    test    r8, r8
    jz      .parse_invalid
    cmp     edx, 8
    jb      .parse_invalid

    # Zero-initialize ParsedPacket (36 bytes = 4*8 + 4)
    xor     eax, eax
    mov     qword ptr [r8 + 0], rax
    mov     qword ptr [r8 + 8], rax
    mov     qword ptr [r8 + 16], rax
    mov     qword ptr [r8 + 24], rax
    mov     dword ptr [r8 + 32], eax

    # Check magic byte pkt[0] == 0x66 ('f')
    movzx   eax, byte ptr [rcx]
    cmp     eax, 0x66
    je      .parse_ext_66

    # --- Legacy 8-byte header ---
    # pkt[0]=frame_id, pkt[1]=eof, pkt[2]=total_packets, pkt[3]=accel
    mov     dword ptr [r8 + 0], 1           # kind = 1
    mov     dword ptr [r8 + 4], 8           # payload_offset = 8
    lea     r9d, [rdx - 8]                  # payload_len = len - 8
    mov     dword ptr [r8 + 8], r9d
    mov     dword ptr [r8 + 12], eax        # frame_id = pkt[0]
    movzx   r10d, byte ptr [rcx + 3]
    mov     dword ptr [r8 + 20], r10d       # accel = pkt[3]
    mov     byte ptr [r8 + 31], 1           # format = 1 (MJPEG)
    movzx   r10d, byte ptr [rcx + 1]
    mov     byte ptr [r8 + 32], r10b        # eof = pkt[1]
    movzx   r10d, byte ptr [rcx + 2]
    mov     byte ptr [r8 + 33], r10b        # total_packets = pkt[2]
    mov     eax, 1
    ret

.parse_ext_66:
    cmp     edx, 24
    jb      .parse_invalid

    # chunk_len at pkt[14..15]
    movzx   r9d, word ptr [rcx + 14]
    lea     r10d, [r9d + 24]
    cmp     r10d, edx
    ja      .parse_len_clamp
    jmp     .parse_ext_fill

.parse_len_clamp:
    # Clamp payload_len to len - 24 if firmware reports padded length
    lea     r9d, [rdx - 24]

.parse_ext_fill:
    mov     dword ptr [r8 + 0], 2           # kind = 2
    mov     dword ptr [r8 + 4], 24          # payload_offset = 24
    mov     dword ptr [r8 + 8], r9d         # payload_len

    movzx   eax, byte ptr [rcx + 1]         # frag_type (1=start/single, 2=end, 3=mid)
    mov     byte ptr [r8 + 30], al
    cmp     al, 2
    sete    r10b
    mov     byte ptr [r8 + 32], r10b        # eof = (frag_type == 2)

    movzx   eax, byte ptr [rcx + 2]         # format
    mov     byte ptr [r8 + 31], al

    movzx   eax, byte ptr [rcx + 3]         # frame_id (u8)
    mov     dword ptr [r8 + 12], eax

    mov     eax, dword ptr [rcx + 4]        # total_size (u32)
    mov     dword ptr [r8 + 16], eax

    movzx   eax, word ptr [rcx + 8]         # width
    mov     word ptr [r8 + 26], ax
    movzx   eax, word ptr [rcx + 10]        # height
    mov     word ptr [r8 + 28], ax

    movzx   eax, word ptr [rcx + 12]        # seq
    mov     word ptr [r8 + 24], ax

    mov     eax, dword ptr [rcx + 16]       # accel
    mov     dword ptr [r8 + 20], eax

    mov     eax, 1
    ret

.parse_invalid:
    xor     eax, eax
    ret


# int asm_find_jpeg_bounds(const uint8_t* buf [rcx], uint32_t len [edx],
#                          uint32_t* out_start [r8], uint32_t* out_end [r9])
# Finds first FF D8 and last FF D9 in buf[0..len). Returns 1 if both found, 0 otherwise.
asm_find_jpeg_bounds:
    test    rcx, rcx
    jz      .jpeg_fail
    cmp     edx, 4
    jb      .jpeg_fail

    xor     r10d, r10d                      # i = 0
    lea     r11d, [edx - 1]                 # limit = len - 1

.find_soi_loop:
    cmp     r10d, r11d
    jae     .jpeg_fail
    cmp     word ptr [rcx + r10], 0xD8FF    # little-endian FF D8
    je      .found_soi
    inc     r10d
    jmp     .find_soi_loop

.found_soi:
    test    r8, r8
    jz      .scan_eoi
    mov     dword ptr [r8], r10d

.scan_eoi:
    lea     eax, [edx - 2]                  # j = len - 2
    add     r10d, 2                         # minimum end >= start + 2

.find_eoi_loop:
    cmp     eax, r10d
    jb      .jpeg_fail
    cmp     word ptr [rcx + rax], 0xD9FF    # little-endian FF D9
    je      .found_eoi
    dec     eax
    jmp     .find_eoi_loop

.found_eoi:
    add     eax, 2                          # exclusive end index
    test    r9, r9
    jz      .jpeg_ok
    mov     dword ptr [r9], eax

.jpeg_ok:
    mov     eax, 1
    ret

.jpeg_fail:
    xor     eax, eax
    ret


# void asm_mirror_bgra32(uint32_t* pixels [rcx], int width [edx], int height [r8d])
# Mirrors a 32-bit BGRA image horizontally in-place.
asm_mirror_bgra32:
    test    rcx, rcx
    jz      .mirror_done
    cmp     edx, 1
    jle     .mirror_done
    test    r8d, r8d
    jle     .mirror_done

    push    rbx
    push    rsi
    push    rdi

    mov     r9d, edx                        # r9 = width
    shl     r9, 2                           # r9 = row_stride_bytes = width * 4

.row_loop:
    mov     rsi, rcx                        # left ptr
    lea     rdi, [rcx + r9 - 4]             # right ptr

.col_loop:
    cmp     rsi, rdi
    jae     .next_row
    mov     eax, dword ptr [rsi]
    mov     ebx, dword ptr [rdi]
    mov     dword ptr [rsi], ebx
    mov     dword ptr [rdi], eax
    add     rsi, 4
    sub     rdi, 4
    jmp     .col_loop

.next_row:
    add     rcx, r9
    dec     r8d
    jnz     .row_loop

    pop     rdi
    pop     rsi
    pop     rbx

.mirror_done:
    ret
