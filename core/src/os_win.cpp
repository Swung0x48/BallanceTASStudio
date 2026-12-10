#include "os.hpp"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>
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
    // job: a job object holding only this child, with kill-on-close (the SpawnOptions form), or null.
    explicit WinProcess(PROCESS_INFORMATION pi, HANDLE job = nullptr) : pi_(pi), job_(job) {}
    ~WinProcess() override {
        CloseHandle(pi_.hThread);
        CloseHandle(pi_.hProcess);
        if (job_) CloseHandle(job_);  // the last handle of the job: a child still running ends here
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
    HANDLE job_ = nullptr;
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

struct HandleOwner {
    HANDLE h = nullptr;
    ~HandleOwner() {
        if (h) CloseHandle(h);
    }
};

constexpr int kFocusGuardWaitMs = 10000;

// Before the suspended child runs: BTStudioIO_start.exe queues the load of the guard DLL on the child's main thread
// (mod/nofocus/start.c). The helper is 32-bit like the game because the queued routine must be the 32-bit
// LoadLibraryW; a 64-bit process cannot name it. On failure the child is ended and this throws.
void set_focus_guard(const SpawnOptions& options, const PROCESS_INFORMATION& child, HANDLE job) {
    auto give_up = [&](const std::string& why) {
        TerminateProcess(child.hProcess, 0xDEAD);
        WaitForSingleObject(child.hProcess, 5000);
        fail(BTS_E_IO, "the game could not be started hidden without taking the keyboard focus: " + why);
    };
    std::wstring cmd;
    append_arg(cmd, options.focus_start.wstring());
    append_arg(cmd, std::to_wstring(child.dwProcessId));
    append_arg(cmd, std::to_wstring(child.dwThreadId));
    append_arg(cmd, options.focus_hook.wstring());
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(options.focus_start.wstring().c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi))
        give_up("cannot start " + path_to_utf8(options.focus_start) + " (Windows error " +
                std::to_string(GetLastError()) + ")");
    // In the game's job, so it cannot outlive this process either.
    AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    const bool ended = WaitForSingleObject(pi.hProcess, kFocusGuardWaitMs) == WAIT_OBJECT_0;
    DWORD code = 0;
    if (!ended) TerminateProcess(pi.hProcess, 0xDEAD);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (!ended) give_up(path_to_utf8(options.focus_start.filename()) + " did not finish");
    if (code == 7) give_up(path_to_utf8(options.focus_hook) + " is not a 32-bit library that can be loaded");
    if (code != 0) give_up(path_to_utf8(options.focus_start.filename()) + " failed with code " + std::to_string(code));
}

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

std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const SpawnOptions& options) {
    std::wstring cmd;
    append_arg(cmd, exe.wstring());
    for (const auto& a : args) append_arg(cmd, widen(a));

    // This process's environment with the options' variables put in place of any of the same name. Windows compares
    // variable names without case; the block is sorted that way, as CreateProcess documents it.
    auto upper = [](std::wstring v) {
        for (auto& c : v) c = static_cast<wchar_t>(std::towupper(c));
        return v;
    };
    std::vector<std::pair<std::wstring, std::wstring>> vars;  // name, "name=value"
    if (wchar_t* block = GetEnvironmentStringsW()) {
        for (const wchar_t* p = block; *p; p += wcslen(p) + 1) {
            std::wstring entry = p;
            size_t eq = entry.find(L'=', 1);  // the "=C:=..." entries (a drive's current folder) start with '='
            vars.emplace_back(upper(entry.substr(0, eq)), entry);
        }
        FreeEnvironmentStringsW(block);
    }
    // The focus guard's event: BTStudioIO_nofocus.dll sets it once its hook is in place (mod/nofocus/nofocus.c).
    const bool guarded = options.hidden && !options.focus_start.empty() && !options.focus_hook.empty();
    std::string guard_event;
    HandleOwner guard_set;
    auto env_vars = options.env;
    if (guarded) {
        guard_event = "Local\\" + unique_name() + "-nofocus";
        guard_set.h = CreateEventW(nullptr, TRUE, FALSE, widen(guard_event).c_str());
        if (!guard_set.h) fail(BTS_E_IO, win_error("CreateEvent"));
        env_vars.emplace_back("BTS_RETAIL_NOFOCUS_EVENT", guard_event);
    }
    for (const auto& [name, value] : env_vars) {
        std::wstring key = upper(widen(name));
        std::erase_if(vars, [&](const auto& v) { return v.first == key; });
        if (!value.empty()) vars.emplace_back(key, widen(name) + L"=" + widen(value));
    }
    std::stable_sort(vars.begin(), vars.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::wstring env;
    for (const auto& v : vars) env += v.second + L'\0';
    env += L'\0';

    // The job is made before the child and the child joins it while suspended, so no instant of the child's life is
    // outside it; the job handle is not inheritable and lives in the Process.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) fail(BTS_E_IO, win_error("CreateJobObject"));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits)) {
        std::string e = win_error("SetInformationJobObject");
        CloseHandle(job);
        fail(BTS_E_IO, e);
    }
    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = options.hidden ? SW_HIDE : SW_SHOWNORMAL;
    PROCESS_INFORMATION pi{};
    BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, FALSE,
                             CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED, env.data(),
                             options.cwd.empty() ? nullptr : options.cwd.wstring().c_str(), &si, &pi);
    if (!ok) {
        DWORD err = GetLastError();
        CloseHandle(job);
        fail(BTS_E_IO, "cannot start " + path_to_utf8(exe) + " (Windows error " + std::to_string(err) + ")");
    }
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        std::string e = win_error("AssignProcessToJobObject");
        TerminateProcess(pi.hProcess, 0xDEAD);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        fail(BTS_E_IO, e);
    }
    auto process = std::make_unique<WinProcess>(pi, job);
    if (guarded) set_focus_guard(options, pi, job);
    ResumeThread(pi.hThread);
    if (guarded) {
        // The DLL loads during the loader's start-up, within a few milliseconds. A child that exits first is left to
        // the caller, which reports the exit as for any other start.
        HANDLE waits[2] = {guard_set.h, pi.hProcess};
        if (WaitForMultipleObjects(2, waits, FALSE, kFocusGuardWaitMs) == WAIT_TIMEOUT) {
            process->kill();
            fail(BTS_E_IO, "the game did not load its focus guard (" + path_to_utf8(options.focus_hook.filename()) +
                               ") within " + std::to_string(kFocusGuardWaitMs / 1000) +
                               " s and was ended; it ran without the guard meanwhile and may have taken the "
                               "keyboard focus");
        }
    }
    return process;
}

uint64_t process_memory(uint64_t pid) {
    if (!pid) return 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, static_cast<DWORD>(pid));
    if (!h) return 0;
    PROCESS_MEMORY_COUNTERS_EX c{};
    c.cb = sizeof c;
    const bool ok = K32GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&c), sizeof c);
    CloseHandle(h);
    return ok ? static_cast<uint64_t>(c.PrivateUsage) : 0;
}

std::vector<uint64_t> processes_of(const fs::path& exe) {
    std::vector<uint64_t> pids;
    std::error_code ec;
    if (!fs::is_regular_file(exe, ec)) return pids;
    const std::wstring name = exe.filename().wstring();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof pe;
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, name.c_str()) != 0) continue;
        // Read only: the process's image path, compared as a file (8.3 names, links and case do not matter).
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
        if (!h) continue;
        std::wstring path(32768, L'\0');
        DWORD n = static_cast<DWORD>(path.size());
        if (QueryFullProcessImageNameW(h, 0, path.data(), &n)) {
            path.resize(n);
            if (fs::equivalent(fs::path(path), exe, ec)) pids.push_back(pe.th32ProcessID);
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    return pids;
}

std::string file_version(const fs::path& file) {
    DWORD ignored = 0, size = GetFileVersionInfoSizeW(file.wstring().c_str(), &ignored);
    if (!size) return "";
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(file.wstring().c_str(), 0, size, data.data())) return "";
    struct Lang {
        WORD lang, codepage;
    }* langs = nullptr;
    UINT len = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&langs), &len) ||
        len < sizeof(Lang))
        return "";
    wchar_t key[64];
    swprintf(key, 64, L"\\StringFileInfo\\%04x%04x\\FileVersion", langs[0].lang, langs[0].codepage);
    wchar_t* value = nullptr;
    if (!VerQueryValueW(data.data(), key, reinterpret_cast<void**>(&value), &len) || !len) return "";
    std::wstring w(value, wcsnlen(value, len));
    return path_to_utf8(fs::path(w));
}

uint64_t current_pid() { return GetCurrentProcessId(); }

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
