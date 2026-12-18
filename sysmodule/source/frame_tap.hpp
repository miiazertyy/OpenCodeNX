// frame_tap.hpp: a viewer of Switch Frame Tap's network stream.
//
// Switch Frame Tap (https://github.com/TomasUribe/switch-frame-tap, GPL-2.0)
// is a sysmodule that copies each frame a game presents and has the
// console's own video engines code it as H.264: 1080p at 60 frames a second
// docked, where the console's recorder (grc:d) gives 720p at 30. With its
// Connection set to Network it sends that stream to one viewer on TCP 9950.
// When it runs, the live picture takes the game's video from it: ocnxd is
// its viewer, on the console itself, and passes each frame on as it comes.
// None of its code is here; this reads the stream it sends.
//
// The stream is packets: a 32-byte little-endian header, then `length`
// bytes. Header: u32 "SFTR", u16 version, u16 flags, u32 width, u32 height,
// u32 microseconds since the game presented the frame, u32 length, u32
// crop, u32 frame number. Flags: 2 H.264 (one picture, Annex B; SPS and PPS
// come with key frames), 4 a key frame, 8 sound (16-bit little-endian PCM,
// interleaved, about 16 ms before each picture; width is the rate, height
// the channels: 48 kHz stereo), 8 + 16 a status (why there is no picture),
// 8 + 256 a report (for its own viewer).
// The viewer sends "SFTK" for a key frame now (one comes every 4 seconds
// otherwise).
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace ocnxd {

constexpr uint64_t kFrameTapProgram = 0x0100000000000C20ull;   // its sysmodule
constexpr const char* kFrameTapAddress = "127.0.0.1:9950";

struct TapPacket {
    uint16_t version = 0, flags = 0;
    uint32_t width = 0, height = 0, age_us = 0, length = 0, crop = 0, number = 0;
    bool video() const { return flags & 2; }
    bool key() const { return flags & 4; }
    bool status() const { return (flags & 8) && (flags & 16); }
    bool sound() const {
        return (flags & 8) && !(flags & (16 | 256)) && width >= 8000 && width <= 192000 && height >= 1 && height <= 8;
    }
};

// A packet's header from its 32 bytes; false when they aren't one.
bool tap_header(const unsigned char* p, TapPacket& out);
// A status packet's text ("head: detail"); empty when it gives no reason.
std::string tap_status(const std::string& payload);

class FrameTap {
public:
    ~FrameTap() { close(); }
    // Connects to host:port (a second at most).
    bool open(const std::string& addr, std::string& err);
    void close();
    int fd() const { return fd_; }
    bool ask_key();   // a key frame, now
    // The next packet's header: what is left of the one before is dropped.
    bool next(TapPacket& out, std::string& err);
    // The payload of the packet next() returned, in pieces to `each` (false
    // from it: stop there); with no `each`, it is dropped.
    bool payload(const std::function<bool(const char*, size_t)>& each, std::string& err);

private:
    bool recv_all(char* p, size_t n, std::string& err);
    int fd_ = -1;
    uint32_t left_ = 0;   // payload bytes not read yet
    std::string buf_;
};

}  // namespace ocnxd
