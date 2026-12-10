#include <cstdint>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
inline void close_socket(SocketHandle s) { closesocket(s); }
inline void set_recv_timeout_ms(SocketHandle s, uint32_t ms) {
    DWORD tv = ms;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}
inline void set_recv_buf_size(SocketHandle s, int bytes) {
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
inline void close_socket(SocketHandle s) { close(s); }
inline void set_recv_timeout_ms(SocketHandle s, uint32_t ms) {
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(ms / 1000);
    tv.tv_usec = static_cast<suseconds_t>((ms % 1000) * 1000);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}
inline void set_recv_buf_size(SocketHandle s, int bytes) {
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
}
#endif

#include "camera_client.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>

#if !defined(WAXCAM_USE_X64_ASM)
int asm_parse_udp_packet(const uint8_t* pkt, uint32_t len, ParsedPacket* out) {
    if (!pkt || !out || len < 8) return 0;
    std::memset(out, 0, sizeof(*out));

    if (pkt[0] == 0x66) {
        if (len < 24) return 0;
        uint16_t clen = 0;
        std::memcpy(&clen, pkt + 14, 2);
        if (static_cast<uint32_t>(clen) + 24u > len) {
            clen = static_cast<uint16_t>(len - 24u);
        }
        out->kind = 2;
        out->payload_offset = 24;
        out->payload_len = clen;
        out->frag_type = pkt[1];
        out->eof = (pkt[1] == 2) ? 1 : 0;
        out->format = pkt[2];
        out->frame_id = pkt[3];
        std::memcpy(&out->total_size, pkt + 4, 4);
        std::memcpy(&out->width, pkt + 8, 2);
        std::memcpy(&out->height, pkt + 10, 2);
        std::memcpy(&out->seq, pkt + 12, 2);
        std::memcpy(&out->accel, pkt + 16, 4);
        return 1;
    }

    out->kind = 1;
    out->payload_offset = 8;
    out->payload_len = len - 8;
    out->frame_id = pkt[0];
    out->eof = pkt[1];
    out->total_packets = pkt[2];
    out->accel = pkt[3];
    out->format = 1;
    return 1;
}

int asm_find_jpeg_bounds(const uint8_t* buf, uint32_t len, uint32_t* out_start, uint32_t* out_end) {
    if (!buf || len < 4) return 0;
    uint32_t start = 0;
    bool found_soi = false;
    for (uint32_t i = 0; i + 1 < len; ++i) {
        if (buf[i] == 0xFF && buf[i + 1] == 0xD8) {
            start = i;
            found_soi = true;
            break;
        }
    }
    if (!found_soi) return 0;
    if (out_start) *out_start = start;

    for (uint32_t j = len - 2; j >= start + 2; --j) {
        if (buf[j] == 0xFF && buf[j + 1] == 0xD9) {
            if (out_end) *out_end = j + 2;
            return 1;
        }
    }
    return 0;
}
#endif

namespace {

constexpr uint32_t kMaxFrameBytes = 1024 * 1024; // 1 MiB max MJPEG frame

void build_cmd_packet(uint8_t out[24], uint16_t cmd, uint32_t seq) {
    std::memset(out, 0, 24);
    out[0] = 0x99;
    out[1] = 0x99;
    out[2] = static_cast<uint8_t>(cmd & 0xFF);
    out[3] = static_cast<uint8_t>((cmd >> 8) & 0xFF);
    out[4] = static_cast<uint8_t>(seq & 0xFF);
    out[5] = static_cast<uint8_t>((seq >> 8) & 0xFF);
    out[6] = static_cast<uint8_t>((seq >> 16) & 0xFF);
    out[7] = static_cast<uint8_t>((seq >> 24) & 0xFF);
}

sockaddr_in make_addr(const std::string& ip, uint16_t port) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, ip.c_str(), &addr.sin_addr);
    return addr;
}

} // namespace

CameraClient::CameraClient(std::string ip, uint16_t stream_port, uint16_t cmd_port)
    : ip_(std::move(ip)), stream_port_(stream_port), cmd_port_(cmd_port) {}

CameraClient::~CameraClient() {
    stop();
}

void CameraClient::start(FrameCallback on_frame, bool debug_log) {
    if (running_.exchange(true)) return;
    on_frame_ = std::move(on_frame);
    debug_log_ = debug_log;
    stream_thread_ = std::thread(&CameraClient::stream_loop, this);
    battery_thread_ = std::thread(&CameraClient::battery_loop, this);
}

void CameraClient::stop() {
    if (!running_.exchange(false)) return;
    if (stream_thread_.joinable()) stream_thread_.join();
    if (battery_thread_.joinable()) battery_thread_.join();
}

bool CameraClient::copy_latest_frame(std::vector<uint8_t>& out_jpeg, uint64_t& out_seq) {
    std::lock_guard<std::mutex> lk(frame_mtx_);
    if (latest_jpeg_.empty()) return false;
    out_jpeg = latest_jpeg_;
    out_seq = latest_seq_;
    return true;
}

CameraTelemetry CameraClient::get_telemetry() const {
    std::lock_guard<std::mutex> lk(telemetry_mtx_);
    return telemetry_;
}

void CameraClient::publish_frame(const uint8_t* data, uint32_t len, uint32_t mode, uint32_t accel, uint16_t w, uint16_t h) {
    uint32_t jpg_start = 0, jpg_end = 0;
    if (!asm_find_jpeg_bounds(data, len, &jpg_start, &jpg_end) || jpg_end <= jpg_start) {
        return;
    }

    {
        std::lock_guard<std::mutex> lk(frame_mtx_);
        latest_jpeg_.assign(data + jpg_start, data + jpg_end);
        latest_seq_++;
    }

    {
        std::lock_guard<std::mutex> lk(telemetry_mtx_);
        telemetry_.connected = true;
        telemetry_.frames_ok++;
        telemetry_.packet_mode = mode;
        telemetry_.accel = accel;
        if (w > 0 && h > 0) {
            telemetry_.width = w;
            telemetry_.height = h;
        }
    }

    if (on_frame_) on_frame_();
}

void CameraClient::stream_loop() {
    SocketHandle sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == kInvalidSocket) return;

    set_recv_timeout_ms(sock, 200);
    set_recv_buf_size(sock, 512 * 1024);

    sockaddr_in remote = make_addr(ip_, stream_port_);

    auto send_cmd = [&](uint16_t cmd) {
        uint8_t pkt[24];
        build_cmd_packet(pkt, cmd, 0);
        for (int i = 0; i < 3; ++i) {
            sendto(sock, reinterpret_cast<const char*>(pkt), sizeof(pkt), 0,
                   reinterpret_cast<const sockaddr*>(&remote), sizeof(remote));
        }
    };

    std::vector<uint8_t> pkt_buf(8192);
    std::vector<uint8_t> frame_buf;
    frame_buf.reserve(128 * 1024);

    bool legacy_active = false;
    uint32_t legacy_frame_id = 0;
    uint32_t legacy_pkt_count = 0;

    bool ext_active = false;
    uint32_t ext_frame_id = 0;
    uint16_t ext_last_seq = 0;
    uint32_t ext_expected_total = 0;

    auto last_keepalive = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    auto last_rx = std::chrono::steady_clock::now();
    auto fps_window_start = std::chrono::steady_clock::now();
    uint32_t last_frames_seen = 0;
    int debug_prints = 0;

    while (running_.load()) {
        auto now = std::chrono::steady_clock::now();
        if (now - last_keepalive >= std::chrono::milliseconds(900)) {
            send_cmd(1);
            last_keepalive = now;
        }

        auto fps_elapsed = std::chrono::duration<double>(now - fps_window_start).count();
        if (fps_elapsed >= 1.0) {
            std::lock_guard<std::mutex> lk(telemetry_mtx_);
            uint32_t delta = telemetry_.frames_ok - last_frames_seen;
            last_frames_seen = telemetry_.frames_ok;
            telemetry_.fps = static_cast<double>(delta) / fps_elapsed;
            if (now - last_rx > std::chrono::seconds(3)) {
                telemetry_.connected = false;
                telemetry_.fps = 0.0;
            }
            fps_window_start = now;
        }

        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(pkt_buf.data()),
                                          static_cast<int>(pkt_buf.size()), 0,
                                          reinterpret_cast<sockaddr*>(&from), &from_len));
        if (n <= 0) continue;

        last_rx = std::chrono::steady_clock::now();

        if (debug_log_ && debug_prints < 15) {
            debug_prints++;
            std::printf("[UDP %dB] ", n);
            for (int i = 0; i < (n < 24 ? n : 24); ++i) std::printf("%02X ", pkt_buf[i]);
            std::printf("\n");
            std::fflush(stdout);
        }

        ParsedPacket p{};
        if (!asm_parse_udp_packet(pkt_buf.data(), static_cast<uint32_t>(n), &p)) {
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(telemetry_mtx_);
            telemetry_.packets_rx++;
        }

        const uint8_t* payload = pkt_buf.data() + p.payload_offset;

        if (p.kind == 1) {
            ext_active = false;
            if (!legacy_active || p.frame_id != legacy_frame_id) {
                frame_buf.clear();
                legacy_active = true;
                legacy_frame_id = p.frame_id;
                legacy_pkt_count = 0;
            }
            if (frame_buf.size() + p.payload_len <= kMaxFrameBytes) {
                frame_buf.insert(frame_buf.end(), payload, payload + p.payload_len);
                legacy_pkt_count++;
            } else {
                frame_buf.clear();
                legacy_active = false;
            }

            if (p.eof == 1 && legacy_active) {
                if (p.total_packets == 0 || legacy_pkt_count == p.total_packets) {
                    publish_frame(frame_buf.data(), static_cast<uint32_t>(frame_buf.size()), 1, p.accel, 0, 0);
                }
                frame_buf.clear();
                legacy_active = false;
            }
        } else if (p.kind == 2) {
            legacy_active = false;

            if (p.frag_type == 1) {
                frame_buf.clear();
                ext_active = true;
                ext_frame_id = p.frame_id;
                ext_last_seq = p.seq;
                ext_expected_total = p.total_size;
                if (p.payload_len <= kMaxFrameBytes) {
                    frame_buf.insert(frame_buf.end(), payload, payload + p.payload_len);
                } else {
                    ext_active = false;
                }
                if (ext_active && (p.total_size > 0 && frame_buf.size() >= p.total_size)) {
                    publish_frame(frame_buf.data(), static_cast<uint32_t>(frame_buf.size()), 2, p.accel, p.width, p.height);
                    frame_buf.clear();
                    ext_active = false;
                }
            } else if (p.frag_type == 3 && ext_active && p.frame_id == ext_frame_id &&
                       p.seq == static_cast<uint16_t>(ext_last_seq + 1)) {
                if (frame_buf.size() + p.payload_len <= kMaxFrameBytes) {
                    frame_buf.insert(frame_buf.end(), payload, payload + p.payload_len);
                    ext_last_seq = p.seq;
                } else {
                    frame_buf.clear();
                    ext_active = false;
                }
            } else if (p.frag_type == 2 && ext_active && p.frame_id == ext_frame_id &&
                       p.seq == static_cast<uint16_t>(ext_last_seq + 1)) {
                if (frame_buf.size() + p.payload_len <= kMaxFrameBytes) {
                    frame_buf.insert(frame_buf.end(), payload, payload + p.payload_len);
                    if (ext_expected_total == 0 || frame_buf.size() == ext_expected_total) {
                        publish_frame(frame_buf.data(), static_cast<uint32_t>(frame_buf.size()), 2, p.accel, p.width, p.height);
                    }
                }
                frame_buf.clear();
                ext_active = false;
            } else {
                frame_buf.clear();
                ext_active = false;
            }
        }
    }

    send_cmd(2);
    close_socket(sock);
}

void CameraClient::battery_loop() {
    uint32_t seq = 1;
    while (running_.load()) {
        SocketHandle sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock != kInvalidSocket) {
            set_recv_timeout_ms(sock, 400);

            sockaddr_in remote = make_addr(ip_, cmd_port_);
            uint8_t req[24];
            build_cmd_packet(req, 0x1017, seq++);

            uint8_t resp[1024]{};
            for (int attempt = 0; attempt < 2 && running_.load(); ++attempt) {
                sendto(sock, reinterpret_cast<const char*>(req), sizeof(req), 0,
                       reinterpret_cast<const sockaddr*>(&remote), sizeof(remote));
                sockaddr_in from{};
                socklen_t from_len = sizeof(from);
                int n = static_cast<int>(recvfrom(sock, reinterpret_cast<char*>(resp), sizeof(resp), 0,
                                                  reinterpret_cast<sockaddr*>(&from), &from_len));
                if (n >= 20 && resp[0] == 0x99 && resp[1] == 0x99 && resp[2] == 0x17 && resp[3] == 0x10) {
                    int32_t pct = 0;
                    uint32_t flags = 0;
                    std::memcpy(&pct, resp + 8, 4);
                    std::memcpy(&flags, resp + 16, 4);

                    bool charging = ((flags & 0x1) == 0);
                    bool full = charging && ((flags & 0x2) != 0);

                    std::lock_guard<std::mutex> lk(telemetry_mtx_);
                    telemetry_.battery_percent = pct;
                    telemetry_.charging = charging;
                    telemetry_.battery_full = full;
                    break;
                }
            }
            close_socket(sock);
        }

        for (int i = 0; i < 30 && running_.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}
