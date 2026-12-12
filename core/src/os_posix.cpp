// POSIX implementation of os.hpp: posix_spawn, a Unix socket, shm_open. Compiled on macOS and Linux.
#include "os.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <dlfcn.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fstream>
#include <set>
#include <thread>

extern char** environ;

namespace bts::os {

namespace {

std::string sys_error(const char* what) { return std::string(what) + " failed: " + std::strerror(errno); }

// Engines must not inherit each other's sockets: an engine sees EOF only once every copy of its connection is closed.
void close_on_exec(int fd) {
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
}

class PosixProcess final : public Process {
public:
    explicit PosixProcess(pid_t pid) : pid_(pid) {}
    ~PosixProcess() override {
        // Reap the child if it has exited, so it does not stay a zombie.
        running();
    }
    bool running() override {
        if (reaped_) return false;
        int status = 0;
        pid_t r = waitpid(pid_, &status, WNOHANG);
        if (r == 0) return true;
        reaped_ = true;
        code_ = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
        return false;
    }
    int exit_code() override { return code_; }
    bool wait(int timeout_ms) override {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (running()) {
            if (std::chrono::steady_clock::now() >= end) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return true;
    }
    void kill() override {
        if (running()) ::kill(pid_, SIGKILL);
        wait(5000);
    }
    uint64_t pid() const override { return static_cast<uint64_t>(pid_); }

private:
    pid_t pid_;
    bool reaped_ = false;
    int code_ = -1;
};

// A socket's path must fit sun_path: 104 bytes on macOS, whose temporary folder alone takes about 50. A path that does
// not fit goes into a folder of its own under /tmp (mkdtemp: only this user can enter it), removed with the socket.
std::string socket_path(const std::string& unique, const fs::path& dir, std::string& own_dir) {
    std::string path = path_to_utf8(dir / (unique + ".sock"));
    if (path.size() < sizeof sockaddr_un{}.sun_path) return path;
    char folder[] = "/tmp/bts-XXXXXX";
    if (!mkdtemp(folder)) fail(BTS_E_IO, sys_error("mkdtemp"));
    own_dir = folder;
    return own_dir + "/" + unique + ".sock";
}

class SocketChannel final : public Channel {
public:
    SocketChannel(const std::string& unique, const fs::path& dir) : name_(socket_path(unique, dir, own_dir_)) {
        sockaddr_un addr{};
        if (name_.size() >= sizeof addr.sun_path) {
            remove_own_dir();
            fail(BTS_E_IO, "socket path too long: " + name_);
        }
        listen_ = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_ < 0) {
            remove_own_dir();
            fail(BTS_E_IO, sys_error("socket"));
        }
        close_on_exec(listen_);
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, name_.c_str(), name_.size() + 1);
        ::unlink(name_.c_str());
        if (bind(listen_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(listen_, 1) != 0) {
            std::string error = sys_error("bind");
            close(listen_);
            ::unlink(name_.c_str());
            remove_own_dir();
            fail(BTS_E_IO, error);
        }
    }
    ~SocketChannel() override {
        if (conn_ >= 0) close(conn_);
        close(listen_);
        unlink();
    }
    const std::string& name() const override { return name_; }

    bool accept(int timeout_ms, Process* child) override {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            pollfd p{listen_, POLLIN, 0};
            if (poll(&p, 1, 20) > 0) {
                conn_ = ::accept(listen_, nullptr, nullptr);
                close_on_exec(conn_);
#ifdef SO_NOSIGPIPE
                // No MSG_NOSIGNAL on macOS: a write to an engine that died must fail, not raise SIGPIPE.
                int one = 1;
                if (conn_ >= 0) setsockopt(conn_, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
                return conn_ >= 0;
            }
            if (!child->running() || std::chrono::steady_clock::now() >= end) return false;
        }
    }

    int64_t available() override {
        pollfd p{conn_, POLLIN, 0};
        if (poll(&p, 1, 0) <= 0) return 0;
        int n = 0;
        if (ioctl(conn_, FIONREAD, &n) != 0) return -1;
        // Readable with nothing to read: the peer closed its end.
        if (n == 0) return -1;
        return n;
    }

    bool read(void* data, size_t size) override {
        auto* p = static_cast<uint8_t*>(data);
        while (size) {
            ssize_t r = recv(conn_, p, size, 0);
            if (r <= 0) {
                if (r < 0 && errno == EINTR) continue;
                return false;
            }
            p += r;
            size -= static_cast<size_t>(r);
        }
        return true;
    }

    bool write(const void* data, size_t size) override {
        auto* p = static_cast<const uint8_t*>(data);
        while (size) {
#ifdef MSG_NOSIGNAL
            ssize_t r = send(conn_, p, size, MSG_NOSIGNAL);
#else
            ssize_t r = send(conn_, p, size, 0);
#endif
            if (r <= 0) {
                if (r < 0 && errno == EINTR) continue;
                return false;
            }
            p += r;
            size -= static_cast<size_t>(r);
        }
        return true;
    }

    void unlink() override {
        if (!unlinked_) {
            ::unlink(name_.c_str());
            remove_own_dir();
        }
        unlinked_ = true;
    }

private:
    void remove_own_dir() {
        if (!own_dir_.empty()) rmdir(own_dir_.c_str());
    }

    std::string own_dir_;   // declared before name_, whose initializer fills it
    std::string name_;
    int listen_ = -1, conn_ = -1;
    bool unlinked_ = false;
};

class PosixSharedMemory final : public SharedMemory {
public:
    PosixSharedMemory(const std::string& unique, size_t size) : name_("/" + unique), size_(size) {
        int fd = shm_open(name_.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0) fail(BTS_E_IO, sys_error("shm_open"));
        if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
            close(fd);
            shm_unlink(name_.c_str());
            fail(BTS_E_IO, sys_error("ftruncate"));
        }
        void* p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED) {
            shm_unlink(name_.c_str());
            fail(BTS_E_IO, sys_error("mmap"));
        }
        data_ = static_cast<uint8_t*>(p);
    }
    ~PosixSharedMemory() override {
        munmap(data_, size_);
        unlink();
    }
    const std::string& name() const override { return name_; }
    uint8_t* data() override { return data_; }
    size_t size() const override { return size_; }
    void unlink() override {
        if (!unlinked_) shm_unlink(name_.c_str());
        unlinked_ = true;
    }

private:
    std::string name_;
    size_t size_;
    uint8_t* data_ = nullptr;
    bool unlinked_ = false;
};

}  // namespace

std::unique_ptr<Process> spawn(const fs::path& exe, const std::vector<std::string>& args, const fs::path& cwd,
                               const fs::path& log_file) {
    std::vector<std::string> all;
    all.push_back(path_to_utf8(exe));
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (auto& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    std::string log = path_to_utf8(log_file), dir = path_to_utf8(cwd);
    posix_spawn_file_actions_addchdir_np(&fa, dir.c_str());
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid = 0;
    int rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) fail(BTS_E_IO, "cannot start " + all[0] + ": " + std::strerror(rc));
    return std::make_unique<PosixProcess>(pid);
}

// The retail game exists only on Windows (docs/retail-design.md 6).
std::unique_ptr<Process> spawn(const fs::path&, const std::vector<std::string>&, const SpawnOptions&) {
    fail(BTS_E_UNSUPPORTED, "the original game can be started on Windows only");
}

std::vector<uint64_t> processes_of(const fs::path&) { return {}; }
uint64_t process_memory(uint64_t pid) {
#ifdef __linux__
    // /proc/<pid>/statm: total and resident pages.
    std::ifstream f("/proc/" + std::to_string(pid) + "/statm");
    uint64_t total = 0, resident = 0;
    if (pid && f >> total >> resident) return resident * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
#else
    (void)pid;
#endif
    return 0;
}
std::string file_version(const fs::path&) { return ""; }
uint64_t current_pid() { return static_cast<uint64_t>(getpid()); }

std::unique_ptr<Channel> create_channel(const std::string& unique, const fs::path& scratch_dir) {
    return std::make_unique<SocketChannel>(unique, scratch_dir);
}

std::unique_ptr<SharedMemory> create_shared_memory(const std::string& unique, size_t size) {
    return std::make_unique<PosixSharedMemory>(unique, size);
}

std::string unique_name() {
    static std::atomic<uint32_t> counter{0};
    return "bts-" + std::to_string(getpid()) + "-" + std::to_string(++counter);
}

int default_pool_size() {
    int cores = 0;
#ifdef __APPLE__
    size_t len = sizeof cores;
    if (sysctlbyname("hw.physicalcpu", &cores, &len, nullptr, 0) != 0) cores = 0;
#else
    // Linux: one core per distinct set of hardware threads that share it.
    std::set<std::string> siblings;
    for (unsigned cpu = 0; cpu < std::thread::hardware_concurrency(); ++cpu) {
        std::ifstream f("/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/topology/thread_siblings_list");
        std::string line;
        if (std::getline(f, line)) siblings.insert(line);
    }
    cores = static_cast<int>(siblings.size());
#endif
    // Unknown: assume two hardware threads per core.
    if (cores <= 0) cores = static_cast<int>(std::thread::hardware_concurrency()) / 2;
    return std::clamp(cores - 2, 1, 8);
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

fs::path module_dir() {
    // The shared object that holds this function (libbtstudio.so / .dylib); dladdr names the executable when the core
    // is linked into it statically, and the executable's own path is the fallback when dladdr gives nothing.
    Dl_info info{};
    std::error_code ec;
    if (dladdr(reinterpret_cast<void*>(&module_dir), &info) && info.dli_fname && *info.dli_fname) {
        fs::path p = fs::canonical(info.dli_fname, ec);
        if (!ec) return p.parent_path();
    }
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string exe(size, '\0');
    if (_NSGetExecutablePath(exe.data(), &size) != 0) return {};
    fs::path p = fs::canonical(exe.c_str(), ec);
#else
    fs::path p = fs::canonical("/proc/self/exe", ec);
#endif
    return ec ? fs::path() : p.parent_path();
}

}  // namespace bts::os
