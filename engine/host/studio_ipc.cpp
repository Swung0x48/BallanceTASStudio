// The engine's side of the Studio's control stream and shared block (bts_proto.h). The core creates both before it
// launches the engine: a named pipe \\.\pipe\NAME on Windows or a Unix socket at the path NAME elsewhere, and a named
// shared-memory block (a file mapping on Windows, shm_open elsewhere) whose header gives its size.

#include "studio_host.h"
#include "bts_proto.h"

#include <chrono>
#include <cstring>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace studio_ipc {
namespace {
#ifdef _WIN32
HANDLE g_pipe = INVALID_HANDLE_VALUE;

bool write_all(const void *data, size_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    while (n > 0) {
        DWORD wrote = 0;
        if (!WriteFile(g_pipe, p, static_cast<DWORD>(n), &wrote, nullptr) || wrote == 0) return false;
        p += wrote;
        n -= wrote;
    }
    return true;
}

bool read_all(void *data, size_t n) {
    auto *p = static_cast<uint8_t *>(data);
    while (n > 0) {
        DWORD got = 0;
        if (!ReadFile(g_pipe, p, static_cast<DWORD>(n), &got, nullptr) || got == 0) return false;
        p += got;
        n -= got;
    }
    return true;
}

bool readable() {
    DWORD avail = 0;
    if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) return true;   // closed: let the read fail
    return avail > 0;
}
#else
int g_sock = -1;

bool write_all(const void *data, size_t n) {
    const auto *p = static_cast<const uint8_t *>(data);
    while (n > 0) {
        const ssize_t wrote = ::send(g_sock, p, n, MSG_NOSIGNAL);
        if (wrote <= 0) return false;
        p += wrote;
        n -= static_cast<size_t>(wrote);
    }
    return true;
}

bool read_all(void *data, size_t n) {
    auto *p = static_cast<uint8_t *>(data);
    while (n > 0) {
        const ssize_t got = ::recv(g_sock, p, n, 0);
        if (got <= 0) return false;
        p += got;
        n -= static_cast<size_t>(got);
    }
    return true;
}

bool readable() {
    pollfd fd{g_sock, POLLIN, 0};
    return ::poll(&fd, 1, 0) > 0;
}
#endif
}  // namespace

bool connect(const std::string &name, std::string &error) {
#ifdef _WIN32
    const std::string path = "\\\\.\\pipe\\" + name;
    for (int attempt = 0; attempt < 50; ++attempt) {
        g_pipe = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_pipe != INVALID_HANDLE_VALUE) return true;
        if (GetLastError() != ERROR_PIPE_BUSY) break;
        WaitNamedPipeA(path.c_str(), 100);
    }
    error = "cannot open " + path + " (error " + std::to_string(GetLastError()) + ")";
    return false;
#else
    g_sock = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (g_sock < 0 || name.size() >= sizeof(addr.sun_path)) {
        error = "cannot make a socket for " + name;
        return false;
    }
    std::memcpy(addr.sun_path, name.c_str(), name.size() + 1);
    if (::connect(g_sock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        error = "cannot connect to " + name;
        return false;
    }
    return true;
#endif
}

bool send(uint32_t type, const void *payload, uint32_t length) {
    const bts_msg_header header{type, length};
    return write_all(&header, sizeof(header)) && (length == 0 || write_all(payload, length));
}

int receive(uint32_t &type, std::vector<uint8_t> &payload, bool wait) {
    if (!wait && !readable()) return 0;
    bts_msg_header header{};
    if (!read_all(&header, sizeof(header))) return -1;
    if (header.length > (64u << 20)) return -1;
    payload.resize(header.length);
    if (header.length && !read_all(payload.data(), header.length)) return -1;
    type = header.type;
    return 1;
}

uint8_t *map_shared(const std::string &name, std::string &error) {
#ifdef _WIN32
    HANDLE mapping = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name.c_str());
    if (!mapping) {
        error = "cannot open the shared block " + name + " (error " + std::to_string(GetLastError()) + ")";
        return nullptr;
    }
    void *view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, 0);   // the whole mapping
    if (!view) error = "cannot map the shared block " + name;
    return static_cast<uint8_t *>(view);
#elif defined(__ANDROID__)
    error = "cannot open the shared block " + name + ": this system has none";
    return nullptr;
#else
    const int fd = ::shm_open(name.c_str(), O_RDWR, 0);
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) != 0) {
        error = "cannot open the shared block " + name;
        return nullptr;
    }
    void *view = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (view == MAP_FAILED) {
        error = "cannot map the shared block " + name;
        return nullptr;
    }
    return static_cast<uint8_t *>(view);
#endif
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

#ifdef _WIN32
namespace {
std::wstring widen(const std::string &text, unsigned code_page) {
    const int n = MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}
}
#endif

std::filesystem::path utf8_path(const std::string &utf8) {
#ifdef _WIN32
    return std::filesystem::path(widen(utf8, CP_UTF8));
#else
    return std::filesystem::path(utf8);
#endif
}

std::string native_to_utf8(const std::string &native) {
#ifdef _WIN32
    const std::wstring wide = widen(native, CP_ACP);
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
    return out;
#else
    return native;
#endif
}

mapped_file::mapped_file(const std::string &utf8_file) {
#ifdef _WIN32
    const HANDLE file = CreateFileW(utf8_path(utf8_file).c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER n{};
    if (GetFileSizeEx(file, &n) && n.QuadPart > 0) {
        if (const HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr)) {
            data_ = static_cast<const uint8_t *>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
            if (data_) size_ = static_cast<size_t>(n.QuadPart);
            CloseHandle(mapping);   // the view keeps the mapping
        }
    }
    CloseHandle(file);
#else
    const int fd = ::open(utf8_file.c_str(), O_RDONLY);
    struct stat st{};
    if (fd >= 0 && ::fstat(fd, &st) == 0 && st.st_size > 0) {
        void *view = ::mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
        if (view != MAP_FAILED) data_ = static_cast<const uint8_t *>(view), size_ = static_cast<size_t>(st.st_size);
    }
    if (fd >= 0) ::close(fd);
#endif
}

mapped_file::~mapped_file() {
    if (!data_) return;
#ifdef _WIN32
    UnmapViewOfFile(data_);
#else
    ::munmap(const_cast<uint8_t *>(data_), size_);
#endif
}
}  // namespace studio_ipc
