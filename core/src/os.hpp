// Operating-system pieces of the engine client (design 8.2): child processes, the control channel (a named pipe on
// Windows, a Unix socket elsewhere) and the shared-memory block. os_win.cpp and os_posix.cpp implement them.
#pragma once

#include "common.hpp"

#include <memory>
#include <utility>

namespace bts::os {

// A child process this library started. It is never killed by name: kill() acts on this child's own handle / PID.
class Process {
public:
    virtual ~Process() = default;  // closes handles; does not kill (but see the SpawnOptions form of spawn)
    virtual bool running() = 0;
    virtual int exit_code() = 0;  // valid once !running()
    virtual bool wait(int timeout_ms) = 0;
    virtual void kill() = 0;
    virtual uint64_t pid() const = 0;
};

// Runs in `cwd` (the engine's scratch directory); stdout and stderr go to log_file there.
std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd,
                               const fs::path& log_file);

// How the retail game is started (docs/retail-design.md 6).
struct SpawnOptions {
    fs::path cwd;
    // Set on top of this process's environment, replacing a variable of the same name (case ignored on Windows); an
    // empty value removes the variable.
    std::vector<std::pair<std::string, std::string>> env;
    bool hidden = true;  // the window's first ShowWindow hides it
    // The focus guard of a hidden 32-bit game (docs/retail-design.md 6, "Focus"): BTStudioIO_start.exe and
    // BTStudioIO_nofocus.dll. When both are set and `hidden`, the child's main thread loads the DLL before the child's
    // own code runs. The DLL locks the foreground from inside the child, so the child's focus calls cannot move it
    // whatever process started the child, and it refuses every activation of that thread's windows. Empty: no guard.
    fs::path focus_start, focus_hook;
};
// Inherits no handle and redirects no output; the child is in a new process group and in a job object that ends it
// when its Process is destroyed or this process goes away. With a focus guard the child runs only once the guard is
// in place: when the guard cannot be set up the child is ended and this throws BTS_E_IO. Windows only: elsewhere it
// throws BTS_E_UNSUPPORTED.
std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const SpawnOptions& options);

// The process ids of the running processes whose executable is this file (fs::equivalent), read only; empty off
// Windows.
std::vector<uint64_t> processes_of(const fs::path& exe);
// The private memory of a process now, in bytes (Windows: private bytes; Linux: the resident set); 0 when it cannot
// be read (no such process, macOS).
uint64_t process_memory(uint64_t pid);
// The FileVersion string of a Windows binary ("" if it has none, and off Windows).
std::string file_version(const fs::path& file);
uint64_t current_pid();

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
