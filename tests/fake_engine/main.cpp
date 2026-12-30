// A fake engine for the core's tests: the engine side of bts_proto.h with a cheap deterministic "physics" (a point
// pushed by the keys), so the client and the scheduler can be tested without the game.
//
//   bts_fake_engine --studio-host --pipe NAME --shm NAME [--root DIR] [test knobs]   (the host's command line)
//   ... --render WxH --view-shm NAME: the render engine's picture mode (bts_view_header): a synthetic picture of the
//   target frame, every pixel (frame & 255, frame >> 8 & 255, 0, 255). No posing.
//
// Test knobs: --frame-sleep-us N (play at most one frame per N us), --crash-at N (exit before frame N), --hang-at N (stop
// answering before frame N), --jitter-from N (frames from N on depend on the process id, to break determinism),
// --finish-z Z (LevelFinish when the ball passes z = Z; default 150), --boot-ms N (time LOAD takes), --fail-load,
// --exit-early N (exit with code N before connecting, after a line on stderr), --no-hello (connect, never send HELLO),
// --phys2002 (HELLO as the 2002 backend, with the 2002 physics_RT.dll's sha256), --ivp0 X (add X to frame 0's
// ivp_time: the clock before the reset, which differs between the backends), --tail-frames N (after LevelFinish with
// STOP_AT_FINISH, N more ticks with no trace record whose frames can still be the view's target: the host's SR tail),
// --late-event-at F MS (a BALLNAV event at frame F, published MS ms after F's record, as the engine publishes a
// frame's record before its events).
// The environment variable BTS_FAKE_NO_HELLO=1 acts as --no-hello (for a child process whose arguments a test cannot
// give, such as the CLI's probe), and BTS_FAKE_ENGINE_ARGS adds knobs (blank-separated) after the command line's.
//
// Snapshots (proto/bts_snapshot.h): the fake engine advertises BTS_ENGINE_SNAPSHOTS (not with --phys2002 or
// --no-snapshots) and takes no state until a CONFIG with an interval and a store folder. Its states are copies of
// its whole world with the events so far, taken while it plays at the frames the interval of game time gives and
// written as files into the folder (<tag>-<n>.snap); it reports each with SAVED and answers RESTORE as the engine
// does (the file named is read, by whichever fake engine process; a refusal locks its runs, a lost restore locks
// runs and restores). A RUN after an OK restore continues from the state, also on an engine that never ran; a RUN
// after a run that ended the level is refused unless a restore came between. Every snapshot message it receives,
// every RESTORE's fields and every answer is a debug LOG line ("fake engine: ..."), so a test can see what the
// core sent. In the render mode a restore sets the view block's engine_frame to s - 1. Knobs:
// --state-kb N (every state's size, default 100), --refuse-restore N / --lose-restore N (from the Nth restore on,
// refuse / lose it), --refuse-forward (refuse a restore whose state is past the engine's frame, as the engine may),
// --restore-delay-ms N (answer a restore that late: the core's timeout), --log-after-restore-kb N (N KB of debug
// LOG lines in the same write as each restore's answer), --die-idle-ms N (after a
// run, exit when no message comes for N ms), and, for runs that continue from a restore only:
// --wrong-after-restore F (the ball's x 0.01 off on the frames from F on, or from the state on when F is -1; the
// TraceHash follows the records), --wrong-hash-after-restore (the TraceHash alone is off),
// --wrong-event-after-restore (an extra warning event at the state's frame). A run from frame 0 is always right.
//
// Built with BTS_FAKE_PLAYER defined it is bts_fake_player, the retail game's stand-in (Windows only): see player_main.
#include "bts_proto.h"
#include "bts_snapshot.h"
#include "bts_view_update.h"
#ifdef BTS_FAKE_PLAYER
#include "bts_retail.h"

#include <filesystem>
#include <fstream>
#include <map>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace {

struct Options {
    std::string pipe, shm, view_shm;
    long long crash_at = -1, hang_at = -1, jitter_from = -1;
    int frame_sleep_us = 0, boot_ms = 0;
    double finish_z = 150;
    bool fail_load = false, no_hello = false, phys2002 = false;
    bool piece = false;  // --piece: the floor contact names a collision piece (a triangle), sent once per process
    int exit_early = -1, tail_frames = 0;
    bool tail_event = false;  // the fake player's tail_event knob: an event in the last SR tail tick, as the mod's can be
    double ivp0 = 0;
    long long gameover_at = -1;  // the fake player's gameover_at knob: GameOver after this frame
    bool digits = false;         // the fake player's digits knob: the frame number written on each picture
    long long nudge_at = -1;     // the fake player's nudge_at knob: this frame's ball x one float step further
    long long point_late_at = -1;  // the fake player's point_late_at knob: this frame's points one higher
    int die_idle_ms = 0;           // --die-idle-ms: after a run, exit when no message comes for this long
    long long late_event_at = -1;  // --late-event-at F MS
    int late_event_ms = 0;
} opt;

[[noreturn]] void die(const char* msg) {
    std::fprintf(stderr, "fake engine: %s\n", msg);
    std::exit(2);
}

// ---- control channel -------------------------------------------------------------------------------------------

#ifdef _WIN32
HANDLE g_pipe = INVALID_HANDLE_VALUE;

void connect_pipe() {
    std::string path = "\\\\.\\pipe\\" + opt.pipe;
    std::wstring w(path.begin(), path.end());
    for (int i = 0; i < 500; ++i) {
        g_pipe = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g_pipe != INVALID_HANDLE_VALUE) return;
        WaitNamedPipeW(w.c_str(), 20);
    }
    die("cannot connect to the pipe");
}
bool read_all(void* p, size_t n) {
    auto* b = static_cast<char*>(p);
    while (n) {
        DWORD got = 0;
        if (!ReadFile(g_pipe, b, static_cast<DWORD>(n), &got, nullptr) || !got) return false;
        b += got, n -= got;
    }
    return true;
}
bool write_all(const void* p, size_t n) {
    DWORD put = 0;
    return !n || (WriteFile(g_pipe, p, static_cast<DWORD>(n), &put, nullptr) && put == n);
}
bool readable() {
    DWORD avail = 0;
    if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) std::exit(0);  // the core went away
    return avail > 0;
}
uint8_t* map_shm(const std::string& name = opt.shm) {
    std::wstring w(name.begin(), name.end());
    HANDLE m = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, w.c_str());
    if (!m) die("cannot open the shared memory");
    auto* p = static_cast<uint8_t*>(MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!p) die("cannot map the shared memory");
    return p;
}
unsigned long pid() { return GetCurrentProcessId(); }
#else
int g_sock = -1;

void connect_pipe() {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::snprintf(a.sun_path, sizeof a.sun_path, "%s", opt.pipe.c_str());
    g_sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(g_sock, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) die("cannot connect to the socket");
}
bool read_all(void* p, size_t n) {
    auto* b = static_cast<char*>(p);
    while (n) {
        ssize_t r = recv(g_sock, b, n, 0);
        if (r <= 0) return false;
        b += r, n -= size_t(r);
    }
    return true;
}
bool write_all(const void* p, size_t n) { return !n || send(g_sock, p, n, 0) == ssize_t(n); }
bool readable() {
    pollfd p{g_sock, POLLIN, 0};
    if (poll(&p, 1, 0) <= 0) return false;
    int n = 0;
    ioctl(g_sock, FIONREAD, &n);
    if (n == 0) std::exit(0);
    return true;
}
uint8_t* map_shm(const std::string& name = opt.shm) {
    int fd = shm_open(name.c_str(), O_RDWR, 0);
    if (fd < 0) die("cannot open the shared memory");
    struct stat st{};
    fstat(fd, &st);
    void* p = mmap(nullptr, size_t(st.st_size), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("cannot map the shared memory");
    return static_cast<uint8_t*>(p);
}
unsigned long pid() { return static_cast<unsigned long>(getpid()); }
#endif

void send_msg(uint32_t type, const void* payload, uint32_t size) {
    bts_msg_header h{type, size};
    if (!write_all(&h, sizeof h) || !write_all(payload, size)) std::exit(0);
}

bool recv_msg(uint32_t* type, std::vector<uint8_t>& payload) {
    bts_msg_header h{};
    if (!read_all(&h, sizeof h)) return false;
    payload.resize(h.length);
    if (h.length && !read_all(payload.data(), h.length)) return false;
    *type = h.type;
    return true;
}

// ---- shared memory -----------------------------------------------------------------------------------------------

uint8_t* g_shm = nullptr;
bts_shm_header* hdr() { return reinterpret_cast<bts_shm_header*>(g_shm); }
template <class T>
std::atomic_ref<T> at(T& v) {
    return std::atomic_ref<T>(v);
}

// The frame number in white 3 x 5 block digits in the picture's upper part, so a screenshot of the GUI shows which
// frame it is (the fake player's digits knob). The rest of the picture keeps the frame's colour.
void draw_digits(uint8_t* px, uint32_t width, uint32_t height, int64_t frame) {
    static const char* const font[10] = {"111101101101111", "010110010010111", "111001111100111", "111001111001111",
                                         "101101111001001", "111100111001111", "111100111101111", "111001001001001",
                                         "111101111101111", "111101111001111"};
    const std::string text = std::to_string(frame);
    const uint32_t cell = std::max<uint32_t>(2, height / 24), x0 = width / 12, y0 = height / 10;
    for (size_t d = 0; d < text.size(); ++d)
        for (uint32_t r = 0; r < 5; ++r)
            for (uint32_t c = 0; c < 3; ++c) {
                if (font[text[d] - '0'][r * 3 + c] != '1') continue;
                const uint32_t left = x0 + (uint32_t(d) * 4 + c) * cell;
                for (uint32_t y = y0 + r * cell; y < y0 + (r + 1) * cell && y < height; ++y)
                    for (uint32_t x = left; x < left + cell && x < width; ++x)
                        std::memset(px + 4 * (size_t(y) * width + x), 255, 4);
            }
}

// The render engine's view block (--view-shm): after frame i, its picture when i is the target.
bts_view_header* g_view = nullptr;
void (*g_on_draw)(int64_t) = nullptr;  // the fake player's list of the frames it drew
void view_frame(int64_t i) {
    if (!g_view) return;
    if (at(g_view->quit).load()) std::exit(0);
    if (at(g_view->target).load(std::memory_order_acquire) == i) {
        const uint64_t n = at(g_view->published).load();
        bts_view_slot& s = g_view->slots[n % BTS_VIEW_SLOTS];
        at(s.seq).fetch_add(1);
        s.frame = i;
        s.width = g_view->width;
        s.height = g_view->height;
        s.kind = BTS_VIEW_PIC_EXACT;
        uint8_t* px = reinterpret_cast<uint8_t*>(g_view) + s.offset;
        for (size_t k = 0; k < size_t(s.width) * s.height; ++k)
            px[4 * k] = uint8_t(i), px[4 * k + 1] = uint8_t(i >> 8), px[4 * k + 2] = 0, px[4 * k + 3] = 255;
        if (opt.digits) draw_digits(px, s.width, s.height, i);
        at(s.seq).fetch_add(1);
        at(g_view->published).store(n + 1, std::memory_order_release);
        if (g_on_draw) g_on_draw(i);
    }
    at(g_view->engine_frame).store(i, std::memory_order_release);
}

// The seqlock read of design 8.2, in the host's order (engine/host/studio_host.cpp): frames_consumed is published
// after the read, so the core must treat the frame at frames_consumed as possibly in flight.
bts_input_frame read_input(uint64_t i) {
    auto* gens = reinterpret_cast<uint32_t*>(g_shm + hdr()->pagegen_offset);
    auto* input = reinterpret_cast<bts_input_frame*>(g_shm + hdr()->input_offset);
    for (;;) {
        uint32_t g1 = at(gens[i / BTS_INPUT_PAGE_FRAMES]).load();
        if (g1 & 1) continue;
        bts_input_frame f;
        std::memcpy(&f, &input[i], sizeof f);
        if (at(gens[i / BTS_INPUT_PAGE_FRAMES]).load() != g1) continue;
        at(hdr()->frames_consumed).store(i + 1, std::memory_order_release);
        return f;
    }
}

bool write_event(uint32_t kind, int64_t frame, int32_t a, int32_t b = 0) {
    uint64_t used = at(hdr()->event_bytes).load(std::memory_order_relaxed);
    if (used + sizeof(bts_event) > hdr()->event_capacity) return false;
    bts_event e{};
    e.size = sizeof e;
    e.kind = kind;
    e.frame = frame;
    e.a = a;
    e.b = b;
    std::memcpy(g_shm + hdr()->event_offset + used, &e, sizeof e);
    at(hdr()->event_bytes).store(used + sizeof e, std::memory_order_release);
    return true;
}

// ---- the level blob --------------------------------------------------------------------------------------------

std::vector<uint8_t> level_blob(int32_t level) {
    const char* names[] = {"Floor_01", "Rail_01", "PS_Levelstart", "PC_TwoFlames_01", "PC_TwoFlames_02",
                           "P_Extra_Point_01", "Ball_Wood", "DepthTestCubes"};
    std::vector<uint8_t> out;
    auto put = [&](const void* p, size_t n) { out.insert(out.end(), (const uint8_t*)p, (const uint8_t*)p + n); };
    bts_level_header h{BTS_LEVEL_MAGIC, 1, level, 8, 0, 6, 2, 0};
    for (const char* n : names) h.names_bytes += 4 + uint32_t(std::strlen(n));
    put(&h, sizeof h);
    for (const char* n : names) {
        uint32_t len = uint32_t(std::strlen(n));
        put(&len, 4);
        put(n, len);
    }
    auto object = [&](uint32_t name, uint32_t kind, float x, float y, float z) {
        bts_level_object o{};
        o.name = name, o.kind = kind, o.sector = 1;
        o.matrix[0] = o.matrix[4] = o.matrix[8] = 1;
        o.matrix[9] = x, o.matrix[10] = y, o.matrix[11] = z;
        o.bbox_min[0] = x - 1, o.bbox_min[1] = y - 1, o.bbox_min[2] = z - 1;
        o.bbox_max[0] = x + 1, o.bbox_max[1] = y + 1, o.bbox_max[2] = z + 1;
        return o;
    };
    bts_level_object objs[] = {object(2, BTS_OBJ_SPAWN, 0, 2, 0),        object(3, BTS_OBJ_CHECKPOINT, 0, 0, 50),
                               object(4, BTS_OBJ_CHECKPOINT, 0, 0, 100), object(5, BTS_OBJ_EXTRA_POINT, 5, 2, 30),
                               object(6, BTS_OBJ_PLAYER_BALL, 0, 2, 0),  object(7, BTS_OBJ_DEATH_ZONE, 0, -25, 100)};
    objs[5].bbox_min[0] = -100, objs[5].bbox_max[0] = 100, objs[5].bbox_min[2] = -50, objs[5].bbox_max[2] = 250;
    put(objs, sizeof objs);
    auto quad = [&](uint32_t name, uint32_t cls, float x0, float x1, float z0, float z1, float y) {
        bts_level_mesh m{name, cls, 1, 4, 2, 0};
        put(&m, sizeof m);
        float v[12] = {x0, y, z0, x1, y, z0, x1, y, z1, x0, y, z1};
        uint32_t t[6] = {0, 1, 2, 0, 2, 3};
        put(v, sizeof v);
        put(t, sizeof t);
    };
    quad(0, BTS_MESH_FLOOR, -20, 20, -10, 160, 0);
    quad(1, BTS_MESH_RAIL, 25, 26, 0, 150, 1);
    return out;
}

// ---- the run ---------------------------------------------------------------------------------------------------

uint64_t fnv(uint64_t h, const void* p, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<const uint8_t*>(p)[i]) * 1099511628211ull;
    return h;
}

void sleep_us(int us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }

[[maybe_unused]] void send_log(int32_t level, const std::string& text) {
    std::vector<uint8_t> m(sizeof(bts_msg_log) + text.size());
    bts_msg_log lg{level, uint32_t(text.size())};
    std::memcpy(m.data(), &lg, sizeof lg);
    std::memcpy(m.data() + sizeof lg, text.data(), text.size());
    send_msg(BTS_MSG_LOG, m.data(), uint32_t(m.size()));
}

// The quirks of the LOAD move the ball's height, so a test can see that a run used them (TraceHash changes).
double quirk_height(const bts_msg_load& load) {
    const uint32_t quirk_bits = BTS_LOAD_LEGACY_EDIT | BTS_LOAD_RESET_PRECISION | BTS_LOAD_ORIG_RANDOM |
                                BTS_LOAD_EXTRA_X87 | BTS_LOAD_DEFAULT_MAT;
    return 2 + 1e-4 * double(load.load_flags & quirk_bits) + 1e-6 * double(load.screen_modes);
}

// The level blob still to send: as the host, LEVEL goes out during the first RUN, at the end of the frame that
// completed the level and before that frame's record is published (the host's frame is about 23, the fake's 0).
std::vector<uint8_t> g_level_pending;

// The whole "world" of the fake: everything a frame reads from the frames before it. A snapshot is a copy of it.
struct Sim {
    double x = 0, y = 2, z = 0, vx = 0, vz = 0, ivp = 0, next_psi = 1.0 / 66, game = 0, sr = 0;
    uint32_t psi = 0;
    int32_t sector = 1;
    bool finished = false;
    uint64_t hash = 1469598103934665603ull;
    int64_t frame = 0;          // the next frame to play (the trace records written)
    int64_t finish_frame = -1;
    double next_mark = -1;      // the game time of the next state (-1: none taken yet)
};

// Snapshots (bts_snapshot.h): the restore model of the core's tests. A state is a real copy of the Sim and of the
// events published so far, written as a file, so a state taken on an input that was edited since continues on the
// old input (as the engine's do): the core must not offer it for the edited record.
struct Snapshots {
    bool capable = true;              // HELLO sets BTS_ENGINE_SNAPSHOTS
    uint32_t interval_ms = 0;         // 0: take none
    uint32_t flags = 0;
    std::string store, tag;           // CONFIG's folder and file tag
    int written = 0;                  // files written (the n of <tag>-<n>.snap)
    uint64_t state_bytes = 100 << 10;  // --state-kb: the size of every state's file
    // Test knobs (applied to restores, counted from 1).
    int refuse_from = 0, lose_from = 0, restores = 0;
    int restore_delay_ms = 0;
    int log_after_restore_kb = 0;     // this many KB of debug LOG lines in the same write as each RESTORED
    bool refuse_forward = false;      // refuse a restore forward (a state past the engine's frame)
    long long wrong_from = -2;        // a restored run's ball x off by 0.01 on frames >= this (-1: from the state on)
    bool wrong_hash = false;          // a restored run's TraceHash starts off by one
    bool wrong_event = false;         // a restored run adds a warning event at its first frame
    // The engine's lock (bts_restore_outcome): after a refused restore every RUN is refused until one succeeds; after
    // a lost one every RUN and RESTORE is.
    bool locked = false, lost = false;
    bool restored = false;            // the next RUN continues from a restored state
} g_ss;

constexpr char kStateMagic[8] = {'F', 'A', 'K', 'E', 'S', 'N', 'P', '2'};

// The state as a file of the store folder: the magic, the Sim, the events so far, then zeros up to --state-kb.
void capture(const Sim& sim) {
    if (g_ss.store.empty()) return;
    const uint64_t events = at(hdr()->event_bytes).load();
    std::vector<uint8_t> file(sizeof kStateMagic + sizeof sim + sizeof events + events);
    std::memcpy(file.data(), kStateMagic, sizeof kStateMagic);
    std::memcpy(file.data() + sizeof kStateMagic, &sim, sizeof sim);
    std::memcpy(file.data() + sizeof kStateMagic + sizeof sim, &events, sizeof events);
    if (events) std::memcpy(file.data() + sizeof kStateMagic + sizeof sim + sizeof events, g_shm + hdr()->event_offset, events);
    if (file.size() < g_ss.state_bytes) file.resize(g_ss.state_bytes);
    const std::string name = g_ss.tag + "-" + std::to_string(++g_ss.written) + ".snap";
    std::FILE* f = std::fopen((g_ss.store + "/" + name).c_str(), "wb");
    if (!f) return send_log(2, "fake engine: the state of frame " + std::to_string(sim.frame) + " could not be written");
    std::fwrite(file.data(), 1, file.size(), f);
    std::fclose(f);
    bts_msg_saved s{};
    s.frame = sim.frame;
    s.bytes = file.size();
    s.capture_us = 10;
    std::snprintf(s.file, sizeof s.file, "%s", name.c_str());
    send_msg(BTS_MSG_SAVED, &s, sizeof s);
}

// Plays from sim.frame. fresh: the run starts the level (frame 0's LEVEL_START and SR_START events). restored: the
// run continues from a restored state (the wrong-after-restore knobs apply).
bts_msg_done run_sim(const bts_msg_run& r, int32_t level, Sim& sim, bool fresh, bool restored) {
    bts_msg_done done{};
    done.run_id = r.run_id;
    done.frames_played = sim.frame;
    bool wait = r.run_flags & BTS_RUN_WAIT_FOR_INPUT;
    const long long wrong_from = restored && g_ss.wrong_from >= -1 ? std::max<long long>(g_ss.wrong_from, sim.frame) : -1;
    if (restored && g_ss.wrong_hash) sim.hash ^= 1;
    if (restored && g_ss.wrong_event) write_event(BTS_EV_WARNING, sim.frame, 77);
    // --frame-sleep-us paces against a deadline rather than sleeping once per frame, which Windows rounds up to its
    // timer tick (about 15.6 ms).
    auto next_frame = std::chrono::steady_clock::now();
    if (fresh) {
        write_event(BTS_EV_LEVEL_START, 0, level);
        write_event(BTS_EV_SR_START, 0, 0);
    }
    for (uint64_t i = uint64_t(sim.frame);; ++i) {
        for (;;) {
            if (at(hdr()->cancel_run_id).load() == uint64_t{r.run_id} + 1) {   // run id + 1 (protocol 3)
                done.end_reason = BTS_END_CANCELLED;
                goto out;
            }
            while (readable()) {
                uint32_t type;
                std::vector<uint8_t> p;
                if (!recv_msg(&type, p) || type == BTS_MSG_BYE) std::exit(0);
                if (type == BTS_MSG_CANCEL) {
                    done.end_reason = BTS_END_CANCELLED;
                    goto out;
                }
            }
            if (r.end_frame >= 0 && int64_t(i) >= r.end_frame) {
                done.end_reason = BTS_END_END_FRAME;
                goto out;
            }
            if (i < at(hdr()->input_count).load()) break;
            if (!wait) {
                done.end_reason = BTS_END_INPUT;
                goto out;
            }
            sleep_us(500);
            next_frame = std::chrono::steady_clock::now();  // no burst after waiting for input
        }
        if (int64_t(i) == opt.crash_at) std::_Exit(3);
        if (int64_t(i) == opt.hang_at)
            for (;;) sleep_us(1000000);
        if (i >= hdr()->trace_capacity) {
            done.end_reason = BTS_END_ERROR;
            std::snprintf(done.error, sizeof done.error, "trace area full");
            goto out;
        }
        {
            bts_input_frame f = read_input(i);
            sim.game += f.delta_ms;
            sim.ivp += f.delta_ms * 0.002;
            uint16_t psis = 0;
            while (sim.ivp >= sim.next_psi) {
                double dt = 1.0 / 66;
                double ax = ((f.keys & BTS_KEY_RIGHT) ? 30 : 0) - ((f.keys & BTS_KEY_LEFT) ? 30 : 0);
                double az = ((f.keys & BTS_KEY_UP) ? 30 : 0) - ((f.keys & BTS_KEY_DOWN) ? 30 : 0);
                sim.vx = (sim.vx + ax * dt) * 0.99;
                sim.vz = (sim.vz + az * dt) * 0.99;
                sim.x += sim.vx * dt;
                sim.z += sim.vz * dt;
                ++sim.psi, ++psis;
                sim.next_psi += 1.0 / 66;
            }
            if (opt.jitter_from >= 0 && int64_t(i) >= opt.jitter_from) sim.x += 1e-6 * double(pid());
            if (!sim.finished) sim.sr += f.delta_ms;
            int32_t s = std::clamp(1 + int32_t(std::floor(sim.z / 50)), 1, 3);
            if (s != sim.sector) {
                sim.sector = s;
                write_event(BTS_EV_SECTOR, int64_t(i), s);
            }
            bool finishing = !sim.finished && sim.z >= opt.finish_z;
            if (finishing) {
                sim.finished = true;
                sim.finish_frame = int64_t(i) + 1;
                write_event(BTS_EV_LEVEL_FINISH, int64_t(i), 0);
            }

            const double x = sim.x, y = sim.y, z = sim.z;
            bts_trace_record rec{};
            rec.frame = int64_t(i);
            rec.delta_ms = f.delta_ms;
            rec.keys = f.keys;
            rec.game_time_ms = sim.game;
            rec.sr_ms = sim.sr;
            rec.ivp_time = i == 0 ? sim.ivp + opt.ivp0 : sim.ivp;
            rec.psi_count = sim.psi;
            rec.psis_this_frame = psis;
            rec.flags = BTS_TF_BALL | BTS_TF_IVP | BTS_TF_INGAME | BTS_TF_CAMERA |
                        (sim.finished ? BTS_TF_FINISHED : BTS_TF_SR_RUNNING);
            rec.ball_type = BTS_BALL_WOOD;
            rec.contact_count = rec.contact_total = 1;
            rec.sector = sim.sector;
            rec.points = 1000 - int32_t(sim.psi / 33);
            rec.lives = 3;
            rec.life_bonus = 200;
            rec.followers = uint8_t(i % 7);  // small score balls in flight: any count, so the HS parts can be told apart
            rec.ball_name = 6;
            rec.ball_matrix[0] = rec.ball_matrix[4] = rec.ball_matrix[8] = 1;
            rec.ball_matrix[9] = float(x), rec.ball_matrix[10] = float(y), rec.ball_matrix[11] = float(z);
            if (int64_t(i) == opt.nudge_at) rec.ball_matrix[9] = std::nextafter(rec.ball_matrix[9], 1e30f);
            if (wrong_from >= 0 && int64_t(i) >= wrong_from) rec.ball_matrix[9] = float(x + 0.01);
            if (int64_t(i) == opt.point_late_at) ++rec.points;
            rec.ivp_pos[0] = x, rec.ivp_pos[1] = y, rec.ivp_pos[2] = z;
            rec.ivp_quat[3] = 1;
            rec.velocity[0] = float(sim.vx), rec.velocity[2] = float(sim.vz);
            rec.camera_pos[0] = float(x), rec.camera_pos[1] = float(y + 30), rec.camera_pos[2] = float(z - 40);
            rec.camera_dir[1] = -0.6f, rec.camera_dir[2] = 0.8f;
            rec.contacts[0].other = 0;
            rec.contacts[0].kind = BTS_CONTACT_FLOOR;
            rec.contacts[0].normal[1] = -1;
            rec.contacts[0].point[0] = float(x), rec.contacts[0].point[2] = float(z);
            rec.contacts[0].pressure = 38;
            if (opt.piece) {
                // a triangle under the ball, in its own space, placed at the ball by the matrix
                static uint64_t id = 0;
                if (!id) {
                    const float pts[9] = {-3, 0, -3, 3, 0, -3, 0, 0, 3};
                    const uint16_t tri[3] = {0, 1, 2};
                    std::vector<uint8_t> m(sizeof(bts_msg_piece) + sizeof pts + sizeof tri);
                    const bts_msg_piece h{0, 3, 1};
                    std::memcpy(m.data(), &h, sizeof h);
                    std::memcpy(m.data() + sizeof h, pts, sizeof pts);
                    std::memcpy(m.data() + sizeof h + sizeof pts, tri, sizeof tri);
                    id = 1469598103934665603ull;
                    for (size_t b = offsetof(bts_msg_piece, point_count); b < m.size(); ++b) id = (id ^ m[b]) * 1099511628211ull;
                    std::memcpy(m.data(), &id, sizeof id);
                    send_msg(BTS_MSG_PIECE, m.data(), uint32_t(m.size()));
                }
                rec.pieces[0].id = id;
                rec.pieces[0].feature = BTS_PIECE_TRIANGLE;
                rec.pieces[0].index[0] = 0, rec.pieces[0].index[1] = 1, rec.pieces[0].index[2] = 2;
                rec.pieces[0].matrix[0] = rec.pieces[0].matrix[4] = rec.pieces[0].matrix[8] = 1;
                rec.pieces[0].matrix[9] = float(x), rec.pieces[0].matrix[11] = float(z);
            }
            if (!g_level_pending.empty()) {
                send_msg(BTS_MSG_LEVEL, g_level_pending.data(), uint32_t(g_level_pending.size()));
                g_level_pending.clear();
            }
            std::memcpy(g_shm + hdr()->trace_offset + i * sizeof rec, &rec, sizeof rec);
            at(hdr()->trace_count).store(i + 1, std::memory_order_release);
            if (int64_t(i) == opt.late_event_at) {
                sleep_us(opt.late_event_ms * 1000);
                write_event(BTS_EV_BALLNAV, int64_t(i), 0);
            }
            view_frame(int64_t(i));
            int64_t fi = int64_t(i);
            sim.hash = fnv(fnv(sim.hash, &fi, 8), rec.ball_matrix, sizeof rec.ball_matrix);
            sim.frame = int64_t(i) + 1;
            done.frames_played = sim.frame;
            // A state at the first frame boundary at which the summed deltas reach the next multiple of the interval:
            // after frame i's record and events, before input frame i + 1 is read.
            if (g_ss.interval_ms) {
                if (sim.next_mark < 0) sim.next_mark = g_ss.interval_ms;
                if (sim.game >= sim.next_mark) {
                    while (sim.game >= sim.next_mark) sim.next_mark += g_ss.interval_ms;
                    capture(sim);
                }
            }
            if (int64_t(i) == opt.gameover_at && !sim.finished) {
                write_event(BTS_EV_GAME_OVER, int64_t(i), 0);
                if (r.run_flags & BTS_RUN_STOP_AT_GAMEOVER) {
                    done.end_reason = BTS_END_GAMEOVER;
                    goto out;
                }
            }
            if (finishing && (r.run_flags & BTS_RUN_STOP_AT_FINISH)) {
                for (int k = 1; k <= opt.tail_frames; ++k) {
                    if (opt.tail_event && k == opt.tail_frames) write_event(BTS_EV_BALLNAV, int64_t(i) + k, 0);
                    view_frame(int64_t(i) + k);
                }
                done.end_reason = BTS_END_FINISH;
                goto out;
            }
        }
        if (opt.frame_sleep_us) {
            next_frame += std::chrono::microseconds(opt.frame_sleep_us);
            std::this_thread::sleep_until(next_frame);
        }
    }
out:
    done.trace_hash = sim.hash;
    done.sr_ms = sim.sr;
    done.finish_frame = sim.finish_frame;
    return done;
}

// One run from frame 0 on a fresh world (the fake player's runs, and the fake engine's first run).
bts_msg_done run(const bts_msg_run& r, int32_t level, double height) {
    Sim sim;
    sim.y = height;
    return run_sim(r, level, sim, true, false);
}

#ifdef BTS_FAKE_PLAYER
// ---- the fake player -------------------------------------------------------------------------------------------
// The tests copy bts_fake_player to <copy>/Bin/Player.exe of a synthetic game copy. It takes no command line, as the
// game: the environment names the pipe, the block and the parent (proto/bts_retail.h). It answers as the mod does
// (HELLO with RETAIL | PHYS2002 and the 2002 DLL's sha256, LOAD refused by table 4.3 of docs/retail-design.md with
// LOADED ok 0 and the reason, RESULT right before DONE) and plays as the fake engine. Knobs are "key value" lines in
// fake_player.txt in its working directory:
//   inert_ms N       with no BTS_RETAIL_PIPE (a start by hand): stay this long, then exit 0
//   exit_early N     exit with code N before connecting
//   no_retail_flag 1 HELLO without BTS_ENGINE_RETAIL;   physics SHA   HELLO's physics_sha256;   proto N   its version
//   refuse TEXT      answer LOAD with LOADED ok 0 and TEXT (as the mod does for a block it cannot open)
//   no_loaded 1      never answer LOAD
//   crash_at N, crash_dump 1 (write crash-<pid>.dmp first), hang_at N, finish_z Z, frame_sleep_us N, tail_frames N
//   hang_before_done 1  after the run's last record, hang before RESULT and DONE (a game stuck in its SR tail or in a
//                    dialog at the end; hang_at cannot reach that point, its check comes after the end-of-input one)
//   inherit H        a handle value the test made inheritable: whether it is valid here is reported
//   inherit_name N   the name of that event: "inherited" is then whether H here is that very event (the bare value
//                    can name another signaled object of this process: inherited_raw keeps that reading;
//                    inherit_selfcheck: the comparison said "same" for the event against itself)
//   exit_ms N        after a BYE between runs, take N ms to exit (the real game takes about a second)
//   jitter_from N    frames from N on depend on the process id (two games of one record differ from there)
//   tail_event 1     with tail_frames, a BALLNAV event in the last tail tick (past the last record, as the mod's tail
//                    events are)
//   hs N             RESULT's hs (else -1), sent whether or not the level was finished
//   gameover_at N    GameOver after frame N (a GAME_OVER event; the run ends there with STOP_AT_GAMEOVER)
//   digits 1         each picture also shows its frame number in white block digits (GUI screenshots)
//   headless_height 1  the ball's height as the fake engine gives it to a record with the default quirks (ORIG_RANDOM
//                    off, screen modes 18), not from the retail LOAD, so its records equal a headless run's
//   nudge_at N       frame N's ball x (ball_matrix only) one float step further: one frame differs from a headless run
//   point_late_at N  frame N's points one higher, as the game's 500 ms point taken off one frame late
// With BTS_RETAIL_VIEW_SHM it draws as the fake render engine: the target frame's synthetic picture, the frame played.
// It writes fake_player_seen.txt beside them ("key value" lines): cwd_ok, hidden, in_job, kill_on_close, inherited, the
// BTS_RETAIL_* variables, the LOAD it got, the run flags of each RUN (run_flags) and the frames it drew (drawn, a
// comma list). It refuses the LOAD when its working directory is not its own folder or
// its window is not hidden, so a test of those sees the refusal text arrive too.
std::map<std::string, std::string> g_knobs;
FILE* g_seen = nullptr;

std::string knob(const char* key, const char* def = "") {
    auto it = g_knobs.find(key);
    return it == g_knobs.end() ? def : it->second;
}
void see(const std::string& key, const std::string& value) {
    std::fprintf(g_seen, "%s %s\n", key.c_str(), value.c_str());
    std::fflush(g_seen);
}
std::string env_or(const char* name, const char* def) {
    const char* v = std::getenv(name);
    return v ? v : def;
}

// Table 4.3 as the mod's take_load checks it (mod/src/player.cpp); "" when the LOAD is one retail can honour.
std::string retail_load_error(const bts_msg_load& l) {
    const uint32_t f = l.load_flags;
    if (l.level < 1 || l.level > 13) return "level " + std::to_string(l.level) + " is not 1..13";
    if (f & ~BTS_LOAD_KNOWN_FLAGS) return "unknown load flags";
    if (l.boot_ticks >= 0 || l.offset_ticks >= 0 || l.reset_frame >= 0 || l.movement_check >= 0)
        return "boot ticks, offset ticks, reset frame and movement check must be negative";
    if (l.seed) return "seed must be 0";
    if (f & BTS_LOAD_RESET_PRECISION) return "RESET_PRECISION must be off";
    if (!(f & BTS_LOAD_ORIG_RANDOM)) return "ORIG_RANDOM must be on";
    if (!(f & BTS_LOAD_EXTRA_X87)) return "EXTRA_X87 must be on";
    if (f & BTS_LOAD_EXPORT_LEVEL) return "EXPORT_LEVEL is refused";
    if (l.screen_modes >= 0) return "screen_modes must be negative";
    if (l.ball_order[0]) return "ball_order must be empty";
    return "";
}

int player_main() {
    namespace fs = std::filesystem;
    {
        std::ifstream in("fake_player.txt");
        for (std::string line; std::getline(in, line);) {
            size_t sp = line.find(' ');
            if (sp != std::string::npos) g_knobs[line.substr(0, sp)] = line.substr(sp + 1);
        }
    }
    g_seen = std::fopen("fake_player_seen.txt", "w");
    if (!g_seen) return 9;

    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::error_code ec;
    const bool cwd_ok = fs::equivalent(fs::current_path(ec), fs::path(exe).parent_path(), ec);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    GetStartupInfoW(&si);
    const bool hidden = (si.dwFlags & STARTF_USESHOWWINDOW) && si.wShowWindow == SW_HIDE;
    BOOL in_job = FALSE;
    IsProcessInJob(GetCurrentProcess(), nullptr, &in_job);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    const bool kill_on_close = in_job &&
                               QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &li, sizeof li, nullptr) &&
                               (li.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    see("cwd_ok", cwd_ok ? "1" : "0");
    see("hidden", hidden ? "1" : "0");
    see("in_job", in_job ? "1" : "0");
    see("kill_on_close", kill_on_close ? "1" : "0");
    // The processes of its immediate job: 1 when the job is the game's own (a job the test runner sits in holds more).
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION acct{};
    see("job_processes", in_job && QueryInformationJobObject(nullptr, JobObjectBasicAccountingInformation, &acct,
                                                             sizeof acct, nullptr)
                             ? std::to_string(acct.ActiveProcesses)
                             : "0");
    if (std::string h = knob("inherit"); !h.empty()) {
        HANDLE value = reinterpret_cast<HANDLE>(std::strtoull(h.c_str(), nullptr, 10));
        const bool raw = WaitForSingleObject(value, 0) == WAIT_OBJECT_0;
        bool same = raw;
        if (std::string name = knob("inherit_name"); !name.empty()) {
            // The same kernel object, opened by its name: a handle of this process that only shares the value is not.
            using Compare = BOOL(WINAPI*)(HANDLE, HANDLE);
            auto compare = reinterpret_cast<Compare>(
                reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernelbase.dll"), "CompareObjectHandles")));
            std::wstring wide(name.begin(), name.end());
            HANDLE by_name = OpenEventW(SYNCHRONIZE, FALSE, wide.c_str());
            same = raw && compare && by_name && compare(value, by_name);
            // The comparison can say "same" at all: the event opened by name against itself.
            see("inherit_selfcheck", compare && by_name && compare(by_name, by_name) ? "1" : "0");
            if (by_name) CloseHandle(by_name);
        }
        see("inherited", same ? "1" : "0");
        see("inherited_raw", raw ? "1" : "0");
    }
    for (const char* v : {BTS_RETAIL_ENV_PIPE, BTS_RETAIL_ENV_SHM, BTS_RETAIL_ENV_VIEW_SHM, BTS_RETAIL_ENV_PARENT_PID,
                          BTS_RETAIL_ENV_OPTIONS})
        see(std::string("env_") + v, env_or(v, "(unset)"));
    see("pid", std::to_string(pid()));

    opt.pipe = env_or(BTS_RETAIL_ENV_PIPE, "");
    if (opt.pipe.empty()) {  // the game started by hand: the mod is inert
        std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(knob("inert_ms", "0").c_str())));
        return 0;
    }
    if (std::string e = knob("exit_early"); !e.empty()) return std::atoi(e.c_str());
    opt.shm = env_or(BTS_RETAIL_ENV_SHM, "");
    opt.crash_at = std::atoll(knob("crash_at", "-1").c_str());
    opt.hang_at = std::atoll(knob("hang_at", "-1").c_str());
    opt.finish_z = std::atof(knob("finish_z", "150").c_str());
    opt.frame_sleep_us = std::atoi(knob("frame_sleep_us", "0").c_str());
    opt.tail_frames = std::atoi(knob("tail_frames", "0").c_str());
    opt.jitter_from = std::atoll(knob("jitter_from", "-1").c_str());
    opt.tail_event = knob("tail_event") == "1";
    opt.gameover_at = std::atoll(knob("gameover_at", "-1").c_str());
    opt.digits = knob("digits") == "1";
    opt.nudge_at = std::atoll(knob("nudge_at", "-1").c_str());
    opt.point_late_at = std::atoll(knob("point_late_at", "-1").c_str());
    connect_pipe();
    g_shm = map_shm();
    if (std::string view = env_or(BTS_RETAIL_ENV_VIEW_SHM, ""); !view.empty()) {
        g_view = reinterpret_cast<bts_view_header*>(map_shm(view));
        if (g_view->magic != BTS_VIEW_MAGIC || g_view->version != BTS_VIEW_VERSION) die("not a version 1 view block");
        at(g_view->engine_frame).store(-1);
        at(g_view->attached).store(1, std::memory_order_release);
        g_on_draw = [](int64_t i) {
            static std::string drawn;
            drawn += (drawn.empty() ? "" : ",") + std::to_string(i);
            see("drawn", drawn);
        };
    }
    if (hdr()->magic != BTS_SHM_MAGIC || hdr()->proto_version != BTS_PROTO_VERSION ||
        hdr()->trace_record_size != sizeof(bts_trace_record))
        die("shared memory layout mismatch");

    bts_msg_hello hello{};
    hello.proto_version = std::atoi(knob("proto", std::to_string(BTS_PROTO_VERSION).c_str()).c_str());
    hello.engine_flags = (knob("no_retail_flag") == "1" ? 0u : uint32_t{BTS_ENGINE_RETAIL}) | BTS_ENGINE_PHYS2002;
    hello.pointer_bits = 32;
    std::snprintf(hello.build, sizeof hello.build, "BTStudioIO 0.1.0 btsio-0314-fake0000; BML+ SDK 0.3.14 (fake player)");
    std::snprintf(hello.physics_sha256, sizeof hello.physics_sha256, "%s",
                  knob("physics", "e72e4afcfa5c33a7d3d27776137f8c997b3c52d89d8a8a4745f1ca21e45893ec").c_str());
    send_msg(BTS_MSG_HELLO, &hello, sizeof hello);

    int32_t level = 0;
    double height = 2;
    bool refused = false;
    uint32_t type;
    std::vector<uint8_t> p;
    while (recv_msg(&type, p)) {
        if (type == BTS_MSG_LOAD && p.size() >= sizeof(bts_msg_load)) {
            if (knob("no_loaded") == "1") continue;
            bts_msg_load load;
            std::memcpy(&load, p.data(), sizeof load);
            see("load", std::to_string(load.level) + " " + std::to_string(load.load_flags) + " " +
                            std::to_string(load.boot_ticks) + " " + std::to_string(load.offset_ticks) + " " +
                            std::to_string(load.reset_frame) + " " + std::to_string(load.movement_check) + " " +
                            std::to_string(load.seed) + " " + std::to_string(load.screen_modes) + " " +
                            std::to_string(load.sr_tail_max) + " [" + load.ball_order + "]");
            std::string error = knob("refuse");
            if (error.empty() && !cwd_ok) error = "fake player: the working directory is not Bin";
            if (error.empty() && !hidden) error = "fake player: the window was not started hidden";
            if (error.empty()) error = retail_load_error(load);
            level = load.level;
            height = quirk_height(load);
            if (knob("headless_height") == "1") {
                bts_msg_load as_headless = load;
                as_headless.load_flags &= ~uint32_t{BTS_LOAD_ORIG_RANDOM};
                as_headless.screen_modes = 18;
                height = quirk_height(as_headless);
            }
            bts_msg_loaded loaded{};
            loaded.ok = error.empty();
            refused = !error.empty();
            std::snprintf(loaded.error, sizeof loaded.error, "%s", error.c_str());
            send_msg(BTS_MSG_LOADED, &loaded, sizeof loaded);
        } else if (type == BTS_MSG_RUN && p.size() >= sizeof(bts_msg_run) && !refused) {
            bts_msg_run r;
            std::memcpy(&r, p.data(), sizeof r);
            see("run_flags", std::to_string(r.run_flags));
            if (opt.crash_at >= 0 && knob("crash_dump") == "1")
                std::fclose(std::fopen(("crash-" + std::to_string(pid()) + ".dmp").c_str(), "w"));
            bts_msg_done d = run(r, level, height);
            if (knob("hang_before_done") == "1")
                for (;;) sleep_us(1000000);
            bts_retail_result res{};
            res.version = BTS_RETAIL_VERSION;
            res.run_id = r.run_id;
            res.level_finished = d.finish_frame >= 0;
            res.sr_tail_frames = res.level_finished ? opt.tail_frames : 0;
            res.sr_at_finish = res.level_finished ? d.sr_ms : -1;
            res.points = res.lives = res.life_bonus = res.level_bonus = res.followers = res.hs = -1;
            res.hs = std::atoi(knob("hs", "-1").c_str());  // the mod sends its sum whatever the end
            res.movement_check_0 = 4;
            res.rand_seed_0 = 3560118427u;
            res.ms_to_hello = 1;
            res.ms_to_loaded = 2;
            res.ms_load = 3;
            res.ms_run = 4;
            send_msg(BTS_MSG_RETAIL_RESULT, &res, sizeof res);
            send_msg(BTS_MSG_DONE, &d, sizeof d);
        } else if (type == BTS_MSG_BYE) {
            std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(knob("exit_ms", "0").c_str())));
            break;
        }
    }
    return 0;
}
#endif

}  // namespace

#ifdef BTS_FAKE_PLAYER
int main() { return player_main(); }
#else
namespace {

void send_restored(uint32_t outcome, int64_t frame, uint64_t event_bytes, const std::string& reason) {
    bts_msg_restored m{};
    m.outcome = outcome;
    m.restore_us = 1500;
    m.frame = frame;
    m.event_bytes = event_bytes;
    std::snprintf(m.reason, sizeof m.reason, "%s", reason.c_str());
    send_log(0, "fake engine: restored outcome " + std::to_string(outcome) + " frame " + std::to_string(frame) +
                    (reason.empty() ? "" : ": " + reason));
    if (!g_ss.log_after_restore_kb) return send_msg(BTS_MSG_RESTORED, &m, sizeof m);
    // Short LOG lines in the same write as the answer keep the core's reader busy after it handed the answer on.
    const std::string text = "fake engine: a log line after the restore's answer";
    const bts_msg_header rh{BTS_MSG_RESTORED, uint32_t(sizeof m)};
    const bts_msg_header lh{BTS_MSG_LOG, uint32_t(sizeof(bts_msg_log) + text.size())};
    const bts_msg_log lg{0, uint32_t(text.size())};
    std::vector<uint8_t> buf;
    auto put = [&](const void* d, size_t n) { buf.insert(buf.end(), (const uint8_t*)d, (const uint8_t*)d + n); };
    put(&rh, sizeof rh), put(&m, sizeof m);
    while (buf.size() < size_t(g_ss.log_after_restore_kb) << 10)
        put(&lh, sizeof lh), put(&lg, sizeof lg), put(text.data(), text.size());
    if (!write_all(buf.data(), buf.size())) std::exit(0);
}

void on_config(const std::vector<uint8_t>& p) {
    bts_msg_snapshot_config c{};
    if (p.size() < sizeof c) return send_log(2, "fake engine: short snapshot CONFIG ignored");
    std::memcpy(&c, p.data(), sizeof c);
    c.store[sizeof c.store - 1] = 0, c.tag[sizeof c.tag - 1] = 0;
    send_log(0, "fake engine: snapshot CONFIG interval " + std::to_string(c.interval_ms) + " flags " +
                    std::to_string(c.flags) + " store " + c.store);
    if (!g_ss.capable) return send_log(2, "fake engine: this engine keeps no snapshots; CONFIG ignored");
    if (c.version != BTS_SNAPSHOT_VERSION || c.reserved || (c.flags & ~BTS_SS_KNOWN_FLAGS) ||
        (c.interval_ms && (!c.store[0] || !c.tag[0])))
        return send_log(2, "fake engine: snapshot CONFIG with another version or unknown fields ignored");
    g_ss.interval_ms = c.interval_ms;
    g_ss.flags = c.flags;
    g_ss.store = c.store, g_ss.tag = c.tag;
}

void on_restore(const std::vector<uint8_t>& p, bool last_run_error, Sim& sim, int64_t& consumed) {
    bts_msg_restore m{};
    if (p.size() < sizeof m) return send_restored(BTS_RESTORE_REFUSED, -1, 0, "short RESTORE");
    std::memcpy(&m, p.data(), sizeof m);
    m.file[sizeof m.file - 1] = 0;
    send_log(0, "fake engine: RESTORE frame " + std::to_string(m.frame) + " file " + m.file);
    if (!g_ss.capable) return send_restored(BTS_RESTORE_REFUSED, -1, 0, "this engine keeps no snapshots");
    if (g_ss.lost) return send_restored(BTS_RESTORE_REFUSED, -1, 0, "the engine lost its world in an earlier restore");
    ++g_ss.restores;
    if (g_ss.restore_delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(g_ss.restore_delay_ms));
    auto refuse = [&](const std::string& why) {
        g_ss.locked = true;
        send_restored(BTS_RESTORE_REFUSED, -1, 0, why);
    };
    if (last_run_error) return refuse("the last run ended with an error");
    if (g_ss.refuse_from && g_ss.restores >= g_ss.refuse_from) return refuse("asked to refuse the restore");
    std::vector<uint8_t> file;
    if (std::FILE* f = std::fopen((g_ss.store + "/" + m.file).c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        file.resize(n > 0 ? size_t(n) : 0);
        if (!file.empty() && std::fread(file.data(), 1, file.size(), f) != file.size()) file.clear();
        std::fclose(f);
    }
    Sim state;
    uint64_t events = 0;
    const size_t head = sizeof kStateMagic + sizeof state + sizeof events;
    if (file.size() < head || std::memcmp(file.data(), kStateMagic, sizeof kStateMagic))
        return refuse("the snapshot file cannot be read");
    std::memcpy(&state, file.data() + sizeof kStateMagic, sizeof state);
    std::memcpy(&events, file.data() + sizeof kStateMagic + sizeof state, sizeof events);
    if (state.frame != m.frame || head + events > file.size() || events > hdr()->event_capacity)
        return refuse("the snapshot file does not hold the state of frame " + std::to_string(m.frame));
    if (g_ss.refuse_forward && state.frame > consumed) return refuse("asked to refuse a restore forward");
    if (g_ss.lose_from && g_ss.restores >= g_ss.lose_from) {
        g_ss.lost = true;
        return send_restored(BTS_RESTORE_LOST, -1, 0, "asked to lose the restore");
    }
    const int64_t s = state.frame;
    if (events) std::memcpy(g_shm + hdr()->event_offset, file.data() + head, events);
    at(hdr()->trace_count).store(uint64_t(s), std::memory_order_release);
    at(hdr()->event_bytes).store(events, std::memory_order_release);
    at(hdr()->frames_consumed).store(uint64_t(s), std::memory_order_release);
    if (g_view) at(g_view->engine_frame).store(s - 1, std::memory_order_release);
    sim = state;
    consumed = s;
    g_ss.locked = false;
    g_ss.restored = true;
    send_restored(BTS_RESTORE_OK, s, events, "");
}

}  // namespace

int main(int argc, char** argv) {
    // BTS_FAKE_ENGINE_ARGS: more test knobs, blank-separated, after the command line's (for a child process whose
    // engine arguments a test cannot give, such as the CLI's sessions).
    std::vector<std::string> args(argv, argv + argc);
    if (const char* e = std::getenv("BTS_FAKE_ENGINE_ARGS")) {
        std::istringstream words(e);
        for (std::string w; words >> w;) args.push_back(w);
    }
    argc = static_cast<int>(args.size());
    for (int i = 1; i < argc; ++i) {
        std::string a = args[size_t(i)];
        const char* v = i + 1 < argc ? args[size_t(i) + 1].c_str() : "";
        if (a == "--pipe") opt.pipe = v, ++i;
        else if (a == "--shm") opt.shm = v, ++i;
        else if (a == "--studio-host") continue;
        else if (a == "--root") ++i;
        else if (a == "--crash-at") opt.crash_at = std::atoll(v), ++i;
        else if (a == "--hang-at") opt.hang_at = std::atoll(v), ++i;
        else if (a == "--jitter-from") opt.jitter_from = std::atoll(v), ++i;
        else if (a == "--frame-sleep-us") opt.frame_sleep_us = std::atoi(v), ++i;
        else if (a == "--boot-ms") opt.boot_ms = std::atoi(v), ++i;
        else if (a == "--finish-z") opt.finish_z = std::atof(v), ++i;
        else if (a == "--fail-load") opt.fail_load = true;
        else if (a == "--exit-early") opt.exit_early = std::atoi(v), ++i;
        else if (a == "--no-hello") opt.no_hello = true;
        else if (a == "--phys2002") opt.phys2002 = true;
        else if (a == "--piece") opt.piece = true;
        else if (a == "--ivp0") opt.ivp0 = std::atof(v), ++i;
        else if (a == "--tail-frames") opt.tail_frames = std::atoi(v), ++i;
        else if (a == "--view-shm") opt.view_shm = v, ++i;
        else if (a == "--render") ++i;
        else if (a == "--no-snapshots") g_ss.capable = false;
        else if (a == "--state-kb") g_ss.state_bytes = uint64_t(std::atoll(v)) << 10, ++i;
        else if (a == "--refuse-restore") g_ss.refuse_from = std::atoi(v), ++i;
        else if (a == "--lose-restore") g_ss.lose_from = std::atoi(v), ++i;
        else if (a == "--restore-delay-ms") g_ss.restore_delay_ms = std::atoi(v), ++i;
        else if (a == "--refuse-forward") g_ss.refuse_forward = true;
        else if (a == "--log-after-restore-kb") g_ss.log_after_restore_kb = std::atoi(v), ++i;
        else if (a == "--wrong-after-restore") g_ss.wrong_from = std::atoll(v), ++i;
        else if (a == "--wrong-hash-after-restore") g_ss.wrong_hash = true;
        else if (a == "--wrong-event-after-restore") g_ss.wrong_event = true;
        else if (a == "--die-idle-ms") opt.die_idle_ms = std::atoi(v), ++i;
        else if (a == "--late-event-at" && i + 2 < argc)
            opt.late_event_at = std::atoll(v), opt.late_event_ms = std::atoi(args[size_t(i) + 2].c_str()), i += 2;
        else die(("unknown argument " + a).c_str());
    }
    if (opt.pipe.empty() || opt.shm.empty()) die("--pipe and --shm are required");
    if (const char* e = std::getenv("BTS_FAKE_NO_HELLO"); e && std::string(e) == "1") opt.no_hello = true;
    if (opt.exit_early >= 0) {
        std::fprintf(stderr, "fake engine: exiting early as asked\n");
        return opt.exit_early;
    }
    if (opt.phys2002) g_ss.capable = false;  // the 2002 physics keeps no snapshots
    connect_pipe();
    if (opt.no_hello)
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    g_shm = map_shm();
    if (!opt.view_shm.empty()) {
        g_view = reinterpret_cast<bts_view_header*>(map_shm(opt.view_shm));
        if (g_view->magic != BTS_VIEW_MAGIC || g_view->version != BTS_VIEW_VERSION) die("not a version 1 view block");
        at(g_view->attached).store(1, std::memory_order_release);
    }
    if (hdr()->magic != BTS_SHM_MAGIC || hdr()->proto_version != BTS_PROTO_VERSION ||
        hdr()->trace_record_size != sizeof(bts_trace_record))
        die("shared memory layout mismatch");

    bts_msg_hello hello{};
    hello.proto_version = BTS_PROTO_VERSION;
    hello.engine_flags = opt.phys2002 ? BTS_ENGINE_PHYS2002 : BTS_ENGINE_X87_SOFT;
    if (g_ss.capable) hello.engine_flags |= BTS_ENGINE_SNAPSHOTS;
    if (opt.phys2002)  // the 2002 physics_RT.dll (core/src/engine.hpp kPhys2002Sha256)
        std::snprintf(hello.physics_sha256, sizeof hello.physics_sha256, "%s",
                      "e72e4afcfa5c33a7d3d27776137f8c997b3c52d89d8a8a4745f1ca21e45893ec");
    hello.pointer_bits = sizeof(void*) * 8;
    std::snprintf(hello.build, sizeof hello.build, "bts-fake-engine 1");
    send_msg(BTS_MSG_HELLO, &hello, sizeof hello);

    int32_t level = 0;
    Sim sim;
    bool ran = false;
    int32_t last_end = -1;
    int64_t consumed = 0;
    uint32_t type;
    std::vector<uint8_t> p;
    for (;;) {
        // Between runs: a fake engine told to die while idle exits when nothing comes for that long after a run.
        if (ran && opt.die_idle_ms > 0) {
            auto idle_since = std::chrono::steady_clock::now();
            while (!readable()) {
                if (std::chrono::steady_clock::now() - idle_since > std::chrono::milliseconds(opt.die_idle_ms))
                    std::_Exit(5);
                sleep_us(1000);
            }
        }
        if (!recv_msg(&type, p)) break;
        if (type >= BTS_MSG_SNAPSHOT_FIRST && type <= BTS_MSG_SNAPSHOT_LAST)
            send_log(0, "fake engine: snapshot message " + std::to_string(type));
        if (type == BTS_MSG_LOAD && p.size() >= sizeof(bts_msg_load)) {
            bts_msg_load load;
            std::memcpy(&load, p.data(), sizeof load);
            level = load.level;
            sim.y = quirk_height(load);
            if (!opt.phys2002 && !(load.load_flags & BTS_LOAD_VIEW_UPDATE)) sim.y += 0.01;
            if (opt.boot_ms) std::this_thread::sleep_for(std::chrono::milliseconds(opt.boot_ms));
            bts_msg_loaded loaded{};
            loaded.ok = !opt.fail_load;
            if (opt.fail_load) std::snprintf(loaded.error, sizeof loaded.error, "asked to fail");
            // As the host: unknown flags and a display-mode count outside 1..1024 are refused.
            if ((load.load_flags & ~(BTS_LOAD_KNOWN_FLAGS | (opt.phys2002 ? 0u : BTS_LOAD_VIEW_UPDATE))) || load.screen_modes == 0 || load.screen_modes > 1024) {
                loaded.ok = 0;
                std::snprintf(loaded.error, sizeof loaded.error, "bad load flags or screen_modes");
            }
            g_level_pending = (load.load_flags & BTS_LOAD_EXPORT_LEVEL) && loaded.ok ? level_blob(level)
                                                                                     : std::vector<uint8_t>{};
            loaded.level_bytes = 0;   // LEVEL comes during the first RUN
            send_msg(BTS_MSG_LOADED, &loaded, sizeof loaded);
        } else if (type == BTS_MSG_RUN && p.size() >= sizeof(bts_msg_run)) {
            bts_msg_run r;
            std::memcpy(&r, p.data(), sizeof r);
            bts_msg_done d{};
            // As the host: a RUN after a run that ended the level (or failed) is refused unless a restore came between;
            // after a refused or lost restore every RUN is.
            const bool ended = last_end == BTS_END_FINISH || last_end == BTS_END_GAMEOVER || last_end == BTS_END_ERROR;
            if (g_ss.lost || g_ss.locked || (ran && ended && !g_ss.restored)) {
                d.run_id = r.run_id;
                d.end_reason = BTS_END_ERROR;
                d.frames_played = consumed;
                d.finish_frame = -1;
                d.sr_ms = -1;
                std::snprintf(d.error, sizeof d.error, "%s",
                              g_ss.lost || g_ss.locked ? "the engine refuses runs until a restore succeeds"
                                                       : "the level has ended");
            } else {
                const bool restored = g_ss.restored;
                d = run_sim(r, level, sim, !ran && !restored, restored);
                g_ss.restored = false;
                ran = true;
                consumed = sim.frame;
            }
            last_end = d.end_reason;
            send_msg(BTS_MSG_DONE, &d, sizeof d);
        } else if (type == BTS_MSG_SNAPSHOT_CONFIG) {
            on_config(p);
        } else if (type == BTS_MSG_RESTORE) {
            on_restore(p, last_end == BTS_END_ERROR, sim, consumed);
        } else if (type == BTS_MSG_BYE) {
            break;
        } else if (type >= BTS_MSG_SNAPSHOT_FIRST && type <= BTS_MSG_SNAPSHOT_LAST) {
            send_log(2, "fake engine: unknown snapshot message " + std::to_string(type));
        }
    }
    return 0;
}
#endif
