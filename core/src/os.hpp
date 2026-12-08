// Operating-system pieces of the engine client (design 8.2): child processes, the control channel (a named pipe on
// Windows, a Unix socket elsewhere) and the shared-memory block. os_win.cpp and os_posix.cpp implement them.
#pragma once

#include "common.hpp"

#include <memory>

namespace bts::os {

// A child process this library started. It is never killed by name: kill() acts on this child's own handle / PID.
class Process {
public:
    virtual ~Process() = default;  // closes handles; does not kill
    virtual bool running() = 0;
    virtual int exit_code() = 0;  // valid once !running()
    virtual bool wait(int timeout_ms) = 0;
    virtual void kill() = 0;
    virtual uint64_t pid() const = 0;
};

// Runs in `cwd` (the engine's scratch directory); stdout and stderr go to log_file there.
std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd,
                               const fs::path& log_file);

// The server end of one engine's control channel.
class Channel {
public:
    virtual ~Channel() = default;
    // The string the engine is given on its command line (--pipe): the bare pipe name on Windows (the engine adds
    // \\.\pipe\), the socket path elsewhere.
    virtual const std::string& name() const = 0;
    // Waits for the engine to connect; false on timeout or when `child` exits first.
    virtual bool accept(int timeout_ms, Process* child) = 0;
    // Bytes that can be read without blocking; -1 once the engine has closed its end.
    virtual int64_t available() = 0;
    virtual bool read(void* data, size_t size) = 0;  // exactly size bytes (call with size <= available())
    virtual bool write(const void* data, size_t size) = 0;
    // Removes the name from the file system once the engine is connected (Unix sockets; no-op on Windows).
    virtual void unlink() {}
};
std::unique_ptr<Channel> create_channel(const std::string& unique, const fs::path& scratch_dir);

class SharedMemory {
public:
    virtual ~SharedMemory() = default;
    virtual const std::string& name() const = 0;  // --shm
    virtual uint8_t* data() = 0;
    virtual size_t size() const = 0;
    virtual void unlink() {}  // POSIX: drop the name once the engine has mapped it
};
std::unique_ptr<SharedMemory> create_shared_memory(const std::string& unique, size_t size);

// "bts-<pid>-<counter>": unique per process and call.
std::string unique_name();
int default_pool_size();  // physical cores - 2, at least 1, at most 8
// The directory of the file that holds the core's code (btstudio.dll, libbtstudio.so / .dylib), found from the loaded
// module itself; the executable's directory when the core is linked statically into it. Empty if neither is known.
fs::path module_dir();
void sleep_ms(int ms);

}  // namespace bts::os
