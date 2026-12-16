// mtp.hpp — MTP (Media Transfer Protocol), so a PC sees the SD card as a
// device over USB, like a phone: Windows Explorer, Linux file managers, and
// OpenMTP or Android File Transfer on a Mac. + › MTP over USB turns it on.
//
// The Responder speaks the protocol (PTP/MTP 1.1 containers and datasets:
// device and storage info, object handles, get/send/delete/move/copy/rename,
// partial reads, object properties) over any Transport; on the console the
// transport is the USB port (src/switch/mtp_usb.cpp), in tests a fake one.
#pragma once
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace oc::mtp {

// One USB bulk pipe each way, transfers going through buffer().
class Transport {
public:
    virtual ~Transport() = default;
    // The transfer buffer and its size (a multiple of 1024).
    virtual uint8_t* buffer() = 0;
    virtual size_t buffer_size() const = 0;
    // The bulk endpoints' packet size (512 at USB 2.0).
    virtual size_t packet_size() const = 0;
    // Receives one transfer into buffer(): its size (0 for a zero-length
    // packet), or -1 when the link is gone or stopping.
    virtual long read() = 0;
    // Sends n bytes from buffer() (n == 0: a zero-length packet).
    virtual bool write(size_t n) = 0;
};

class Responder {
public:
    // root: the folder shown as the storage ("/" is the whole SD card).
    explicit Responder(Transport& t, std::string root = "/", std::string device_name = "Nintendo Switch");
    // Answers commands until the transport fails or stop is set.
    void run(const std::atomic<bool>& stop);
    // One command: false when the transport failed.
    bool step();

private:
    struct Obj {
        std::string path;
        uint32_t parent = 0;   // 0: the storage's top
    };
    Transport& t_;
    std::string root_, name_;
    bool session_ = false;
    uint32_t next_handle_ = 1;
    std::map<uint32_t, Obj> objs_;
    std::map<std::string, uint32_t> by_path_;
    // From SendObjectInfo until SendObject.
    uint32_t pending_ = 0;
    uint64_t pending_size_ = 0;

    uint32_t handle_for(const std::string& path, uint32_t parent);
    bool lookup(uint32_t h, Obj& out);
    void forget(const std::string& path);
    void moved(const std::string& from, const std::string& to);
    std::string dir_of(uint32_t parent, bool* ok);

    bool respond(uint16_t code, uint32_t tid, std::vector<uint32_t> params = {});
    bool send_data(uint16_t code, uint32_t tid, const std::string& payload);
    // The data phase of a file, `len` bytes from where `f` stands.
    bool send_file(uint16_t code, uint32_t tid, FILE* f, uint64_t len);
    // The data phase from the PC: into `out` (small datasets) or a file.
    bool recv_data(std::string& out, size_t max);
    bool recv_file(const std::string& path, uint64_t expected, bool* disk_ok);
    bool drain_data();

    std::string device_info();
    std::string storage_info();
    std::string object_info(uint32_t h, const Obj& o);
    std::string prop_value(uint32_t h, const Obj& o, uint16_t prop, bool* ok);
    void handle(uint16_t code, uint32_t tid, const std::vector<uint32_t>& p);
};

// The console's MTP service (+ › MTP over USB).
bool supported();   // only on the console
bool start(std::string* err);
void stop();
bool running();
std::string status();   // "waiting for a PC", "connected to a PC", or what went wrong

}  // namespace oc::mtp
