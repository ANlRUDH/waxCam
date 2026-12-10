#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma pack(push, 1)
struct ParsedPacket {
    uint32_t kind;           // +0:  0=invalid, 1=legacy 8B, 2=extended 0x66 (24B)
    uint32_t payload_offset; // +4:  8 or 24
    uint32_t payload_len;    // +8:  bytes of payload
    uint32_t frame_id;       // +12: frame id
    uint32_t total_size;     // +16: expected total frame bytes (0x66)
    uint32_t accel;          // +20: accelerometer / orientation
    uint16_t seq;            // +24: sequence number
    uint16_t width;          // +26: width
    uint16_t height;         // +28: height
    uint8_t  frag_type;      // +30: 1=start/single, 2=end, 3=mid
    uint8_t  format;         // +31: 1=MJPEG, 4=YUYV
    uint8_t  eof;            // +32: end of frame flag
    uint8_t  total_packets;  // +33: legacy packet count
    uint16_t reserved;       // +34
};
#pragma pack(pop)

static_assert(sizeof(ParsedPacket) == 36, "ParsedPacket layout must match ASM/C++");

#if defined(WAXCAM_USE_X64_ASM)
extern "C" {
    int  asm_parse_udp_packet(const uint8_t* pkt, uint32_t len, ParsedPacket* out);
    int  asm_find_jpeg_bounds(const uint8_t* buf, uint32_t len, uint32_t* out_start, uint32_t* out_end);
    void asm_mirror_bgra32(uint32_t* pixels, int width, int height);
}
#else
int  asm_parse_udp_packet(const uint8_t* pkt, uint32_t len, ParsedPacket* out);
int  asm_find_jpeg_bounds(const uint8_t* buf, uint32_t len, uint32_t* out_start, uint32_t* out_end);
#endif

struct CameraTelemetry {
    bool connected = false;
    int battery_percent = -1;
    bool charging = false;
    bool battery_full = false;
    double fps = 0.0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t packets_rx = 0;
    uint32_t frames_ok = 0;
    uint32_t packet_mode = 0; // 0=none, 1=legacy-8B, 2=ext-0x66
    uint32_t accel = 0;
};

class CameraClient {
public:
    using FrameCallback = std::function<void()>;

    CameraClient(std::string ip = "192.168.0.10", uint16_t stream_port = 8032, uint16_t cmd_port = 50000);
    ~CameraClient();

    void start(FrameCallback on_frame, bool debug_log = false);
    void stop();

    bool copy_latest_frame(std::vector<uint8_t>& out_jpeg, uint64_t& out_seq);
    CameraTelemetry get_telemetry() const;

private:
    void stream_loop();
    void battery_loop();
    void publish_frame(const uint8_t* data, uint32_t len, uint32_t mode, uint32_t accel, uint16_t w, uint16_t h);

    std::string ip_;
    uint16_t stream_port_;
    uint16_t cmd_port_;
    bool debug_log_ = false;

    std::atomic<bool> running_{false};
    std::thread stream_thread_;
    std::thread battery_thread_;
    FrameCallback on_frame_;

    mutable std::mutex frame_mtx_;
    std::vector<uint8_t> latest_jpeg_;
    uint64_t latest_seq_ = 0;

    mutable std::mutex telemetry_mtx_;
    CameraTelemetry telemetry_{};
};
