// The control pipe and the shared block, the mod's side (channel.hpp).
#include "channel.hpp"
#include "shm_layout.hpp"

#include <windows.h>

#include <cstddef>
#include <cstring>

namespace btsio {

// ---- Pipe: engine/host/studio_ipc.cpp (Studio commit 3542403), the Windows half.

Pipe::~Pipe() {
    if (pipe_) CloseHandle(pipe_);
}

bool Pipe::connect(const std::string &name, std::string &error) {
    const std::string path = "\\\\.\\pipe\\" + name;
    for (int attempt = 0; attempt < 50; ++attempt) {
        HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            pipe_ = h;
            return true;
        }
        if (GetLastError() != ERROR_PIPE_BUSY) break;
        WaitNamedPipeA(path.c_str(), 100);
    }
    error = "cannot open the pipe " + name + " (error " + std::to_string(GetLastError()) + ")";
    return false;
}

bool Pipe::write_all(const void *data, size_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    while (n > 0) {
        DWORD wrote = 0;
        if (!WriteFile(pipe_, p, static_cast<DWORD>(n), &wrote, nullptr) || wrote == 0) return false;
        p += wrote;
        n -= wrote;
    }
    return true;
}

bool Pipe::read_all(void *data, size_t n) {
    auto *p = static_cast<uint8_t *>(data);
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(pipe_, p, static_cast<DWORD>(n), &got, nullptr) || got == 0) return false;
        p += got;
        n -= got;
    }
    return true;
}

bool Pipe::send(uint32_t type, const void *payload, uint32_t length) {
    if (!pipe_) return false;
    const bts_msg_header header{type, length};
    return write_all(&header, sizeof(header)) && (length == 0 || write_all(payload, length));
}

int Pipe::receive(uint32_t &type, std::vector<uint8_t> &payload, bool wait) {
    if (!pipe_) return -1;
    if (!wait) {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr)) return -1;
        if (avail == 0) return 0;
    }
    bts_msg_header header{};
    if (!read_all(&header, sizeof(header))) return -1;
    if (header.length > (64u << 20)) return -1;
    payload.resize(header.length);
    if (header.length && !read_all(payload.data(), header.length)) return -1;
    type = header.type;
    return 1;
}

// ---- SharedBlock: engine/host/studio_host.cpp shared_block (Studio commit 3542403); the mapping is opened here
// instead of through studio_ipc::map_shared, and kept so it can be closed.

namespace {
template <class T>
std::atomic<T> &atomic_at(uint8_t *base, size_t offset) {
    static_assert(sizeof(std::atomic<T>) == sizeof(T) && std::atomic<T>::is_always_lock_free, "shared counter");
    return *reinterpret_cast<std::atomic<T> *>(base + offset);
}
}  // namespace

SharedBlock::~SharedBlock() {
    if (base_) UnmapViewOfFile(base_);
    if (mapping_) CloseHandle(mapping_);
}

std::atomic<uint64_t> &SharedBlock::counter(size_t offset) { return atomic_at<uint64_t>(base_, offset); }

bool SharedBlock::open(const std::string &name, std::string &error) {
    mapping_ = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!mapping_) {
        error = "cannot open the shared block " + name + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    base_ = static_cast<uint8_t *>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!base_) {
        error = "cannot map the shared block " + name + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    // The mapped size (the whole section, rounded up to pages) bounds every offset the header names.
    MEMORY_BASIC_INFORMATION info{};
    if (!VirtualQuery(base_, &info, sizeof(info))) {
        error = "cannot query the shared block " + name + " (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    if (info.RegionSize < sizeof(h_)) {
        error = "the shared block is smaller than its header";
        return false;
    }
    std::memcpy(&h_, base_, sizeof(h_));
    if (h_.magic != BTS_SHM_MAGIC || h_.proto_version != BTS_PROTO_VERSION ||
        h_.trace_record_size != sizeof(bts_trace_record)) {
        error = "the shared block is not a version " + std::to_string(BTS_PROTO_VERSION) + " block";
        return false;
    }
    error = shm_layout_error(h_, info.RegionSize);
    return error.empty();
}

int SharedBlock::read(int64_t f, bts_input_frame &out) {
    if (f < 0 || static_cast<uint64_t>(f) >= h_.input_capacity ||
        static_cast<uint64_t>(f) >= counter(offsetof(bts_shm_header, input_count)).load(std::memory_order_acquire))
        return 0;
    auto &gen = atomic_at<uint32_t>(
        base_, static_cast<size_t>(h_.pagegen_offset + 4 * (static_cast<uint64_t>(f) / BTS_INPUT_PAGE_FRAMES)));
    for (int spin = 0;; ++spin) {
        if (spin == 4096) return -1;
        const uint32_t g1 = gen.load(std::memory_order_acquire);
        if (g1 & 1u) continue;
        std::memcpy(&out, base_ + h_.input_offset + sizeof(bts_input_frame) * static_cast<uint64_t>(f), sizeof(out));
        std::atomic_thread_fence(std::memory_order_acquire);
        if (gen.load(std::memory_order_relaxed) == g1) break;
    }
    counter(offsetof(bts_shm_header, frames_consumed)).store(static_cast<uint64_t>(f) + 1, std::memory_order_release);
    return 1;
}

bool SharedBlock::write(const bts_trace_record &rec) {
    if (rec.frame < 0 || static_cast<uint64_t>(rec.frame) >= h_.trace_capacity) return false;
    std::memcpy(base_ + h_.trace_offset + sizeof(rec) * static_cast<uint64_t>(rec.frame), &rec, sizeof(rec));
    counter(offsetof(bts_shm_header, trace_count)).store(static_cast<uint64_t>(rec.frame) + 1, std::memory_order_release);
    return true;
}

bool SharedBlock::flush(const std::vector<uint8_t> &events) {
    if (events.size() == published_) return true;
    if (static_cast<uint64_t>(events.size()) > h_.event_capacity) return false;
    std::memcpy(base_ + h_.event_offset + published_, events.data() + published_, events.size() - published_);
    published_ = events.size();
    counter(offsetof(bts_shm_header, event_bytes)).store(static_cast<uint64_t>(published_), std::memory_order_release);
    return true;
}

bool SharedBlock::cancelled(uint32_t run_id) {
    return counter(offsetof(bts_shm_header, cancel_run_id)).load(std::memory_order_acquire) ==
           static_cast<uint64_t>(run_id) + 1;
}

// ---- Parent

Parent::~Parent() {
    if (process_) CloseHandle(process_);
}

bool Parent::open(uint32_t pid) {
    process_ = OpenProcess(SYNCHRONIZE, FALSE, pid);
    return process_ != nullptr;
}

bool Parent::gone() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_OBJECT_0; }

}  // namespace btsio
