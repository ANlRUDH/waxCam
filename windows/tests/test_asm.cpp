#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "camera_client.hpp"

int main() {
    // 1. Test legacy 8-byte packet parsing
    {
        uint8_t pkt[16] = { 42, 1, 3, 0x7A, 0, 0, 0, 0, 0xFF, 0xD8, 1, 2, 3, 4, 0xFF, 0xD9 };
        ParsedPacket p{};
        assert(asm_parse_udp_packet(pkt, sizeof(pkt), &p) == 1);
        assert(p.kind == 1);
        assert(p.payload_offset == 8);
        assert(p.payload_len == 8);
        assert(p.frame_id == 42);
        assert(p.eof == 1);
        assert(p.total_packets == 3);
        assert(p.accel == 0x7A);
    }

    // 2. Test extended 0x66 24-byte packet parsing
    {
        uint8_t pkt[32]{};
        pkt[0] = 0x66;
        pkt[1] = 2;     // frag_type = end
        pkt[2] = 1;     // MJPEG
        pkt[3] = 9;     // frame_id
        uint32_t total = 1024;
        std::memcpy(pkt + 4, &total, 4);
        uint16_t w = 640, h = 480, seq = 5, clen = 8;
        std::memcpy(pkt + 8, &w, 2);
        std::memcpy(pkt + 10, &h, 2);
        std::memcpy(pkt + 12, &seq, 2);
        std::memcpy(pkt + 14, &clen, 2);
        uint32_t accel = 0x12345678;
        std::memcpy(pkt + 16, &accel, 4);

        ParsedPacket p{};
        assert(asm_parse_udp_packet(pkt, sizeof(pkt), &p) == 1);
        assert(p.kind == 2);
        assert(p.payload_offset == 24);
        assert(p.payload_len == 8);
        assert(p.frag_type == 2);
        assert(p.eof == 1);
        assert(p.frame_id == 9);
        assert(p.total_size == 1024);
        assert(p.width == 640 && p.height == 480);
        assert(p.seq == 5);
        assert(p.accel == 0x12345678);
    }

    // 3. Test short/invalid packets
    {
        uint8_t tiny[7]{};
        ParsedPacket p{};
        assert(asm_parse_udp_packet(tiny, sizeof(tiny), &p) == 0);
        uint8_t short66[23]{ 0x66 };
        assert(asm_parse_udp_packet(short66, sizeof(short66), &p) == 0);
    }

    // 4. Test JPEG bounds scanner
    {
        uint8_t buf[] = { 0x00, 0x11, 0xFF, 0xD8, 0xAA, 0xBB, 0xFF, 0xD9, 0x00 };
        uint32_t s = 0, e = 0;
        assert(asm_find_jpeg_bounds(buf, sizeof(buf), &s, &e) == 1);
        assert(s == 2 && e == 8);

        uint8_t bad[] = { 0x00, 0x00, 0xFF, 0xD8 };
        assert(asm_find_jpeg_bounds(bad, sizeof(bad), &s, &e) == 0);
    }

    // 5. Test BGRA32 horizontal mirror
    {
        uint32_t img[6] = {
            1, 2, 3,
            4, 5, 6
        };
        asm_mirror_bgra32(img, 3, 2);
        assert(img[0] == 3 && img[1] == 2 && img[2] == 1);
        assert(img[3] == 6 && img[4] == 5 && img[5] == 4);
    }

    std::printf("All x86_64 ASM tests passed!\n");
    return 0;
}
