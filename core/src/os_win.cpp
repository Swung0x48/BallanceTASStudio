#include "os.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <mutex>

namespace bts::os {

namespace {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// CommandLineToArgvW's quoting rules.
void append_arg(std::wstring& cmd, const std::wstring& arg) {
    if (!cmd.empty()) cmd += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (size_t i = 0;; ++i) {
        size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') ++i, ++backslashes;
        if (i == arg.size()) {
            cmd.append(backslashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
            cmd += L'"';
        } else {
            cmd.append(backslashes, L'\\');
            cmd += arg[i];
        }
    }
    cmd += L'"';
}

std::string win_error(const char* what) {
    return std::string(what) + " failed (Windows error " + std::to_string(GetLastError()) + ")";
}

class WinProcess final : public Process {
public:
    explicit WinProcess(PROCESS_INFORMATION pi) : pi_(pi) {}
    ~WinProcess() override {
        CloseHandle(pi_.hThread);
        CloseHandle(pi_.hProcess);
    }
    bool running() override { return WaitForSingleObject(pi_.hProcess, 0) == WAIT_TIMEOUT; }
    int exit_code() override {
        DWORD code = 0;
        GetExitCodeProcess(pi_.hProcess, &code);
        return static_cast<int>(code);
    }
    bool wait(int timeout_ms) override {
        return WaitForSingleObject(pi_.hProcess, static_cast<DWORD>(std::max(timeout_ms, 0))) == WAIT_OBJECT_0;
    }
    void kill() override {
        TerminateProcess(pi_.hProcess, 0xDEAD);
        WaitForSingleObject(pi_.hProcess, 5000);
    }
    uint64_t pid() const override { return pi_.dwProcessId; }
    HANDLE handle() const { return pi_.hProcess; }

private:
    PROCESS_INFORMATION pi_;
};

class Overlapped {
public:
    Overlapped() { ov_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Overlapped() { CloseHandle(ov_.hEvent); }
    OVERLAPPED* get() {
        ResetEvent(ov_.hEvent);
        HANDLE e = ov_.hEvent;
        ov_ = {};
        ov_.hEvent = e;
        return &ov_;
    }

private:
    OVERLAPPED ov_{};
};

class PipeChannel final : public Channel {
public:
    explicit PipeChannel(const std::string& unique) : name_(unique) {
        pipe_ = CreateNamedPipeW(widen("\\\\.\\pipe\\" + name_).c_str(),
                                 PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
                                 1 << 16, 1 << 16, 0, nullptr);
        if (pipe_ == INVALID_HANDLE_VALUE) fail(BTS_E_IO, win_error("CreateNamedPipe"));
    }
    ~PipeChannel() override {
        CancelIoEx(pipe_, nullptr);
        DisconnectNamedPipe(pipe_);
        CloseHandle(pipe_);
    }
    const std::string& name() const override { return name_; }

    bool accept(int timeout_ms, Process* child) override {
        Overlapped ov;
        OVERLAPPED* o = ov.get();
        if (ConnectNamedPipe(pipe_, o)) return true;
        DWORD err = GetLastError();
        if (err == ERROR_PIPE_CONNECTED) return true;
        if (err != ERROR_IO_PENDING) return false;
        HANDLE waits[2] = {o->hEvent, static_cast<WinProcess*>(child)->handle()};
        DWORD r = WaitForMultipleObjects(2, waits, FALSE, static_cast<DWORD>(timeout_ms));
        DWORD bytes = 0;
        if (r == WAIT_OBJECT_0) return GetOverlappedResult(pipe_, o, &bytes, FALSE) != 0;
        CancelIoEx(pipe_, o);
        GetOverlappedResult(pipe_, o, &bytes, TRUE);
        return false;
    }

    int64_t available() override {
        DWORD avail = 0;
        if (!PeekNamedPipe(pipe_, nullptr, 0, nullptr, &avail, nullptr)) return -1;
        return avail;
    }

    bool read(void* data, size_t size) override { return io(data, size, false); }
    bool write(const void* data, size_t size) override { return io(const_cast<void*>(data), size, true); }

private:
    bool io(void* data, size_t size, bool writing) {
        auto* p = static_cast<uint8_t*>(data);
        Overlapped ov;
        while (size) {
            OVERLAPPED* o = ov.get();
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 1 << 20)), done = 0;
            BOOL ok = writing ? WriteFile(pipe_, p, chunk, nullptr, o) : ReadFile(pipe_, p, chunk, nullptr, o);
            if (!ok && GetLastError() != ERROR_IO_PENDING) return false;
            if (!GetOverlappedResult(pipe_, o, &done, TRUE) || done == 0) return false;
            p += done;
            size -= done;
        }
        return true;
    }

    std::string name_;
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

class WinSharedMemory final : public SharedMemory {
public:
    WinSharedMemory(const std::string& unique, size_t size) : name_("Local\\" + unique), size_(size) {
        map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, static_cast<DWORD>(uint64_t(size) >> 32),
                                  static_cast<DWORD>(size), widen(name_).c_str());
        if (!map_) fail(BTS_E_IO, win_error("CreateFileMapping"));
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(map_);
            fail(BTS_E_IO, "shared memory " + name_ + " already exists");
        }
        data_ = static_cast<uint8_t*>(MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, size));
        if (!data_) {
            CloseHandle(map_);
            fail(BTS_E_IO, win_error("MapViewOfFile"));
        }
    }
    ~WinSharedMemory() override {
        UnmapViewOfFile(data_);
        CloseHandle(map_);
    }
    const std::string& name() const override { return name_; }
    uint8_t* data() override { return data_; }
    size_t size() const override { return size_; }

private:
    std::string name_;
    size_t size_;
    HANDLE map_ = nullptr;
    uint8_t* data_ = nullptr;
};

}  // namespace

std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd,
                               const fs::path& log_file) {
    std::wstring cmd;
    append_arg(cmd, exe.wstring());
    for (const auto& a : args) append_arg(cmd, widen(a));

    // The log handle is the only inheritable handle while CreateProcess runs, so no other engine's handles leak into
    // this child.
    static std::mutex spawn_mutex;
    std::lock_guard lock(spawn_mutex);
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE log = CreateFileW(log_file.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) fail(BTS_E_IO, win_error("creating the engine log"));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nullptr;
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, nullptr, cwd.wstring().c_str(), &si, &pi);
    DWORD err = GetLastError();
    CloseHandle(log);
    if (!ok)
        fail(BTS_E_IO, "cannot start " + path_to_utf8(exe) + " (Windows error " + std::to_string(err) + ")");
    return std::make_unique<WinProcess>(pi);
}

std::unique_ptr<Channel> create_channel(const std::string& unique, const fs::path&) {
    return std::make_unique<PipeChannel>(unique);
}

std::unique_ptr<SharedMemory> create_shared_memory(const std::string& unique, size_t size) {
    return std::make_unique<WinSharedMemory>(unique, size);
}

std::string unique_name() {
    static std::atomic<uint32_t> counter{0};
    return "bts-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++counter);
}

int default_pool_size() {
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
    std::vector<uint8_t> buf(len);
    int cores = 0;
    if (len && GetLogicalProcessorInformationEx(RelationProcessorCore,
                                                reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()),
                                                &len)) {
        for (DWORD off = 0; off < len;) {
            auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + off);
            ++cores;
            off += info->Size;
        }
    }
    return std::clamp(cores - 2, 1, 8);
}

void sleep_ms(int ms) { Sleep(static_cast<DWORD>(ms)); }

fs::path module_dir() {
    // The module that holds this function: btstudio.dll, or the executable in a static build.
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_dir), &module))
        module = nullptr;  // the executable
    std::wstring name(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(module, name.data(), static_cast<DWORD>(name.size()));
        if (n == 0) return {};
        if (n < name.size()) {
            name.resize(n);
            return fs::path(name).parent_path();
        }
        name.resize(name.size() * 2);
    }
}

}  // namespace bts::os
