#pragma once
// The mod's side of the Studio's control pipe and shared block (proto/bts_proto.h, proto/bts_retail.h). The core
// creates both before it starts Player.exe and names them in the environment (docs/retail-design.md 4.1).

#include "bts_proto.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace btsio {

// The control pipe, a synchronous byte-mode client handle. Ported from engine/host/studio_ipc.cpp (Studio commit
// 3542403): connect, send, receive, as members instead of file statics.
class Pipe {
public:
    ~Pipe();
    bool connect(const std::string &name, std::string &error);   // 50 tries, WaitNamedPipe 100 ms between
    bool send(uint32_t type, const void *payload, uint32_t length);
    // 1 a message, 0 none waiting (wait false), -1 the pipe closed or broke.
    int receive(uint32_t &type, std::vector<uint8_t> &payload, bool wait);
    bool open() const { return pipe_ != nullptr; }

private:
    bool write_all(const void *data, size_t n);
    bool read_all(void *data, size_t n);
    void *pipe_ = nullptr;   // HANDLE
};

// The shared block. Ported from engine/host/studio_host.cpp shared_block (Studio commit 3542403).
class SharedBlock {
public:
    ~SharedBlock();
    bool open(const std::string &name, std::string &error);
    // Frame f under the page seqlock: 1 read (frames_consumed raised to f + 1), 0 not written yet, -1 its page is
    // being rewritten (the caller checks for a stop and asks again).
    int read(int64_t f, bts_input_frame &out);
    bool write(const bts_trace_record &rec);
    bool flush(const std::vector<uint8_t> &events);   // publishes the events not yet in the area
    bool cancelled(uint32_t run_id);                   // cancel_run_id holds run_id + 1

private:
    std::atomic<uint64_t> &counter(size_t offset);
    uint8_t *base_ = nullptr;
    void *mapping_ = nullptr;   // HANDLE
    bts_shm_header h_{};
    size_t published_ = 0;
};

// The core's process, watched so the game never outlives it.
class Parent {
public:
    ~Parent();
    bool open(uint32_t pid);
    bool gone() const;   // false when no parent was given

private:
    void *process_ = nullptr;   // HANDLE, SYNCHRONIZE only
};

}  // namespace btsio
