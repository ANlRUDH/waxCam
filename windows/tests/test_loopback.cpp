#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "camera_client.hpp"

int main() {
    WSADATA wsa{};
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    // Bind mock stream socket (127.0.0.1:18032) & mock battery socket (127.0.0.1:18033)
    SOCKET stream_srv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET bat_srv = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(stream_srv != INVALID_SOCKET && bat_srv != INVALID_SOCKET);

    DWORD timeout = 200;
    setsockopt(stream_srv, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    setsockopt(bat_srv, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    sockaddr_in sa1{};
    sa1.sin_family = AF_INET;
    sa1.sin_port = htons(18032);
    inet_pton(AF_INET, "127.0.0.1", &sa1.sin_addr);
    assert(bind(stream_srv, reinterpret_cast<const sockaddr*>(&sa1), sizeof(sa1)) == 0);

    sockaddr_in sa2{};
    sa2.sin_family = AF_INET;
    sa2.sin_port = htons(18033);
    inet_pton(AF_INET, "127.0.0.1", &sa2.sin_addr);
    assert(bind(bat_srv, reinterpret_cast<const sockaddr*>(&sa2), sizeof(sa2)) == 0);

    std::atomic<bool> stop_mock{false};
    std::atomic<bool> saw_start_cmd{false};
    std::atomic<bool> saw_stop_cmd{false};

    // Fake valid JPEG payload (minimal SOI + body + EOI)
    const std::vector<uint8_t> fake_jpeg = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00, 0x01, 0xFF, 0xD9 };

    std::thread mock_stream([&]() {
        uint8_t buf[64]{};
        sockaddr_in peer{};
        int plen = sizeof(peer);
        while (!stop_mock.load()) {
            int n = recvfrom(stream_srv, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&peer), &plen);
            if (n >= 4 && buf[0] == 0x99 && buf[1] == 0x99) {
                uint16_t cmd = static_cast<uint16_t>(buf[2] | (buf[3] << 8));
                if (cmd == 1) {
                    saw_start_cmd = true;
                    // Send a multi-packet 0x66 frame (frag_type 1 -> 3 -> 2)
                    uint32_t total = static_cast<uint32_t>(fake_jpeg.size());
                    auto send_frag = [&](uint8_t ftype, uint16_t seq, size_t off, size_t len) {
                        std::vector<uint8_t> pkt(24 + len, 0);
                        pkt[0] = 0x66;
                        pkt[1] = ftype;
                        pkt[2] = 1;
                        pkt[3] = 7; // frame_id
                        std::memcpy(pkt.data() + 4, &total, 4);
                        uint16_t w = 320, h = 240;
                        std::memcpy(pkt.data() + 8, &w, 2);
                        std::memcpy(pkt.data() + 10, &h, 2);
                        std::memcpy(pkt.data() + 12, &seq, 2);
                        uint16_t cl = static_cast<uint16_t>(len);
                        std::memcpy(pkt.data() + 14, &cl, 2);
                        std::memcpy(pkt.data() + 24, fake_jpeg.data() + off, len);
                        sendto(stream_srv, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0,
                               reinterpret_cast<const sockaddr*>(&peer), plen);
                    };
                    send_frag(1, 0, 0, 4);
                    send_frag(3, 1, 4, 5);
                    send_frag(2, 2, 9, fake_jpeg.size() - 9);
                } else if (cmd == 2) {
                    saw_stop_cmd = true;
                }
            }
        }
    });

    std::thread mock_bat([&]() {
        uint8_t buf[64]{};
        sockaddr_in peer{};
        int plen = sizeof(peer);
        while (!stop_mock.load()) {
            int n = recvfrom(bat_srv, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&peer), &plen);
            if (n >= 24 && buf[0] == 0x99 && buf[1] == 0x99 && buf[2] == 0x17 && buf[3] == 0x10) {
                uint8_t resp[24]{};
                resp[0] = 0x99; resp[1] = 0x99; resp[2] = 0x17; resp[3] = 0x10;
                int32_t pct = 87;
                uint32_t flags = 1; // bit0=1 -> discharging
                std::memcpy(resp + 8, &pct, 4);
                std::memcpy(resp + 16, &flags, 4);
                sendto(bat_srv, reinterpret_cast<const char*>(resp), sizeof(resp), 0,
                       reinterpret_cast<const sockaddr*>(&peer), plen);
            }
        }
    });

    std::atomic<int> cb_count{0};
    CameraClient client("127.0.0.1", 18032, 18033);
    client.start([&]() { cb_count++; }, false);

    for (int i = 0; i < 30 && cb_count.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    std::vector<uint8_t> got_jpeg;
    uint64_t got_seq = 0;
    assert(client.copy_latest_frame(got_jpeg, got_seq));
    assert(got_jpeg == fake_jpeg);
    assert(got_seq >= 1);

    CameraTelemetry tel = client.get_telemetry();
    assert(tel.connected);
    assert(tel.packet_mode == 2);
    assert(tel.width == 320 && tel.height == 240);
    assert(tel.battery_percent == 87);
    assert(!tel.charging);

    client.stop();
    stop_mock = true;
    mock_stream.join();
    mock_bat.join();

    assert(saw_start_cmd.load());
    assert(saw_stop_cmd.load());

    closesocket(stream_srv);
    closesocket(bat_srv);
    WSACleanup();

    std::printf("Loopback UDP + Battery integration test passed! (frames=%d, bat=%d%%)\n",
                cb_count.load(), tel.battery_percent);
    return 0;
}
