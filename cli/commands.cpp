// The commands of btstudio (docs/cli.md). Each one builds its result as JSON; main.cpp prints it.
#include "cli.hpp"

#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <thread>

namespace fs = std::filesystem;

namespace cli {

// ---------------------------------------------------------------------------------------------------------------------
// Basics

void usage(const std::string& message) { throw Error{"usage", message, kExitUsage}; }

void check(bts_status status) {
    if (status != BTS_OK) throw Error{bts_status_name(status), bts_last_error()};
}

namespace {

[[noreturn]] void fail(const char* code, const std::string& message) { throw Error{code, message}; }

fs::path to_path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string from_path(const fs::path& p) {
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string absolute(const std::string& p) {
    std::error_code ec;
    return from_path(fs::absolute(to_path(p), ec).lexically_normal());
}
// The core's rule for .tas files: one file is one record, however its path is spelled (case on Windows, links).
bool same_file(const std::string& a, const std::string& b) {
    std::error_code ec;
    bool eq = fs::equivalent(to_path(a), to_path(b), ec);
    return ec ? absolute(a) == absolute(b) : eq;
}
std::string extension(const std::string& p) {
    std::string e = from_path(to_path(p).extension());
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return e;
}

// Shortest text that reads back to the same double; "" for NaN (an empty CSV cell).
std::string number(double v) {
    if (std::isnan(v)) return "";
    char buf[32];
    auto r = std::to_chars(buf, buf + sizeof buf, v);
    return std::string(buf, r.ptr);
}

std::string hex64(uint64_t v) {
    char buf[20];
    std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(v));
    return buf;
}
std::string colour_text(uint32_t c) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "#%06x", c & 0xFFFFFFu);
    return buf;
}
uint32_t parse_colour(const std::string& s) {
    if (s.size() != 7 || s[0] != '#') usage("a colour is #rrggbb, not " + s);
    uint32_t v = 0;
    auto r = std::from_chars(s.data() + 1, s.data() + 7, v, 16);
    if (r.ec != std::errc() || r.ptr != s.data() + 7) usage("a colour is #rrggbb, not " + s);
    return v;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t at = s.find(sep, start);
        out.push_back(s.substr(start, at - start));
        if (at == std::string::npos) return out;
        start = at + 1;
    }
}

const char* const kKeyNames[] = {"up", "down", "left", "right", "shift", "space", "q", "esc", "enter"};

const char* state_name(int32_t s) {
    switch (s) {
        case BTS_TRACE_EMPTY: return "empty";
        case BTS_TRACE_RUNNING: return "running";
        case BTS_TRACE_COMPLETE: return "complete";
        case BTS_TRACE_FAILED: return "failed";
        case BTS_TRACE_CANCELLED: return "cancelled";
        case BTS_TRACE_STALE: return "stale";
    }
    return "unknown";
}
const char* end_name(int32_t e) {
    switch (e) {
        case BTS_END_INPUT: return "input";
        case BTS_END_FINISH: return "finish";
        case BTS_END_GAMEOVER: return "gameover";
        case BTS_END_END_FRAME: return "end_frame";
        case BTS_END_CANCELLED: return "cancelled";
        case BTS_END_ERROR: return "error";
    }
    return nullptr;
}
const char* event_name(int32_t k) {
    switch (k) {
        case BTS_EV_LEVEL_START: return "level_start";
        case BTS_EV_SECTOR: return "sector";
        case BTS_EV_DEATH: return "death";
        case BTS_EV_RESPAWN: return "respawn";
        case BTS_EV_BALL_CHANGE: return "ball_change";
        case BTS_EV_EXTRA_POINT: return "extra_point";
        case BTS_EV_EXTRA_LIFE: return "extra_life";
        case BTS_EV_LEVEL_FINISH: return "level_finish";
        case BTS_EV_GAME_OVER: return "game_over";
        case BTS_EV_PAUSE: return "pause";
        case BTS_EV_BALLNAV: return "ballnav";
        case BTS_EV_CAMNAV: return "camnav";
        case BTS_EV_SR_START: return "sr_start";
        case BTS_EV_WARNING: return "warning";
    }
    return "unknown";
}

// m:ss.mmm of sr_ms, truncated to whole milliseconds.
std::string sr_text(double ms) {
    if (!(ms >= 0)) return "";
    auto t = static_cast<long long>(std::floor(ms));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld:%02lld.%03lld", t / 60000, t / 1000 % 60, t % 1000);
    return buf;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Arguments

namespace {

const std::map<std::string, int> kArity = {
    {"--json", 0},     {"--engine", 1},      {"--game-root", 1}, {"--backend", 1},  {"--config-dir", 1},
    {"--timeout", 1},  {"--level", 1},       {"--fields", 1},    {"--from", 1},     {"--to", 1},
    {"--every", 1},    {"--csv", 1},         {"--raw", 1},       {"--png", 1},      {"--colour", 1},   {"--width", 1},
    {"--splits", 0},   {"--delta-curve", 1}, {"-o", 1},          {"--set-keys", 2}, {"--insert", 1},
    {"--delete", 1},   {"--rate", 2},        {"--keep-time", 0}, {"--name", 1},     {"--unset", 1},
    {"--probe", 0},    {"--copy", 1},        {"--mod", 1},       {"--yes", 0},      {"--verify", 0},
    {"--trace-text", 1}, {"--events", 1},    {"--visible", 0},   {"--keep-focus", 0}, {"--run-delay-ms", 1},
    {"--at", 1},       {"--pictures", 1},    {"--pause-ms", 1},  {"--size", 1},     {"--draw-all", 0},
    {"--snapshots", 1}, {"--snapshot-budget", 1}};
const std::vector<std::string> kGlobal = {"--json",    "--engine",     "--game-root",  "--backend",
                                          "--config-dir", "--timeout", "--snapshots", "--snapshot-budget"};

bool contains(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

// Options release 1.0 spelled differently, still taken: {the old spelling, the option}.
const std::map<std::string, std::string> kOldOptions = {{"--savestates", "--snapshots"},
                                                        {"--savestate-budget", "--snapshot-budget"}};

// The option a word of the command line names.
std::string option_name(const std::string& word) {
    auto it = kOldOptions.find(word);
    return it == kOldOptions.end() ? word : it->second;
}

}  // namespace

// The settable quirk an option names (--extra-x87 is extra_x87), or false.
static bool quirk_option(const std::string& option, bts_quirk_info* out) {
    if (option.rfind("--", 0) != 0) return false;
    std::string id = option.substr(2);
    std::replace(id.begin(), id.end(), '-', '_');
    for (int32_t i = 0; i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        if (bts_quirk_at(i, &q) == BTS_OK && id == q.id && !q.locked) {
            *out = q;
            return true;
        }
    }
    return false;
}

// A quirk's value from the command line: on, off, true, false, 1, 0 for a switch; a whole number for a count.
static int32_t quirk_value(const bts_quirk_info& q, const std::string& text) {
    std::string what = std::string("--") + q.id;
    std::replace(what.begin(), what.end(), '_', '-');
    if (q.kind == BTS_QUIRK_SWITCH) {
        if (text == "on" || text == "true" || text == "1") return 1;
        if (text == "off" || text == "false" || text == "0") return 0;
        usage(what + " is on or off, not " + text);
    }
    return int32_t(parse_int(text, what.c_str()));
}

bool Args::has(const std::string& name) const {
    return std::any_of(opts.begin(), opts.end(), [&](const auto& o) { return o.first == name; });
}
const std::string* Args::get(const std::string& name) const {
    for (auto it = opts.rbegin(); it != opts.rend(); ++it)
        if (it->first == name && !it->second.empty()) return &it->second[0];
    return nullptr;
}
int64_t Args::get_int(const std::string& name, int64_t fallback) const {
    const std::string* v = get(name);
    return v ? parse_int(*v, name.c_str()) : fallback;
}

int64_t parse_int(const std::string& text, const char* what) {
    int64_t v = 0;
    auto r = std::from_chars(text.data(), text.data() + text.size(), v);
    if (text.empty() || r.ec != std::errc() || r.ptr != text.data() + text.size())
        usage(std::string(what) + ": not an integer: " + text);
    return v;
}
double parse_double(const std::string& text, const char* what) {
    char* end = nullptr;
    double v = std::strtod(text.c_str(), &end);
    if (text.empty() || end != text.c_str() + text.size() || !std::isfinite(v))
        usage(std::string(what) + ": not a number: " + text);
    return v;
}

Args parse_args(const std::vector<std::string>& argv, const std::vector<std::string>& allowed) {
    Args a;
    for (size_t i = 0; i < argv.size(); ++i) {
        const std::string w = option_name(argv[i]);
        bool option = w.size() > 1 && w[0] == '-' && !std::isdigit(static_cast<unsigned char>(w[1]));
        if (!option) {
            a.pos.push_back(w);
            continue;
        }
        bts_quirk_info q{};
        if (contains(allowed, "--level") && quirk_option(w, &q)) {
            if (i + 1 >= argv.size()) usage(w + " needs 1 value(s)");
            a.opts.push_back({w, {argv[i + 1]}});
            ++i;
            continue;
        }
        auto it = kArity.find(w);
        if (it == kArity.end() || !(contains(allowed, w) || contains(kGlobal, w))) usage("unknown option " + w);
        if (i + it->second >= argv.size()) usage(w + " needs " + std::to_string(it->second) + " value(s)");
        a.opts.push_back({w, std::vector<std::string>(argv.begin() + i + 1, argv.begin() + i + 1 + it->second)});
        i += it->second;
    }
    return a;
}

void apply_globals(Context& ctx, const Args& a) {
    if (a.has("--json")) ctx.json = true;
    if (auto v = a.get("--engine")) ctx.engine = *v;
    if (auto v = a.get("--game-root")) ctx.game_root = *v;
    if (auto v = a.get("--backend")) {
        if (*v != "x87soft" && *v != "phys2002") usage("--backend is x87soft or phys2002");
        ctx.backend = *v;
    }
    if (auto v = a.get("--timeout")) ctx.timeout_s = parse_double(*v, "--timeout");
    if (auto v = a.get("--snapshots")) {
        if (*v == "off") {
            ctx.snapshot_ms = -1;
        } else if (*v == "on") {
            ctx.snapshot_ms = 2000;
        } else {
            char* end = nullptr;
            const double seconds = std::strtod(v->c_str(), &end);
            if (v->empty() || end != v->c_str() + v->size() || !std::isfinite(seconds) || seconds < 0.001 ||
                seconds > 3600)
                usage("--snapshots is off, on or SECONDS (0.001 to 3600)");
            ctx.snapshot_ms = int32_t(std::max(1.0, std::round(seconds * 1000)));
        }
    }
    if (auto v = a.get("--snapshot-budget")) {
        int64_t mb = parse_int(*v, "--snapshot-budget");
        if (mb < 1 || mb > 1048576) usage("--snapshot-budget is MB, 1 to 1048576");
        ctx.snapshot_budget_mb = int32_t(mb);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Context, project and records

Context::~Context() { close_project(); }

void Context::close_project() {
    if (session) bts_session_close(session);
    if (project) bts_project_close(project);
    session = nullptr;
    project = nullptr;
    session_key.clear();
    current = 0;
    runs.clear();
}

std::string env_utf8(const char* name) {
#ifdef _WIN32
    std::wstring w(name, name + std::strlen(name));
    const wchar_t* v = _wgetenv(w.c_str());
    return v ? from_path(fs::path(v)) : std::string();
#else
    const char* v = std::getenv(name);
    return v ? v : "";
#endif
}

bool file_exists(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(to_path(path), ec);
}

namespace {

bts_project* project(Context& ctx) {
    if (!ctx.project) check(bts_project_new(&ctx.project));
    return ctx.project;
}

bts_record_info record_info(Context& ctx, bts_record_id id) {
    bts_record_info i{};
    check(bts_record_info_get(ctx.project, id, &i));
    return i;
}

bts_record_id find_record(Context& ctx, const std::string& name) {
    bts_record_id id = 0;
    check(bts_record_find(project(ctx), name.c_str(), &id));
    return id;
}

int32_t level_arg(const Args& a) {
    int64_t level = a.get_int("--level", 0);
    if (level < 1 || level > 13) usage("--level is 1..13");
    return int32_t(level);
}

// A record argument: in the REPL a record name of the open project; otherwise (and as a fallback) a .tas file,
// imported once (the same file again is the same record). No argument: the REPL's current record.
bts_record_id resolve(Context& ctx, const Args& a, const std::string* token) {
    bts_project* p = project(ctx);
    bts_record_id id = 0;
    if (!token) {
        if (!ctx.current) usage(ctx.repl ? "no record: name one or open a file" : "name a .tas file");
        id = ctx.current;
    } else if (!(ctx.repl && bts_record_find(p, token->c_str(), &id) == BTS_OK)) {
        if (!file_exists(*token)) fail("BTS_E_NOT_FOUND", (ctx.repl ? "no record or file " : "no file ") + *token);
        for (int32_t i = 0; i < bts_project_record_count(p) && !id; ++i) {
            bts_record_id r = bts_project_record_at(p, i);
            std::string tas = record_info(ctx, r).tas_path;
            if (!tas.empty() && same_file(tas, *token)) id = r;
        }
        if (!id) check(bts_record_import_tas(p, token->c_str(), a.has("--level") ? level_arg(a) : 0, &id));
    }
    if (a.has("--level") && record_info(ctx, id).level != level_arg(a))
        check(bts_record_set(p, id, "level", std::to_string(level_arg(a)).c_str()));
    for (const auto& [option, values] : a.opts) {
        bts_quirk_info q{};
        if (quirk_option(option, &q)) check(bts_record_quirk_set(p, id, q.id, quirk_value(q, values.at(0))));
    }
    ctx.current = id;
    return id;
}

const std::string* pos_or_null(const Args& a, size_t i) { return i < a.pos.size() ? &a.pos[i] : nullptr; }

// ---------------------------------------------------------------------------------------------------------------------
// Sessions and runs

std::string backend_of(Context& ctx) {
    if (!ctx.backend.empty()) return ctx.backend;
    const char* v = nullptr;
    if (bts_project_get_setting(project(ctx), "backend", &v) == BTS_OK && v && *v) return v;
    return "x87soft";
}

// The settings that fix a backend's readiness problems (bts_ready_problem bits), naming only the missing part: the
// engine, the game folder or both.
std::string fix_settings(const std::string& backend, uint32_t problems) {
    std::string engine = problems & (BTS_READY_NO_ENGINE | BTS_READY_ENGINE_MISSING)
                             ? "btstudio settings engine." + backend + " EXE" : "";
    std::string game = problems & (BTS_READY_NO_GAME_ROOT | BTS_READY_GAME_ROOT_BAD)
                           ? "btstudio settings game_root." + backend + " DIR" : "";
    return engine + (!engine.empty() && !game.empty() ? " and " : "") + game;
}

// When the backend in use cannot run (no engine, no game folder, or one that fails the check), a pointer to the commands
// that say why and fix it; "" when it can.
std::string setup_hint(Context& ctx, const std::string& backend) {
    bts_session_options so{};
    so.struct_size = sizeof so;
    so.backend = backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
    so.engine_path = ctx.engine.empty() ? nullptr : ctx.engine.c_str();
    so.game_root = ctx.game_root.empty() ? nullptr : ctx.game_root.c_str();
    bts_ready_info ri{};
    ri.struct_size = sizeof ri;
    if (bts_backend_ready(&so, &ri) != BTS_OK || ri.ready) return "";
    return " (" + backend + " is not set up: see btstudio check; set it with " + fix_settings(backend, ri.problems) + ")";
}

void close_session(Context& ctx) {
    if (ctx.session) bts_session_close(ctx.session), ctx.session = nullptr;
    ctx.runs.clear();
}

int64_t snapshot_setting_interval(Context& ctx);
std::string session_reads(Context& ctx);

// The options a session is opened with: another value closes the open one and opens a new one.
std::string session_key(Context& ctx) {
    return ctx.engine + "|" + ctx.game_root + "|" + backend_of(ctx) + "|" + std::to_string(ctx.snapshot_ms) + "|" +
           std::to_string(ctx.snapshot_budget_mb);
}

bts_session* session(Context& ctx) {
    std::string backend = backend_of(ctx);
    std::string key = session_key(ctx);
    if (ctx.session && key == ctx.session_key) return ctx.session;
    close_session(ctx);
    bts_session_options o{};
    o.struct_size = sizeof o;
    o.backend = backend == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
    o.engine_path = ctx.engine.empty() ? nullptr : ctx.engine.c_str();
    o.game_root = ctx.game_root.empty() ? nullptr : ctx.game_root.c_str();
    o.spare = ctx.repl ? 0 : -1;  // a one-shot command runs each record once: a spare engine would only cost memory
    o.snapshot_interval_ms = ctx.snapshot_ms;
    o.snapshot_budget_mb = ctx.snapshot_budget_mb;
    if (bts_status st = bts_session_open(project(ctx), &o, &ctx.session); st != BTS_OK)
        throw Error{bts_status_name(st), bts_last_error() + setup_hint(ctx, backend)};
    ctx.session_key = key;
    ctx.session_snapshot_ms = snapshot_setting_interval(ctx);  // what the core read just now, by the same rule
    ctx.session_reads = session_reads(ctx);
    return ctx.session;
}

// The notices a command reports: engine errors, determinism mismatches, engine warnings and errors.
struct Note {
    bts_record_id record;
    std::string kind;
    int64_t frame;
    std::string text;
};

// The record's snapshots in the open session; none (and -1 frames) without a session.
bts_snapshot_info snapshots_of(Context& ctx, bts_record_id id) {
    bts_snapshot_info i{};
    i.struct_size = sizeof i;
    i.oldest_frame = i.newest_frame = i.last_restore_frame = -1;
    i.last_restore_ms = -1;
    i.last_refusal = "";
    if (ctx.session) check(bts_session_snapshots(ctx.session, id, &i));
    return i;
}

// A run of the record started at frame `first`: how, and when at frame 0 after an edit, why not from a snapshot.
void run_started(Context& ctx, bts_record_id id, int64_t first) {
    RunStart& r = ctx.runs[id];
    r.from = first;
    r.reason.clear();
    r.reason_text.clear();
    if (first > 0) {
        r.restore_ms = r.pending_ms;
    } else {
        r.restore_ms = -1;
        if (r.refusal) {
            const char* why = r.refusal == BTS_RESTORE_FAILURE_LOST        ? "lost"
                              : r.refusal == BTS_RESTORE_FAILURE_NO_ANSWER ? "no_answer"
                                                                           : "refused";
            r.reason = why;
            r.reason_text = std::string(r.refusal == BTS_RESTORE_FAILURE_LOST          ? "the restore failed: "
                                        : r.refusal == BTS_RESTORE_FAILURE_NO_ANSWER ? "the engine did not answer the restore: "
                                                                                     : "the engine refused the restore: ") +
                            r.refusal_text;
        } else if (!r.fault_text.empty()) {
            r.reason = "fault";
            r.reason_text = r.fault_text;
        } else if (!r.started) {
            r.reason = "first_run";
            r.reason_text = "the record's first run in this session";
        } else if (!snapshots_of(ctx, id).enabled) {
            r.reason = "off";
            r.reason_text = r.lost    ? "an earlier restore could not be put back: snapshots are off for this record"
                            : r.fault ? "a check found a difference earlier: snapshots are off for this record"
                            : ctx.snapshot_ms < 0          ? "snapshots are off"
                            : backend_of(ctx) == "phys2002" ? "the 2002 physics keeps no snapshots"
                                                            : "snapshots are off, or the engine keeps none";
        } else if (const int64_t oldest = r.held_states > 0 ? r.held_oldest : r.seen_oldest;
                   oldest < 0 || (r.edit_frame >= 0 && oldest > r.edit_frame)) {
            r.reason = "no_state";
            r.reason_text = r.edit_frame >= 0 ? "no snapshot at or before frame " + std::to_string(r.edit_frame)
                                               : std::string("no snapshot was held");
        } else {
            r.reason = "no_engine";
            r.reason_text = "the engine that held the snapshots could not continue (it ended, or the record no longer fits it)";
        }
    }
    r.started = true;
    r.edit_frame = -1;
    r.seen_oldest = -1;  // the run's own states come with its polls
    r.pending_ms = -1;
    r.refusal = 0;
    r.refusal_text.clear();
    r.fault_text.clear();
}

void drain(Context& ctx, std::vector<Note>& notes) {
    bts_notice n[64];
    int32_t count = 0;
    do {
        // What each record held before this poll: a replay from frame 0 that the poll starts is explained by it.
        for (int32_t i = 0; i < bts_project_record_count(ctx.project); ++i) {
            bts_record_id id = bts_project_record_at(ctx.project, i);
            bts_snapshot_info si = snapshots_of(ctx, id);
            RunStart& r = ctx.runs[id];
            r.held_states = si.states;
            r.held_oldest = si.oldest_frame;
            if (si.states > 0) r.seen_oldest = si.oldest_frame;
        }
        check(bts_session_poll(ctx.session, n, 64, &count));
        for (int32_t i = 0; i < count; ++i) {
            const bts_notice& x = n[i];
            if (x.kind == BTS_NOTICE_ENGINE_ERROR) notes.push_back({x.record, "engine_error", -1, x.text});
            else if (x.kind == BTS_NOTICE_DETERMINISM) notes.push_back({x.record, "determinism", x.first, x.text});
            else if (x.kind == BTS_NOTICE_LOG && x.code >= 2)
                notes.push_back({x.record, x.code == 2 ? "warning" : "error", -1, x.text});
            else if (x.kind == BTS_NOTICE_RESTORE_REFUSED)
                notes.push_back({x.record, "restore_refused", x.first, x.text});
            if (!x.record) continue;
            RunStart& r = ctx.runs[x.record];
            if (x.kind == BTS_NOTICE_INVALIDATED) {
                r.edit_frame = r.edit_frame < 0 ? x.first : std::min(r.edit_frame, x.first);
            } else if (x.kind == BTS_NOTICE_RESTORED) {
                r.pending_ms = x.code / 1000.0;
            } else if (x.kind == BTS_NOTICE_RESTORE_REFUSED) {
                r.refusal = x.code;
                r.refusal_text = x.text;
                r.lost = r.lost || x.code == BTS_RESTORE_FAILURE_LOST;
            } else if (x.kind == BTS_NOTICE_DETERMINISM && x.code == 1) {
                r.fault = true;
                r.fault_text = x.text;
            } else if (x.kind == BTS_NOTICE_RUN_STARTED) {
                run_started(ctx, x.record, x.first);
            }
        }
    } while (count == 64);
}

// Waits until the session has nothing running or due. ids are cancelled on --timeout.
void wait_idle(Context& ctx, const std::vector<bts_record_id>& ids, std::vector<Note>& notes) {
    auto start = std::chrono::steady_clock::now();
    for (;;) {
        drain(ctx, notes);
        if (!bts_session_busy(ctx.session)) return;
        std::chrono::duration<double> spent = std::chrono::steady_clock::now() - start;
        if (ctx.timeout_s > 0 && spent.count() > ctx.timeout_s) {
            for (bts_record_id id : ids) bts_session_cancel(ctx.session, id);
            fail("BTS_E_TIMEOUT", "the run did not end within --timeout " + number(ctx.timeout_s) + " s; cancelled");
        }
        bts_session_wait(ctx.session, 200);
    }
}

// Simulates the records' current versions (nothing to do for a trace that is already current) and waits.
double run_records(Context& ctx, const std::vector<bts_record_id>& ids, std::vector<Note>& notes) {
    bts_session* s = session(ctx);
    for (bts_record_id id : ids) {
        bts_record_info i = record_info(ctx, id);
        if (i.level < 1) usage("--level N (1..13) is required for " + std::string(i.name));
        check(bts_session_simulate(s, id, BTS_PRIORITY_EDITING, 0));
    }
    auto start = std::chrono::steady_clock::now();
    wait_idle(ctx, ids, notes);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

bts_trace* trace_of(Context& ctx, bts_record_id id) {
    bts_trace* t = nullptr;
    check(bts_trace_get(session(ctx), id, &t));
    return t;
}
bts_trace_info trace_info(bts_trace* t) {
    bts_trace_info i{};
    check(bts_trace_info_get(t, &i));
    return i;
}
double channel_at(bts_trace* t, const char* name, int64_t frame) {
    double v = NAN;
    check(bts_trace_channel(t, name, frame, 1, &v));
    return v;
}

// Every settable quirk of the record: a switch as true / false, a count as a number.
yyjson_mut_val* quirks_json(Context& ctx, Out& out, bts_record_id id) {
    yyjson_mut_val* o = out.obj();
    for (int32_t i = 0; i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        check(bts_quirk_at(i, &q));
        if (q.locked) continue;
        int32_t v = 0;
        check(bts_record_quirk_get(project(ctx), id, q.id, &v));
        out.put(o, q.id, q.kind == BTS_QUIRK_SWITCH ? out.boolean(v != 0) : out.integer(v));
    }
    return o;
}

// The game time between snapshots a session opened now would ask for in ms: --snapshots, else the user setting
// snapshots (seconds, or off; unset or on: 2 s); -1 when off.
int64_t snapshot_setting_interval(Context& ctx) {
    if (ctx.snapshot_ms != 0) return ctx.snapshot_ms > 0 ? ctx.snapshot_ms : -1;
    const char* v = nullptr;
    if (bts_settings_get("snapshots", &v) != BTS_OK) return -1;
    if (!v || !*v || !std::strcmp(v, "on")) return 2000;
    char* end = nullptr;
    double x = std::strtod(v, &end);
    // The core's rule (snapshot_settings): a number below 1e9, in milliseconds that fit 32 bits.
    return *end == 0 && x > 0 && x < 1e9 ? std::clamp<int64_t>(std::llround(x * 1000), 1, 4294967295) : -1;
}
// The one the open session asked for: a setting changed since then waits for the engines' restart. Without a
// session, the one the next session would ask for.
int64_t snapshot_interval(Context& ctx) {
    return ctx.session ? ctx.session_snapshot_ms : snapshot_setting_interval(ctx);
}
bool snapshots_asked(Context& ctx) { return snapshot_interval(ctx) > 0; }

const char* check_name(int32_t c) {
    switch (c) {
        case BTS_SNAPSHOT_CHECK_PENDING: return "pending";
        case BTS_SNAPSHOT_CHECK_PASSED: return "passed";
        case BTS_SNAPSHOT_CHECK_FAULT: return "fault";
        default: return "none";
    }
}

// How the record's last run started; null before its first run in this session.
yyjson_mut_val* run_start_json(Context& ctx, Out& out, bts_record_id id) {
    auto it = ctx.runs.find(id);
    if (it == ctx.runs.end() || !it->second.started) return out.null();
    const RunStart& r = it->second;
    yyjson_mut_val* o = out.obj();
    out.put(o, "from_frame", r.from);
    out.put(o, "from_snapshot", r.from > 0);
    out.put(o, "restore_ms", r.restore_ms >= 0 ? out.num(r.restore_ms) : out.null());
    out.put(o, "reason", r.reason.empty() ? out.null() : out.str(r.reason));
    out.put(o, "reason_text", r.reason_text);
    return o;
}

// The record's snapshots in the session (bts_session_snapshots), added to o.
void put_snapshots(Context& ctx, Out& out, bts_record_id id, yyjson_mut_val* o) {
    bts_snapshot_info i = snapshots_of(ctx, id);
    out.put(o, "enabled", i.enabled != 0);
    out.put(o, "states", i.states);
    out.put(o, "bytes", int64_t(i.bytes));
    out.put_opt(o, "oldest_frame", i.oldest_frame);
    out.put_opt(o, "newest_frame", i.newest_frame);
    out.put(o, "restores", i.restores);
    out.put(o, "refusals", i.refusals);
    out.put_opt(o, "last_restore_frame", i.last_restore_frame);
    out.put(o, "last_restore_ms", i.last_restore_ms >= 0 ? out.num(i.last_restore_ms) : out.null());
    out.put(o, "last_refusal", i.last_refusal ? i.last_refusal : "");
    out.put(o, "check", check_name(i.check));
}
yyjson_mut_val* snapshots_json(Context& ctx, Out& out, bts_record_id id) {
    yyjson_mut_val* o = out.obj();
    put_snapshots(ctx, out, id, o);
    return o;
}

// The result of a run: what `sim` prints, and each record's part of `compare` and `wait`.
yyjson_mut_val* summary(Context& ctx, Out& out, bts_record_id id, const std::vector<Note>& notes, double wall_s) {
    bts_record_info ri = record_info(ctx, id);
    bts_trace* t = trace_of(ctx, id);
    bts_trace_info ti = trace_info(t);
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", ri.name);
    out.put(o, "tas", ri.tas_path);
    out.put(o, "level", ri.level);
    out.put(o, "backend", backend_of(ctx));
    out.put(o, "quirks", quirks_json(ctx, out, id));
    out.put(o, "engine_build", ti.engine_build);
    out.put(o, "state", state_name(ti.state));
    const char* end = end_name(ti.end_reason);
    out.put(o, "end_reason", end ? out.str(end) : out.null());
    out.put(o, "frames", ti.frames);
    out.put(o, "record_frames", ri.frames);
    out.put_opt(o, "finish_frame", ti.finish_frame);
    out.put(o, "sr_ms", ti.sr_ms >= 0 ? out.num(ti.sr_ms) : out.null());
    out.put(o, "sr", ti.sr_ms >= 0 ? out.str(sr_text(ti.sr_ms)) : out.null());
    // The same run on a float32 SR timer (what record names usually carry; docs/core.md).
    double f32 = -1;
    if (bts_trace_sr_f32(t, &f32) != BTS_OK) f32 = -1;
    out.put(o, "sr_f32_ms", f32 >= 0 ? out.num(f32) : out.null());
    out.put(o, "sr_f32", f32 >= 0 ? out.str(sr_text(f32)) : out.null());
    int64_t last = ti.valid_frames - 1;
    // Integers held as doubles by the channels; null without a frame.
    auto whole = [&](const char* channel) {
        double v = last >= 0 ? channel_at(t, channel, last) : NAN;
        return std::isfinite(v) ? out.integer(int64_t(v)) : out.null();
    };
    out.put(o, "points", whole("points"));
    out.put(o, "lives", whole("lives"));
    out.put(o, "life_bonus", whole("life_bonus"));
    out.put(o, "followers", whole("followers"));
    // The score as the game counts it at the level end, and its two parts: what the box holds and the small balls
    // still in flight (docs/cli.md).
    out.put(o, "hs_headless", whole("hs_total"));
    out.put(o, "hs_collected", whole("hs"));
    out.put(o, "hs_pending", whole("hs_pending"));
    int64_t deaths = 0;
    for (int64_t e = 0; e < bts_trace_event_count(t); ++e) {
        bts_event_info ev{};
        check(bts_trace_event(t, e, &ev));
        deaths += ev.kind == BTS_EV_DEATH && !ev.stale;
    }
    out.put(o, "deaths", deaths);
    out.put(o, "trace_hash", ti.state == BTS_TRACE_COMPLETE ? out.str(hex64(ti.trace_hash)) : out.null());
    out.put(o, "determinism_errors", ti.determinism_errors);
    out.put_opt(o, "first_mismatch", ti.first_mismatch);
    out.put(o, "error", ti.error);
    if (wall_s >= 0) out.put(o, "wall_s", wall_s);
    if (snapshots_asked(ctx)) {
        out.put(o, "run_start", run_start_json(ctx, out, id));
        out.put(o, "snapshots", snapshots_json(ctx, out, id));
    }
    yyjson_mut_val* list = out.arr();
    for (const Note& n : notes) {
        if (n.record != id && n.record != 0) continue;
        yyjson_mut_val* x = out.obj();
        out.put(x, "kind", n.kind);
        out.put_opt(x, "frame", n.frame);
        out.put(x, "text", n.text);
        out.push(list, x);
    }
    out.put(o, "notices", list);
    return o;
}

// A run that did not complete fails the command; its summary goes out with the error.
void require_complete(Context& ctx, bts_record_id id, yyjson_mut_val* summary_val) {
    bts_trace_info ti = trace_info(trace_of(ctx, id));
    if (ti.state == BTS_TRACE_COMPLETE) return;
    std::string name = record_info(ctx, id).name;
    std::string why = *ti.error ? ti.error : std::string("the run ended in state ") + state_name(ti.state);
    const char* code = bts_status_name(ti.state == BTS_TRACE_CANCELLED ? BTS_E_CANCELLED : BTS_E_ENGINE);
    if (ti.state != BTS_TRACE_CANCELLED) why += setup_hint(ctx, backend_of(ctx));
    throw Error{code, name + ": " + why, kExitFailed, summary_val};
}

// Simulates one record and returns its trace; fails if the run did not complete.
bts_trace* simulated(Context& ctx, Out& out, bts_record_id id) {
    std::vector<Note> notes;
    double wall = run_records(ctx, {id}, notes);
    require_complete(ctx, id, summary(ctx, out, id, notes, wall));
    return trace_of(ctx, id);
}

// ---------------------------------------------------------------------------------------------------------------------
// Commands on records

yyjson_mut_val* cmd_info(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("info takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    bts_record_info ri = record_info(ctx, id);
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", ri.name);
    out.put(o, "tas", ri.tas_path);
    out.put(o, "level", ri.level);
    out.put(o, "frames", ri.frames);
    out.put(o, "game_time_ms", ri.game_time_ms);

    const bts_rate_run* runs = nullptr;
    int64_t run_count = 0;
    check(bts_record_rate_runs(ctx.project, id, &runs, &run_count));
    struct Rate {
        float delta;
        int64_t frames = 0, runs = 0;
    };
    std::vector<Rate> rates;  // in order of first appearance
    for (int64_t i = 0; i < run_count; ++i) {
        auto it = std::find_if(rates.begin(), rates.end(), [&](const Rate& r) { return r.delta == runs[i].delta_ms; });
        if (it == rates.end()) it = rates.insert(rates.end(), Rate{runs[i].delta_ms});
        it->frames += runs[i].count;
        it->runs += 1;
    }
    yyjson_mut_val* rl = out.arr();
    for (const Rate& r : rates) {
        yyjson_mut_val* x = out.obj();
        out.put(x, "rate", std::round(1000.0 / r.delta * 1000) / 1000);
        out.put(x, "delta_ms", double(r.delta));
        out.put(x, "frames", r.frames);
        out.put(x, "runs", r.runs);
        out.push(rl, x);
    }
    out.put(o, "rates", rl);
    out.put(o, "rate_changes", std::max<int64_t>(run_count - 1, 0));

    yyjson_mut_val* kl = out.arr();
    for (int k = 0; k < 9; ++k) {
        const bts_clip* clips = nullptr;
        int64_t n = 0;
        check(bts_record_clips(ctx.project, id, k, &clips, &n));
        int64_t held = 0;
        for (int64_t c = 0; c < n; ++c) held += clips[c].count;
        yyjson_mut_val* x = out.obj();
        out.put(x, "key", kKeyNames[k]);
        out.put(x, "frames", held);
        out.put(x, "clips", n);
        out.put_opt(x, "first", n ? clips[0].first : -1);
        out.push(kl, x);
    }
    out.put(o, "keys", kl);
    out.put(o, "unknown_keys", ri.unknown_keys);
    return o;
}

yyjson_mut_val* cmd_sim(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("sim takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    std::vector<Note> notes;
    double wall = run_records(ctx, {id}, notes);
    yyjson_mut_val* s = summary(ctx, out, id, notes, wall);
    require_complete(ctx, id, s);
    return s;
}

// Channel names: a channel, or a prefix naming a group ("pos" = pos.x, pos.y, pos.z; "contact0" = every contact0.*).
std::vector<std::string> expand_fields(const std::string& spec) {
    std::vector<std::string> all;
    for (int32_t i = 0; i < bts_channel_count(); ++i) {
        bts_channel_info c{};
        check(bts_channel_at(i, &c));
        all.emplace_back(c.name);
    }
    std::vector<std::string> out;
    for (const std::string& f : split(spec, ',')) {
        if (f.empty()) continue;
        if (contains(all, f)) {
            out.push_back(f);
            continue;
        }
        size_t before = out.size();
        for (const auto& c : all)
            if (c.rfind(f + ".", 0) == 0) out.push_back(c);
        if (out.size() == before) usage("unknown field " + f + " (btstudio channels lists them)");
    }
    if (out.empty()) usage("--fields is empty");
    return out;
}

yyjson_mut_val* cmd_trace(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("trace takes one record");
    if (!a.has("--fields") && !a.has("--raw")) usage("--fields or --raw is required (btstudio channels lists the fields)");
    std::vector<std::string> fields = a.has("--fields") ? expand_fields(*a.get("--fields")) : std::vector<std::string>{};
    int64_t from = a.get_int("--from", 0), every = a.get_int("--every", 1);
    if (from < 0) usage("--from is at least 0");
    if (a.has("--to") && a.get_int("--to", 0) < from) usage("--to is below --from");
    if (every < 1) usage("--every is at least 1");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    bts_trace* t = simulated(ctx, out, id);
    int64_t frames = bts_trace_frames_ready(t);
    int64_t to = a.get_int("--to", frames);
    if (from > frames || to > frames) fail("BTS_E_RANGE", "the trace has frames 0.." + std::to_string(frames));
    std::vector<std::vector<double>> cols(fields.size(), std::vector<double>(size_t(to - from)));
    for (size_t c = 0; c < fields.size() && to > from; ++c)
        check(bts_trace_channel(t, fields[c].c_str(), from, to - from, cols[c].data()));

    yyjson_mut_val* o = out.obj();
    out.put(o, "record", record_info(ctx, id).name);
    yyjson_mut_val* fl = out.arr();
    out.push(fl, out.str("frame"));
    for (const auto& f : fields) out.push(fl, out.str(f));
    out.put(o, "fields", fl);
    out.put(o, "from", from);
    out.put(o, "to", to);
    out.put(o, "every", every);
    int64_t rows = 0;
    if (const std::string* raw = a.get("--raw")) {
        // The whole records as the engine wrote them (bts_proto.h), so a run can be compared byte for byte.
        std::ofstream f(to_path(*raw), std::ios::binary);
        if (!f) fail("BTS_E_IO", "cannot write " + *raw);
        bts_trace_record r;
        for (int64_t i = from; i < to; i += every, ++rows) {
            check(bts_trace_frame(t, i, &r));
            f.write(reinterpret_cast<const char*>(&r), sizeof r);
        }
        if (!f.flush()) fail("BTS_E_IO", "cannot write " + *raw);
        out.put(o, "raw", absolute(*raw));
    } else if (const std::string* csv = a.get("--csv")) {
        std::ofstream f(to_path(*csv), std::ios::binary);
        if (!f) fail("BTS_E_IO", "cannot write " + *csv);
        f << "frame";
        for (const auto& name : fields) f << ',' << name;
        f << '\n';
        for (int64_t i = from; i < to; i += every, ++rows) {
            f << i;
            for (const auto& col : cols) f << ',' << number(col[size_t(i - from)]);
            f << '\n';
        }
        if (!f.flush()) fail("BTS_E_IO", "cannot write " + *csv);
        out.put(o, "csv", absolute(*csv));
    } else {
        yyjson_mut_val* rl = out.arr();
        for (int64_t i = from; i < to; i += every, ++rows) {
            yyjson_mut_val* row = out.arr();
            out.push(row, out.integer(i));
            for (const auto& col : cols) out.push(row, out.num(col[size_t(i - from)]));
            out.push(rl, row);
        }
        out.put(o, "rows", rl);
    }
    out.put(o, "row_count", rows);
    return o;
}

yyjson_mut_val* event_json(Out& out, const bts_event_info& ev) {
    yyjson_mut_val* x = out.obj();
    out.put(x, "frame", ev.frame);
    out.put(x, "n", ev.frame + 1);
    out.put(x, "kind", event_name(ev.kind));
    out.put(x, "a", ev.a);
    out.put(x, "b", ev.b);
    out.put(x, "text", ev.text);
    return x;
}

yyjson_mut_val* cmd_events(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("events takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    bts_trace* t = simulated(ctx, out, id);
    yyjson_mut_val* list = out.arr();
    for (int64_t e = 0; e < bts_trace_event_count(t); ++e) {
        bts_event_info ev{};
        check(bts_trace_event(t, e, &ev));
        if (!ev.stale) out.push(list, event_json(out, ev));
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", record_info(ctx, id).name);
    out.put(o, "events", list);
    return o;
}

// "A:B" = frames A..B-1; A defaults to 0 and B to the end.
std::pair<int64_t, int64_t> parse_range(const std::string& s, int64_t frames) {
    auto parts = split(s, ':');
    if (parts.size() != 2) usage("a range is A:B (frames A to B-1), not " + s);
    int64_t first = parts[0].empty() ? 0 : parse_int(parts[0], "range start");
    int64_t end = parts[1].empty() ? frames : parse_int(parts[1], "range end");
    if (end < first) usage("range " + s + " ends before it starts");
    return {first, end - first};
}

yyjson_mut_val* cmd_edit(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("edit takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    bts_project* p = ctx.project;
    bts_record_info before = record_info(ctx, id);
    std::string tas_path = before.tas_path;
    const std::string* target = a.get("-o");
    if (!ctx.repl && !target) target = &tas_path;  // one-shot: rewrite the input, as the design's CLI says
    int32_t mode = a.has("--keep-time") ? BTS_RATE_KEEP_GAME_TIME : BTS_RATE_KEEP_FRAMES;

    yyjson_mut_val* ops = out.arr();
    check(bts_edit_begin(p, "edit"));
    try {
        for (const auto& [name, v] : a.opts) {
            int64_t frames = record_info(ctx, id).frames;
            yyjson_mut_val* x = out.obj();
            if (name == "--set-keys") {
                auto [first, count] = parse_range(v[0], frames);
                uint32_t mask = 0, value = 0;
                yyjson_mut_val* keys = out.obj();
                for (const std::string& item : split(v[1], ',')) {
                    auto kv = split(item, '=');
                    auto k = std::find(std::begin(kKeyNames), std::end(kKeyNames), kv[0]);
                    if (kv.size() != 2 || k == std::end(kKeyNames) || (kv[1] != "0" && kv[1] != "1"))
                        usage("--set-keys takes key=0|1 pairs (up, down, left, right, shift, space, q, esc, enter)");
                    uint32_t bit = 1u << (k - std::begin(kKeyNames));
                    mask |= bit;
                    if (kv[1] == "1") value |= bit;
                    out.put(keys, kv[0], kv[1] == "1" ? int32_t(1) : int32_t(0));
                }
                check(bts_edit_set_keys(p, id, first, count, mask, value));
                out.put(x, "op", "set_keys");
                out.put(x, "first", first);
                out.put(x, "count", count);
                out.put(x, "keys", keys);
            } else if (name == "--insert") {
                auto parts = split(v[0], ':');
                if (parts.size() != 2) usage("--insert takes AT:COUNT");
                int64_t at = parse_int(parts[0], "--insert"), count = parse_int(parts[1], "--insert");
                check(bts_edit_insert_frames(p, id, at, count, nullptr));
                out.put(x, "op", "insert");
                out.put(x, "at", at);
                out.put(x, "count", count);
            } else if (name == "--delete") {
                auto [first, count] = parse_range(v[0], frames);
                check(bts_edit_delete_frames(p, id, first, count));
                out.put(x, "op", "delete");
                out.put(x, "first", first);
                out.put(x, "count", count);
            } else if (name == "--rate") {
                auto [first, count] = parse_range(v[0], frames);
                double rate = parse_double(v[1], "--rate");
                bts_rate_report r{};
                check(bts_edit_set_rate(p, id, first, count, rate, mode, &r));
                out.put(x, "op", "rate");
                out.put(x, "first", first);
                out.put(x, "count", count);
                out.put(x, "rate", rate);
                out.put(x, "mode", mode == BTS_RATE_KEEP_GAME_TIME ? "keep_time" : "keep_frames");
                out.put(x, "old_frames", r.old_frames);
                out.put(x, "new_frames", r.new_frames);
                out.put(x, "old_time_ms", r.old_time_ms);
                out.put(x, "new_time_ms", r.new_time_ms);
                out.put(x, "edges", r.edges);
                out.put(x, "edges_moved", r.edges_moved);
                out.put(x, "edges_lost", r.edges_lost);
                out.put(x, "max_shift_ms", r.max_shift_ms);
            } else {
                continue;
            }
            out.push(ops, x);
        }
    } catch (...) {
        bts_edit_abort(p);  // one command is one undo step, all or nothing
        throw;
    }
    check(bts_edit_end(p));
    if (yyjson_mut_arr_size(ops) == 0 && !a.has("-o")) usage("nothing to do: give --set-keys, --insert, --delete or --rate");
    if (target) check(bts_record_export_tas(p, id, target->c_str()));

    bts_record_info after = record_info(ctx, id);
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", after.name);
    out.put(o, "ops", ops);
    out.put(o, "frames_before", before.frames);
    out.put(o, "frames_after", after.frames);
    out.put(o, "game_time_ms_before", before.game_time_ms);
    out.put(o, "game_time_ms_after", after.game_time_ms);
    out.put(o, "written", target ? out.str(absolute(*target)) : out.null());
    int32_t undo = 0;
    check(bts_edit_history(p, &undo, nullptr, nullptr, nullptr));
    out.put(o, "undo_steps", undo);
    return o;
}

yyjson_mut_val* cmd_compare(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() != 2) usage("compare takes two records: the reference, then the other");
    bts_record_id ref = resolve(ctx, a, &a.pos[0]);
    bts_record_id other = resolve(ctx, a, &a.pos[1]);
    if (ref == other) usage("compare needs two different records");
    std::vector<Note> notes;
    double wall = run_records(ctx, {ref, other}, notes);
    yyjson_mut_val* o = out.obj();
    yyjson_mut_val* sref = summary(ctx, out, ref, notes, wall);
    yyjson_mut_val* sother = summary(ctx, out, other, notes, wall);
    out.put(o, "reference", sref);
    out.put(o, "other", sother);
    require_complete(ctx, ref, o);
    require_complete(ctx, other, o);
    bts_trace* tr = trace_of(ctx, ref);
    bts_trace* to = trace_of(ctx, other);
    bts_trace_info ir = trace_info(tr), io = trace_info(to);
    // SR is a finish time: a run that did not finish has a timer value but no SR to compare.
    bool both = ir.finish_frame >= 0 && io.finish_frame >= 0;
    out.put(o, "sr_delta_ms", both ? out.num(io.sr_ms - ir.sr_ms) : out.null());
    out.put(o, "finish_delta_frames", both ? out.integer(io.finish_frame - ir.finish_frame) : out.null());

    // The reference's markers are split points.
    const bts_marker* markers = nullptr;
    int32_t marker_count = 0;
    check(bts_marker_list(ctx.project, ref, &markers, &marker_count));
    std::vector<int64_t> mframes;
    std::vector<std::string> mnames;
    for (int32_t i = 0; i < marker_count; ++i) mframes.push_back(markers[i].frame), mnames.emplace_back(markers[i].name);
    std::vector<const char*> mname_ptrs;
    for (const auto& n : mnames) mname_ptrs.push_back(n.c_str());
    bts_compare_options opt{};
    opt.struct_size = sizeof opt;
    opt.marker_frames = mframes.data();
    opt.marker_names = mname_ptrs.data();
    opt.marker_count = marker_count;
    bts_comparison* raw = nullptr;
    check(bts_compare(tr, to, &opt, &raw));
    std::unique_ptr<bts_comparison, void (*)(bts_comparison*)> cmp(raw, bts_comparison_free);

    bts_compare_curve c{};
    check(bts_comparison_curve(cmp.get(), &c));
    int64_t diverged = 0;
    double dt_final = NAN, dt_min = NAN, dt_max = NAN, lat_max = NAN, gap_max = NAN;
    for (int64_t i = 0; i < c.count; ++i) {
        diverged += c.diverged[i] != 0;
        if (std::isfinite(c.dt_ms[i])) {
            dt_final = c.dt_ms[i];
            dt_min = std::isnan(dt_min) ? c.dt_ms[i] : std::min(dt_min, c.dt_ms[i]);
            dt_max = std::isnan(dt_max) ? c.dt_ms[i] : std::max(dt_max, c.dt_ms[i]);
        }
        if (std::isfinite(c.lateral[i]))
            lat_max = std::isnan(lat_max) ? std::abs(c.lateral[i]) : std::max(lat_max, std::abs(c.lateral[i]));
        if (std::isfinite(c.gap[i])) gap_max = std::isnan(gap_max) ? c.gap[i] : std::max(gap_max, c.gap[i]);
    }
    yyjson_mut_val* cv = out.obj();
    out.put(cv, "samples", c.count);
    out.put(cv, "diverged_frames", diverged);
    out.put(cv, "dt_final_ms", dt_final);
    out.put(cv, "dt_min_ms", dt_min);
    out.put(cv, "dt_max_ms", dt_max);
    out.put(cv, "lateral_max", lat_max);
    out.put(cv, "gap_max", gap_max);
    out.put(o, "curve", cv);

    if (a.has("--splits")) {
        const bts_split* splits = nullptr;
        int32_t n = 0;
        check(bts_comparison_splits(cmp.get(), &splits, &n));
        yyjson_mut_val* sl = out.arr();
        static const char* const kinds[] = {"", "sector", "marker", "finish"};
        for (int32_t i = 0; i < n; ++i) {
            const bts_split& s = splits[i];
            yyjson_mut_val* x = out.obj();
            out.put(x, "kind", s.kind >= 1 && s.kind <= 3 ? kinds[s.kind] : "unknown");
            out.put(x, "sector", s.sector);
            out.put(x, "name", s.name);
            out.put_opt(x, "frame_ref", s.frame_ref);
            out.put_opt(x, "frame_other", s.frame_other);
            out.put(x, "time_ref_ms", s.time_ref_ms);
            out.put(x, "time_other_ms", s.time_other_ms);
            out.put(x, "delta_ms", s.delta_ms);
            out.put(x, "gain_ms", s.gain_ms);
            out.push(sl, x);
        }
        out.put(o, "splits", sl);
    }
    if (const std::string* path = a.get("--delta-curve")) {
        std::ofstream f(to_path(*path), std::ios::binary);
        if (!f) fail("BTS_E_IO", "cannot write " + *path);
        f << "frame,s,time_ms,dt_ms,lateral,speed_diff,gap,diverged\n";
        for (int64_t i = 0; i < c.count; ++i)
            f << c.frame[i] << ',' << number(c.s[i]) << ',' << number(c.time[i]) << ',' << number(c.dt_ms[i]) << ','
              << number(c.lateral[i]) << ',' << number(c.speed_diff[i]) << ',' << number(c.gap[i]) << ','
              << int(c.diverged[i]) << '\n';
        if (!f.flush()) fail("BTS_E_IO", "cannot write " + *path);
        out.put(o, "delta_curve", absolute(*path));
    }
    return o;
}

yyjson_mut_val* cmd_map(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("map takes one record");
    if (!a.has("--png")) usage("--png OUT is required");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    bts_trace* t = simulated(ctx, out, id);
    int32_t level = record_info(ctx, id).level;
    // The level blob comes from the first run of the level; it may still be on its way after the run ended.
    const bts_level* lv = nullptr;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
        bts_status s = bts_level_get(ctx.session, level, &lv);
        if (s == BTS_OK) break;
        if (s != BTS_E_NOT_READY || std::chrono::steady_clock::now() > deadline) check(s);
        std::vector<Note> ignored;
        bts_session_wait(ctx.session, 100);
        drain(ctx, ignored);
    }
    bts_map_route route{};
    route.trace = t;
    route.count = -1;
    const std::string* colour = a.get("--colour");
    route.channel = colour ? colour->c_str() : nullptr;
    route.colour = 0xE0A030;
    bts_map_options opt{};
    opt.struct_size = sizeof opt;
    opt.width_px = int32_t(a.get_int("--width", 0));
    const std::string& png = *a.get("--png");
    check(bts_map_render_png(lv, &route, 1, &opt, png.c_str()));
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", record_info(ctx, id).name);
    out.put(o, "level", level);
    out.put(o, "png", absolute(png));
    out.put(o, "colour", colour ? out.str(*colour) : out.null());
    out.put(o, "frames", bts_trace_frames_ready(t));
    return o;
}

yyjson_mut_val* cmd_not_available(const std::string& text) { throw Error{"not_available", text, kExitNotAvailable}; }
yyjson_mut_val* cmd_render(Context&, const Args&, Out&) {
    return cmd_not_available("btstudio render does not draw frames. To save a frame's picture from the original game, "
                             "use 'btstudio retail play <file.tas> --level N --at FRAME --pictures DIR'.");
}

yyjson_mut_val* cmd_channels(Context&, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("channels takes no arguments");
    yyjson_mut_val* list = out.arr();
    for (int32_t i = 0; i < bts_channel_count(); ++i) {
        bts_channel_info c{};
        check(bts_channel_at(i, &c));
        yyjson_mut_val* x = out.obj();
        out.put(x, "name", c.name);
        out.put(x, "unit", c.unit);
        out.put(x, "derived", c.derived != 0);
        out.put(x, "description", c.description);
        out.push(list, x);
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "channels", list);
    return o;
}

yyjson_mut_val* cmd_quirks(Context&, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("quirks takes no arguments");
    yyjson_mut_val* list = out.arr();
    for (int32_t i = 0; i < bts_quirk_count(); ++i) {
        bts_quirk_info q{};
        check(bts_quirk_at(i, &q));
        yyjson_mut_val* x = out.obj();
        out.put(x, "id", q.id);
        out.put(x, "name", q.name);
        out.put(x, "kind", q.kind == BTS_QUIRK_SWITCH ? "switch" : "count");
        out.put(x, "default", q.default_value);
        out.put(x, "min", q.min_value);
        out.put(x, "max", q.max_value);
        out.put(x, "locked", q.locked != 0);
        yyjson_mut_val* backends = out.arr();
        if (q.backends & (1u << BTS_BACKEND_X87SOFT)) out.push(backends, out.str("x87soft"));
        if (q.backends & (1u << BTS_BACKEND_PHYS2002)) out.push(backends, out.str("phys2002"));
        out.put(x, "backends", backends);
        out.put(x, "locked_reason", q.locked_reason);
        out.put(x, "description", q.description);
        out.put(x, "basis", q.basis);
        out.push(list, x);
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "quirks", list);
    return o;
}

// ---------------------------------------------------------------------------------------------------------------------
// Setup: engines, game folders, probes

const char* source_name(int32_t source) {
    switch (source) {
        case BTS_ENGINE_SOURCE_OPTION: return "option";
        case BTS_ENGINE_SOURCE_SETTING: return "setting";
        case BTS_ENGINE_SOURCE_BUNDLED: return "bundled";
        default: return "none";
    }
}

yyjson_mut_val* engine_json(Out& out, int32_t kind, const std::string& explicit_path) {
    bts_engine_info e{};
    e.struct_size = sizeof e;
    check(bts_engine_resolve(kind, explicit_path.empty() ? nullptr : explicit_path.c_str(), &e));
    yyjson_mut_val* o = out.obj();
    out.put(o, "path", e.path);
    out.put(o, "source", source_name(e.source));
    out.put(o, "exists", e.exists != 0);
    out.put(o, "build_id", e.build_id);
    out.put(o, "setting", e.setting);
    out.put(o, "bundled_path", e.bundled_path);
    return o;
}

// Probes one engine kind and returns the result (state "ok" is the only pass). A probe still running after timeout_s
// (--timeout; 0 = only the core's load timeout) is cancelled and waited for until it has ended (bts_probe_close).
yyjson_mut_val* probe_json(Out& out, int32_t kind, const std::string& engine, const std::string& game_root, int level,
                           double timeout_s, bool* ok) {
    bts_probe_options po{};
    po.struct_size = sizeof po;
    po.kind = kind;
    po.engine_path = engine.empty() ? nullptr : engine.c_str();
    po.game_root = game_root.empty() ? nullptr : game_root.c_str();
    po.level = level;
    bts_probe* probe = nullptr;
    check(bts_probe_start(&po, &probe));
    const auto start = std::chrono::steady_clock::now();
    bool timed_out = false;
    while (bts_probe_wait(probe, 100) == BTS_E_TIMEOUT) {
        std::chrono::duration<double> spent = std::chrono::steady_clock::now() - start;
        if (!timed_out && timeout_s > 0 && spent.count() > timeout_s) {
            bts_probe_cancel(probe);
            timed_out = true;
        }
    }
    bts_probe_result r{};
    r.struct_size = sizeof r;
    bts_status st = bts_probe_poll(probe, &r);
    static const char* const states[] = {"running", "ok", "failed", "cancelled"};
    yyjson_mut_val* o = out.obj();
    if (st == BTS_OK) {
        out.put(o, "state", states[std::clamp(r.state, 0, 3)]);
        out.put(o, "level", r.level);
        out.put(o, "engine_build", r.engine_build);
        out.put(o, "proto_version", r.proto_version);
        if (kind == BTS_ENGINE_KIND_PHYS2002) out.put(o, "physics_sha256", r.physics_sha256);
        out.put(o, "load_ms", r.load_ms < 0 ? out.null() : out.num(std::round(r.load_ms)));
        out.put(o, "total_ms", std::round(r.total_ms));
        if (r.state != BTS_PROBE_OK) {
            out.put(o, "error", timed_out && r.state == BTS_PROBE_CANCELLED
                                    ? "the probe did not end within --timeout " + number(timeout_s) + " s; cancelled"
                                    : std::string(r.error));
            out.put(o, "log_tail", r.log_tail);
        }
    }
    *ok = st == BTS_OK && r.state == BTS_PROBE_OK;
    bts_probe_close(probe);
    check(st);
    return o;
}

// ---------------------------------------------------------------------------------------------------------------------
// Retail: a record played in the original game, Player.exe of a game copy with the mod BTStudioIO (docs/retail.md)

const char* item_state_name(int32_t s) {
    static const char* const names[] = {"ok", "missing", "wrong_hash", "bad"};
    return names[std::clamp(s, 0, 3)];
}

yyjson_mut_val* items_json(Out& out, const bts_game_item* items, int32_t count) {
    yyjson_mut_val* list = out.arr();
    for (int32_t i = 0; i < count; ++i) {
        yyjson_mut_val* x = out.obj();
        out.put(x, "id", items[i].id);
        out.put(x, "path", items[i].path);
        out.put(x, "required", items[i].required != 0);
        out.put(x, "state", item_state_name(items[i].state));
        out.put(x, "detail", items[i].detail);
        out.push(list, x);
    }
    return list;
}

yyjson_mut_val* strings_json(Out& out, const std::vector<std::string>& items) {
    yyjson_mut_val* list = out.arr();
    for (const std::string& s : items)
        if (!s.empty()) out.push(list, out.str(s));
    return list;
}
// "a\nb\n" as ["a", "b"].
yyjson_mut_val* lines_json(Out& out, const std::string& text) { return strings_json(out, split(text, '\n')); }

std::string join(const std::vector<std::string>& parts, const char* sep) {
    std::string s;
    for (const auto& p : parts) s += (s.empty() ? "" : sep) + p;
    return s;
}

// The game copy: --copy, else the setting retail.copy, absolute; "" when neither is there. The core always gets the
// path, so a message can name it.
std::string copy_or_empty(const Args& a) {
    if (const std::string* c = a.get("--copy")) return absolute(*c);
    const char* v = nullptr;
    if (bts_settings_get("retail.copy", &v) == BTS_OK && v && *v) return absolute(v);
    return "";
}
std::string copy_of(const Args& a) {
    std::string copy = copy_or_empty(a);
    if (copy.empty()) fail("BTS_E_NOT_FOUND", "no game copy: give --copy DIR, or set one with btstudio settings retail.copy DIR");
    return copy;
}
const char* mod_of(const Args& a) {
    const std::string* m = a.get("--mod");
    return m ? m->c_str() : nullptr;
}

// The copy check: its JSON, and a line "path: what" per item that is not OK. A run is refused for a required item
// that is missing or not usable as it is (full screen, Overclock, another BML+ release, another build of the mod, a mod
// that also drives the game). A required file with another hash is only a warning for a run: the game plays with the
// copy's own files, physics_RT.dll is checked again when the game starts, and --verify shows what the files change.
struct CopyCheck {
    struct Item {
        std::string id, line;
        bool required;
        int32_t state;
    };
    yyjson_mut_val* json = nullptr;
    bts_retail_copy_info info{};
    std::vector<Item> not_ok;
    std::vector<std::string> blocking, required_not_ok;
    // What a run of a level is told: the required files with another hash, the warnings (picture shape, SkipOpening)
    // and the level's own file when it is not right.
    std::vector<std::string> warnings(int32_t level) const {
        char own[16];
        std::snprintf(own, sizeof own, "level_%02d", level);
        std::vector<std::string> out;
        for (const Item& it : not_ok)
            if ((it.required && it.state == BTS_GAME_ITEM_WRONG_HASH) || (!it.required && it.state == BTS_GAME_ITEM_BAD) ||
                it.id == own)
                out.push_back(it.line);
        return out;
    }
};
CopyCheck copy_check(Out& out, const std::string& copy, const char* mod) {
    CopyCheck c;
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    c.info.struct_size = sizeof c.info;
    check(bts_retail_copy_check(copy.c_str(), mod, &items, &count, &c.info));
    const bts_retail_copy_info& i = c.info;
    yyjson_mut_val* o = c.json = out.obj();
    out.put(o, "copy", copy);
    out.put(o, "ok", i.ok != 0);
    out.put(o, "player_version", i.player_version);
    out.put(o, "bml_version", i.bml_version);
    out.put(o, "bml_supported", i.bml_supported != 0);
    static const char* const mod_states[] = {"missing", "installed", "other_build"};
    out.put(o, "mod_state", mod_states[std::clamp(i.mod_state, 0, 2)]);
    out.put(o, "mod_build", *i.mod_build ? out.str(i.mod_build) : out.null());
    out.put(o, "other_mods", lines_json(out, i.other_mods));
    out.put(o, "conflicts", lines_json(out, i.conflicts));
    out.put_opt(o, "width", i.width);
    out.put_opt(o, "height", i.height);
    out.put_opt(o, "fullscreen", i.fullscreen);
    out.put_opt(o, "skip_opening", i.skip_opening);
    out.put_opt(o, "running_pid", i.running_pid > 0 ? i.running_pid : -1);
    out.put(o, "items", items_json(out, items, count));
    for (int32_t k = 0; k < count; ++k) {
        const bts_game_item& it = items[k];
        if (it.state == BTS_GAME_ITEM_OK) continue;
        std::string line = std::string(it.path) + ": " + (*it.detail ? it.detail : item_state_name(it.state));
        c.not_ok.push_back({it.id, line, it.required != 0, it.state});
        if (it.required) c.required_not_ok.push_back(line);
        if (it.required && it.state != BTS_GAME_ITEM_WRONG_HASH) c.blocking.push_back(line);
    }
    return c;
}

using RetailHandle = std::unique_ptr<bts_retail, void (*)(bts_retail*)>;  // closed on every way out: no game is left

RetailHandle open_retail(const std::string& copy, const char* mod, int32_t run_delay_ms, uint32_t flags,
                         int32_t width = 0, int32_t height = 0) {
    bts_retail_options o{};
    o.struct_size = sizeof o;
    o.copy = copy.c_str();
    o.mod_path = mod;
    o.run_delay_ms = run_delay_ms;
    o.flags = flags;
    o.width = width, o.height = height;
    bts_retail* h = nullptr;
    check(bts_retail_open(&o, &h));
    return RetailHandle(h, bts_retail_close);
}

double seconds_since(std::chrono::steady_clock::time_point t) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

// Starts the game of a copy to its main menu and asks it to exit (check --probe): a one-frame record whose run is
// held back, so the level never starts. Result as the engines' probes: state ok, failed or cancelled.
yyjson_mut_val* retail_probe_json(Out& out, const std::string& copy, const char* mod, int level, double timeout_s, bool* ok) {
    *ok = false;
    bts_project* raw = nullptr;
    check(bts_project_new(&raw));
    std::unique_ptr<bts_project, void (*)(bts_project*)> p(raw, bts_project_close);
    bts_record_id id = 0;
    check(bts_record_create(p.get(), "probe", level, 1, 264, &id));
    const auto start = std::chrono::steady_clock::now();
    RetailHandle h = open_retail(copy, mod, 600000, 0);
    yyjson_mut_val* o = out.obj();
    bts_retail_status st{};
    st.last_launch_ms = -1;
    std::string state = "failed", error;
    if (bts_retail_set_target(h.get(), p.get(), id, 0, BTS_RETAIL_TO_END) != BTS_OK) {
        error = bts_last_error();
    } else {
        for (;;) {
            bts_retail_wait(h.get(), 50);
            st.struct_size = sizeof st;
            check(bts_retail_poll(h.get(), nullptr, &st));
            if (st.state == BTS_RETAIL_MENU) {
                state = "ok";
                break;
            }
            if (st.state == BTS_RETAIL_FAILED || st.state == BTS_RETAIL_ENDED) {
                error = st.message;
                break;
            }
            if (timeout_s > 0 && seconds_since(start) > timeout_s) {
                state = "cancelled";
                error = "the game did not reach its main menu within --timeout " + number(timeout_s) + " s; it was stopped";
                break;
            }
        }
    }
    out.put(o, "state", state);
    out.put(o, "level", level);
    out.put(o, "engine_build", st.engine_build ? st.engine_build : "");
    out.put(o, "load_ms", st.last_launch_ms < 0 ? out.null() : out.num(std::round(st.last_launch_ms)));
    h.reset();  // the game is asked to exit, then ended by its handle
    out.put(o, "total_ms", std::round(seconds_since(start) * 1000));
    if (state != "ok") out.put(o, "error", error);
    *ok = state == "ok";
    return o;
}

// check's retail entry: the mod and the game copy (--copy, else retail.copy); with --probe and a copy that can play,
// the game started to its main menu. Never part of check's exit status.
yyjson_mut_val* retail_check_entry(Context& ctx, const Args& a, Out& out, bool probe, int level) {
    const std::string copy = copy_or_empty(a);
    yyjson_mut_val* o = nullptr;
    bool usable = false;
    if (copy.empty()) {
        o = out.obj();
        out.put(o, "copy", out.null());
        yyjson_mut_val* problems = out.arr();
        out.push(problems, out.str("no game copy is set: set one with btstudio settings retail.copy DIR"));
        out.put(o, "problems", problems);
    } else {
        try {
            CopyCheck c = copy_check(out, copy, mod_of(a));
            o = c.json;
            usable = c.blocking.empty();
            if (!c.required_not_ok.empty()) out.put(o, "problems", strings_json(out, c.required_not_ok));
        } catch (const Error& e) {  // no such folder
            o = out.obj();
            out.put(o, "copy", copy);
            out.put(o, "copy_check_error", e.message);
        }
        if (probe && usable) {
            bool probed = false;
            yyjson_mut_val* p = nullptr;
            try {
                p = retail_probe_json(out, copy, mod_of(a), level, ctx.timeout_s, &probed);
            } catch (const Error& e) {  // the game could not be started at all (BTS_E_UNSUPPORTED off Windows)
                p = out.obj();
                out.put(p, "state", "failed");
                out.put(p, "error", e.message);
            }
            out.put(o, "probe", p);
            usable = probed;
        }
    }
    out.put(o, "mod", engine_json(out, BTS_ENGINE_KIND_RETAIL, a.get("--mod") ? *a.get("--mod") : ""));
    out.put(o, "usable", usable);
    return o;
}

yyjson_mut_val* retail_check(Context&, const Args& a, Out& out) {
    CopyCheck c = copy_check(out, copy_of(a), mod_of(a));
    out.put(c.json, "mod", engine_json(out, BTS_ENGINE_KIND_RETAIL, a.get("--mod") ? *a.get("--mod") : ""));
    if (!c.info.ok)
        throw Error{"not_ready", "the game copy is not ready: " + join(c.required_not_ok, "; "), kExitFailed, c.json};
    return c.json;
}

// Without --yes: the plan as the result, nothing changed, exit 1 with error code "confirm".
void confirm(const Args& a, Out& out, yyjson_mut_val* o, const char* what) {
    if (a.has("--yes")) return;
    out.put(o, "changed", false);
    throw Error{"confirm", std::string("nothing was changed: read the plan, then run the command again with --yes to ") +
                               what, kExitFailed, o};
}

yyjson_mut_val* retail_install(Context&, const Args& a, Out& out) {
    std::string copy = copy_of(a);
    const char* plan = nullptr;
    check(bts_retail_install_plan(copy.c_str(), mod_of(a), &plan));
    yyjson_mut_val* o = out.obj();
    out.put(o, "copy", copy);
    out.put(o, "plan", plan);
    confirm(a, out, o, "install the mod");
    // The same build byte for byte is already there: nothing to write.
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{};
    info.struct_size = sizeof info;
    check(bts_retail_copy_check(copy.c_str(), mod_of(a), &items, &count, &info));
    if (info.mod_state != 1) check(bts_retail_install(copy.c_str(), mod_of(a)));
    out.put(o, "changed", info.mod_state != 1);
    return o;
}

yyjson_mut_val* retail_uninstall(Context&, const Args& a, Out& out) {
    std::string copy = copy_of(a);
    const bts_game_item* items = nullptr;
    int32_t count = 0;
    bts_retail_copy_info info{};
    info.struct_size = sizeof info;
    check(bts_retail_copy_check(copy.c_str(), nullptr, &items, &count, &info));
    // The core has no plan call for this: the one file, as the copy check found it.
    const std::string file = from_path((to_path(copy) / "ModLoader" / "Mods" / "BTStudioIO.bmodp").make_preferred());
    std::string plan;
    if (info.mod_state == 0) {
        plan = "The mod BTStudioIO is not installed in the game copy " + copy + ": nothing to do.";
    } else {
        plan = "Remove the mod BTStudioIO" + (*info.mod_build ? " (build " + std::string(info.mod_build) + ")" : "") +
               " from the game copy " + copy + ":\n  delete " + file + "\nNothing else in the copy changes.";
        if (info.running_pid > 0)
            plan += "\nRefused now: the copy's Player.exe runs (process " + std::to_string(info.running_pid) +
                    "); close the game first.";
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "copy", copy);
    out.put(o, "plan", plan);
    confirm(a, out, o, "remove the mod");
    check(bts_retail_uninstall(copy.c_str()));
    out.put(o, "changed", info.mod_state != 0);
    return o;
}

// The trace's records as SimTool --tas-trace lines (n = frame + 1, the ball's CK name, its 12 matrix floats), the form
// of the reference trace.txt files; frames without a ball have no line.
void write_trace_text(const bts_trace* t, const std::string& path) {
    std::ofstream f(to_path(path), std::ios::binary);
    if (!f) fail("BTS_E_IO", "cannot write " + path);
    static const char* const names[] = {"?", "Ball_Wood", "Ball_Stone", "Ball_Paper"};
    bts_trace_record r;
    char buf[64];
    for (int64_t i = 0; i < bts_trace_frames_ready(t); ++i) {
        check(bts_trace_frame(t, i, &r));
        if (!(r.flags & BTS_TF_BALL)) continue;
        f << r.frame + 1 << ' ' << (r.ball_type <= 3 ? names[r.ball_type] : "?");
        for (float v : r.ball_matrix) {
            std::snprintf(buf, sizeof buf, " %.9g", double(v));
            f << buf;
        }
        f << '\n';
    }
    if (!f.flush()) fail("BTS_E_IO", "cannot write " + path);
}

void write_raw(const bts_trace* t, const std::string& path) {
    std::ofstream f(to_path(path), std::ios::binary);
    if (!f) fail("BTS_E_IO", "cannot write " + path);
    bts_trace_record r;
    for (int64_t i = 0; i < bts_trace_frames_ready(t); ++i) {
        check(bts_trace_frame(t, i, &r));
        f.write(reinterpret_cast<const char*>(&r), sizeof r);
    }
    if (!f.flush()) fail("BTS_E_IO", "cannot write " + path);
}

// The object `btstudio events` prints.
void write_events(Out& out, const bts_trace* t, const std::string& record, const std::string& path) {
    yyjson_mut_val* list = out.arr();
    for (int64_t e = 0; e < bts_trace_event_count(t); ++e) {
        bts_event_info ev{};
        check(bts_trace_event(t, e, &ev));
        if (!ev.stale) out.push(list, event_json(out, ev));
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", record);
    out.put(o, "events", list);
    size_t len = 0;
    char* text = yyjson_mut_val_write(o, 0, &len);
    std::ofstream f(to_path(path), std::ios::binary);
    if (f) f.write(text, std::streamsize(len)) << '\n';
    std::free(text);
    if (!f || !f.flush()) fail("BTS_E_IO", "cannot write " + path);
}

// -1 (none) as null.
yyjson_mut_val* sr_json(Out& out, double ms) { return ms >= 0 ? out.num(ms) : out.null(); }
yyjson_mut_val* opt_int(Out& out, int64_t v) { return v < 0 ? out.null() : out.integer(v); }
yyjson_mut_val* opt_seconds(Out& out, double ms) { return ms < 0 ? out.null() : out.num(ms / 1000); }

// The headless side of --verify runs on --backend, else phys2002 (the backend whose physics the game has). The
// context's backend string is put back afterwards; a REPL whose session runs on another backend gets a new session
// for the verify and again for its next command (its traces are lost, as with a --backend change).
struct BackendScope {
    Context& ctx;
    std::string saved;
    explicit BackendScope(Context& c) : ctx(c), saved(c.backend) {
        if (ctx.backend.empty()) ctx.backend = "phys2002";
    }
    ~BackendScope() { ctx.backend = saved; }
};

// A paced run (--at, --every or --draw-all; docs/cli.md "retail"): the game is driven as the Game View will
// drive it, a seek to each target in turn (an optional hold there), then to the record's last frame, where the run
// ends at LevelFinish or GameOver. Each target's picture is written as DIR/frame_<n>.png with --pictures. What the
// paced path adds to the result goes into its "paced" object.
struct Paced {
    std::vector<int64_t> targets;
    std::string pictures;  // the folder, "" for none
    int64_t pause_ms = 0;
    int32_t width = 0, height = 0;
    bool draw_all = false;
};

std::optional<Paced> paced_options(const Args& a, int64_t frames) {
    // The holds and the pictures are per target, and the size is that of the pictures drawn: each is refused where it
    // would be ignored, so a batch run never silently drops an option.
    const bool targets = a.has("--at") || a.has("--every");
    for (const char* option : {"--pictures", "--pause-ms"})
        if (a.has(option) && !targets) usage(std::string(option) + " needs --at or --every (the frames to stop at)");
    if (a.has("--size") && !targets && !a.has("--draw-all")) usage("--size needs --at, --every or --draw-all");
    if (!targets && !a.has("--draw-all")) return std::nullopt;
    Paced p;
    if (const std::string* at = a.get("--at"))
        for (const std::string& v : split(*at, ',')) {
            char* end = nullptr;
            long long f = std::strtoll(v.c_str(), &end, 10);
            if (v.empty() || *end || f < 0 || f >= frames) usage("--at takes frames 0.." + std::to_string(frames - 1));
            p.targets.push_back(f);
        }
    if (a.has("--every")) {
        int64_t n = a.get_int("--every", 0);
        if (n < 1) usage("--every takes a number of frames, at least 1");
        for (int64_t f = n; f < frames; f += n) p.targets.push_back(f);
    }
    p.pause_ms = a.get_int("--pause-ms", 0);
    if (p.pause_ms < 0 || p.pause_ms > 600000) usage("--pause-ms is 0..600000");
    if (const std::string* d = a.get("--pictures")) p.pictures = *d;
    p.draw_all = a.has("--draw-all");
    std::string size = a.get("--size") ? *a.get("--size") : std::string("960x720");
    if (std::sscanf(size.c_str(), "%dx%d", &p.width, &p.height) != 2 || p.width < 4 || p.height < 3)
        usage("--size takes WxH, 4:3 (default 960x720)");
    if (!a.has("--pictures") && !a.has("--draw-all") && !a.has("--size")) p.width = p.height = 0;  // no pictures
    return p;
}

void write_picture(const bts_retail_status& st, const std::string& path) {
    size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(st.rgba, st.width, st.height, 4, &len, 6, MZ_FALSE);
    if (!png) fail("BTS_E_IO", "PNG encoding failed");
    std::ofstream f(to_path(path), std::ios::binary);
    f.write(static_cast<const char*>(png), std::streamsize(len));
    mz_free(png);
    if (!f.flush()) fail("BTS_E_IO", "cannot write " + path);
}

// Seeks to each target, then plays to the end; returns the "paced" object. The handle's state is left at the end.
yyjson_mut_val* play_paced(Context& ctx, Out& out, bts_retail* h, bts_record_id id, int64_t frames, const Paced& p,
                           std::chrono::steady_clock::time_point start) {
    auto limit = [&] {
        if (ctx.timeout_s > 0 && seconds_since(start) > ctx.timeout_s)
            fail("BTS_E_TIMEOUT", "the game did not end the run within --timeout " + number(ctx.timeout_s) + " s; it was stopped");
    };
    bts_retail_status st{};
    auto poll = [&] {
        st.struct_size = sizeof st;
        check(bts_retail_poll(h, nullptr, &st));
    };
    if (!p.pictures.empty()) std::filesystem::create_directories(to_path(p.pictures));
    yyjson_mut_val* pics = out.arr();
    for (int64_t t : p.targets) {
        const auto asked = std::chrono::steady_clock::now();
        check(bts_retail_set_target(h, project(ctx), id, t, 0));
        for (bts_status w; (w = bts_retail_wait(h, 200)) != BTS_OK; limit())
            if (w != BTS_E_TIMEOUT) check(w);
        poll();
        if (st.state == BTS_RETAIL_FAILED) break;
        yyjson_mut_val* pic = out.obj();
        out.put(pic, "target", t);
        out.put(pic, "seconds", seconds_since(asked));
        out.put(pic, "launches", st.launches);
        // The game that reached this target: its start to the main menu, and its way here.
        out.put(pic, "launch_s", opt_seconds(out, st.last_launch_ms));
        out.put(pic, "fast_forward_fps", st.last_fast_forward_fps > 0 ? out.num(std::round(st.last_fast_forward_fps)) : out.null());
        if (st.rgba && (st.flags & BTS_VIEW_EXACT)) {
            out.put(pic, "frame", st.frame);
            out.put(pic, "old", (st.flags & BTS_VIEW_OLD) != 0);
            if (!p.pictures.empty()) {
                std::string file = (std::filesystem::path(to_path(p.pictures)) / ("frame_" + std::to_string(st.frame) + ".png")).string();
                write_picture(st, file);
                out.put(pic, "file", absolute(file));
            }
        }
        out.push(pics, pic);
        if (p.pause_ms > 0) {  // the game holds at the target meanwhile (polled, as a front end does)
            const auto hold = std::chrono::steady_clock::now();
            while (std::chrono::steady_clock::now() - hold < std::chrono::milliseconds(p.pause_ms)) {
                poll();
                if (st.state == BTS_RETAIL_FAILED) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }
        if (st.state == BTS_RETAIL_FAILED) break;
    }
    // Then the record's last frame: the run ends at LevelFinish or GameOver (its result is there; the handle would
    // start another game only to draw the last frame, 400 ms later, which this run does not ask for), or a record that
    // has neither stops at its last frame (2 s more for an SR tail's end).
    if (st.state != BTS_RETAIL_FAILED) {
        check(bts_retail_set_target(h, project(ctx), id, frames - 1, 0));
        std::optional<std::chrono::steady_clock::time_point> at_end;
        for (;; limit()) {
            poll();
            bts_retail_run_result res{};
            res.struct_size = sizeof res;
            if (st.state == BTS_RETAIL_FAILED || bts_retail_get_result(h, &res) == BTS_OK) break;
            if (st.state == BTS_RETAIL_PLAYING && st.engine_frame >= frames - 1 && !at_end) at_end = std::chrono::steady_clock::now();
            if (at_end && seconds_since(*at_end) > 2) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "targets", int64_t(p.targets.size()));
    out.put(o, "pause_ms", p.pause_ms);
    out.put(o, "picture_size", p.width ? out.str(std::to_string(p.width) + "x" + std::to_string(p.height)) : out.null());
    out.put(o, "draw_all", p.draw_all);
    out.put(o, "launches", st.launches);
    out.put(o, "last_fast_forward_fps", st.last_fast_forward_fps > 0 ? out.num(std::round(st.last_fast_forward_fps)) : out.null());
    out.put_opt(o, "prefix_difference", st.prefix_difference);
    out.put(o, "pictures", pics);
    return o;
}

yyjson_mut_val* retail_play(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() != 2) usage("retail play takes one record: retail play <file.tas> --level N");
    int64_t delay = a.get_int("--run-delay-ms", 0);
    if (delay < 0 || delay > 600000) usage("--run-delay-ms is 0..600000");
    bts_record_id id = resolve(ctx, a, &a.pos[1]);
    bts_record_info ri = record_info(ctx, id);
    if (ri.level < 1) usage("--level N (1..13) is required for " + std::string(ri.name));
    const std::optional<Paced> paced = paced_options(a, ri.frames);
    const std::string copy = copy_of(a);
    const char* mod = mod_of(a);

    // The copy check first: the game's own start does not look at Overclock, the BML+ release or the game files.
    CopyCheck c = copy_check(out, copy, mod);
    if (!c.blocking.empty())
        throw Error{"BTS_E_NOT_READY", "the game copy cannot play this record: " + join(c.blocking, "; ") +
                                           " (btstudio retail check lists the copy)", kExitFailed, c.json};

    const auto start = std::chrono::steady_clock::now();
    RetailHandle h = open_retail(copy, mod, int32_t(delay),
                                 (a.has("--visible") ? BTS_RETAIL_VISIBLE : 0u) | (a.has("--keep-focus") ? BTS_RETAIL_KEEP_FOCUS : 0u) |
                                     (paced && paced->draw_all ? BTS_RETAIL_DRAW_ALL : 0u),
                                 paced ? paced->width : 0, paced ? paced->height : 0);
    if (!paced) check(bts_retail_set_target(h.get(), project(ctx), id, 0, BTS_RETAIL_TO_END));

    // --verify: the same record headless while the game plays.
    std::optional<BackendScope> backend;
    std::vector<Note> notes;
    double headless_wall = -1;
    if (a.has("--verify")) {
        backend.emplace(ctx);
        headless_wall = run_records(ctx, {id}, notes);
    }
    yyjson_mut_val* paced_json = nullptr;
    if (paced) {
        paced_json = play_paced(ctx, out, h.get(), id, ri.frames, *paced, start);
    } else {
        for (bts_status w; (w = bts_retail_wait(h.get(), 200)) != BTS_OK;) {
            if (w != BTS_E_TIMEOUT) check(w);
            if (ctx.timeout_s > 0 && seconds_since(start) > ctx.timeout_s)
                fail("BTS_E_TIMEOUT", "the game did not end the run within --timeout " + number(ctx.timeout_s) + " s; it was stopped");
        }
    }
    const double wall = seconds_since(start);
    bts_retail_status st{};
    st.struct_size = sizeof st;
    check(bts_retail_poll(h.get(), nullptr, &st));
    bts_retail_run_result res{};
    res.struct_size = sizeof res;
    // A paced record that ends without LevelFinish or GameOver has no run end: its result reads as the end of input.
    if (bts_retail_get_result(h.get(), &res) != BTS_OK) {
        if (!paced) check(BTS_E_NOT_READY);
        res = bts_retail_run_result{};
        res.end_reason = BTS_END_INPUT;
        res.frames = st.engine_frame + 1;
        res.finish_frame = -1, res.sr_ms = res.sr_at_finish = -1;
        res.points = res.lives = res.life_bonus = res.level_bonus = res.followers = res.hs = res.bml_hs = -1;
        res.ms_to_hello = res.ms_to_loaded = res.ms_load = res.ms_run = res.frames_per_second = -1;
        res.error = "";
    }
    const bts_trace* tr = nullptr;
    check(bts_retail_trace(h.get(), &tr));
    // Paced: the run's end is its result (the handle may already be starting a game for the last frame's picture).
    const bool ended = st.state == BTS_RETAIL_ENDED || (paced && st.state != BTS_RETAIL_FAILED);

    yyjson_mut_val* o = out.obj();
    out.put(o, "record", ri.name);
    out.put(o, "tas", ri.tas_path);
    out.put(o, "level", ri.level);
    int32_t legacy = 1;
    check(bts_record_quirk_get(project(ctx), id, "legacy_edit", &legacy));
    out.put(o, "legacy_edit", legacy != 0);  // the only quirk the game takes from the record
    out.put(o, "copy", copy);
    out.put(o, "player_version", c.info.player_version);
    out.put(o, "bml_version", c.info.bml_version);
    out.put(o, "mod_build", *c.info.mod_build ? out.str(c.info.mod_build) : out.null());
    out.put(o, "engine_build", st.engine_build);
    out.put(o, "state", ended ? "ended" : "failed");
    const char* end = end_name(res.end_reason);
    out.put(o, "end_reason", end ? out.str(end) : out.null());
    out.put(o, "frames", res.frames);
    out.put(o, "record_frames", ri.frames);
    out.put_opt(o, "finish_frame", res.finish_frame);
    out.put(o, "sr_ms", sr_json(out, res.sr_ms));
    out.put(o, "sr", res.sr_ms >= 0 ? out.str(sr_text(res.sr_ms)) : out.null());
    out.put(o, "sr_at_finish", sr_json(out, res.sr_at_finish));
    out.put(o, "sr_tail_frames", res.sr_tail_frames);
    out.put(o, "points", opt_int(out, res.points));
    out.put(o, "lives", opt_int(out, res.lives));
    out.put(o, "life_bonus", opt_int(out, res.life_bonus));
    out.put(o, "level_bonus", opt_int(out, res.level_bonus));
    out.put(o, "followers", opt_int(out, res.followers));
    out.put(o, "hs", opt_int(out, res.hs));  // the game's own final HS
    out.put(o, "bml_hs", opt_int(out, res.bml_hs));
    out.put(o, "trace_hash", ended ? out.str(hex64(res.trace_hash)) : out.null());
    out.put(o, "delta_mismatches", res.delta_mismatches);
    out.put(o, "key_blocked_frames", res.key_blocked_frames);
    out.put(o, "fpu_restores", res.fpu_restores);
    out.put(o, "movement_check_0", res.movement_check_0);
    out.put(o, "rand_seed_0", res.rand_seed_0);
    // The values a freshly started game holds at frame 0 (the recordings were made in such games).
    out.put(o, "cold_start", res.movement_check_0 == 4 && res.rand_seed_0 == 3560118427u);
    out.put(o, "menu_wait_ms", res.menu_wait_ms);
    out.put(o, "launch_s", opt_seconds(out, st.last_launch_ms));
    out.put(o, "level_load_s", opt_seconds(out, res.ms_load));
    out.put(o, "run_s", opt_seconds(out, res.ms_run));
    out.put(o, "frames_per_second", res.frames_per_second > 0 ? out.num(std::round(res.frames_per_second)) : out.null());
    out.put(o, "wall_s", wall);
    out.put(o, "error", res.error);
    out.put(o, "copy_warnings", strings_json(out, c.warnings(ri.level)));
    if (paced_json) out.put(o, "paced", paced_json);

    // The files: also after a failed run, with the frames it played.
    if (const std::string* p = a.get("--raw")) write_raw(tr, *p), out.put(o, "raw", absolute(*p));
    if (const std::string* p = a.get("--trace-text")) write_trace_text(tr, *p), out.put(o, "trace_text", absolute(*p));
    if (const std::string* p = a.get("--events")) write_events(out, tr, ri.name, *p), out.put(o, "events", absolute(*p));

    if (backend) {
        yyjson_mut_val* v = out.obj();
        out.put(v, "backend", backend_of(ctx));
        bts_trace* ht = trace_of(ctx, id);
        if (trace_info(ht).state == BTS_TRACE_COMPLETE) {
            bts_retail_verify rv{};
            rv.struct_size = sizeof rv;
            check(bts_retail_verify_traces(tr, ht, &rv));
            out.put(v, "equal", rv.first_ball_difference < 0 && rv.finish_equal && rv.sr_equal);
            out.put(v, "frames_compared", rv.frames_compared);
            out.put_opt(v, "first_ball_difference", rv.first_ball_difference);
            out.put(v, "max_position_error", rv.max_position_error);
            out.put(v, "finish_equal", rv.finish_equal != 0);
            out.put(v, "sr_equal", rv.sr_equal != 0);
            out.put(v, "hash_equal", rv.hash_equal != 0);
            out.put_opt(v, "first_other_difference", rv.first_other_difference);
            out.put(v, "other_field", *rv.other_field ? out.str(rv.other_field) : out.null());
        }
        out.put(v, "headless", summary(ctx, out, id, notes, headless_wall));
        out.put(o, "verify", v);
    }
    if (!ended) throw Error{"BTS_E_ENGINE", std::string(ri.name) + ": " + st.message, kExitFailed, o};
    if (backend) require_complete(ctx, id, o);
    return o;
}

yyjson_mut_val* cmd_retail(Context& ctx, const Args& a, Out& out) {
    if (a.pos.empty()) usage("retail check|install|uninstall|play ...");
    const std::string& sub = a.pos[0];
    static const std::map<std::string, std::vector<std::string>> options = {
        {"check", {"--copy", "--mod"}},
        {"install", {"--copy", "--mod", "--yes"}},
        {"uninstall", {"--copy", "--yes"}},
        {"play", {"--level", "--copy", "--mod", "--verify", "--raw", "--trace-text", "--events", "--visible",
                  "--keep-focus", "--run-delay-ms", "--at", "--every", "--pictures", "--pause-ms", "--size",
                  "--draw-all"}}};
    auto it = options.find(sub);
    if (it == options.end()) usage("unknown retail command " + sub + " (check, install, uninstall, play)");
    for (const auto& [option, values] : a.opts) {
        bts_quirk_info q{};
        bool quirk = sub == "play" && quirk_option(option, &q);
        if (!quirk && !contains(it->second, option) && !contains(kGlobal, option))
            usage("retail " + sub + " takes no option " + option);
    }
    if (sub != "play" && a.pos.size() > 1) usage("retail " + sub + " takes no arguments besides its options");
    if (sub == "check") return retail_check(ctx, a, out);
    if (sub == "install") return retail_install(ctx, a, out);
    if (sub == "uninstall") return retail_uninstall(ctx, a, out);
    return retail_play(ctx, a, out);
}

yyjson_mut_val* cmd_check(Context& ctx, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("check [--backend B] [--probe] [--level N] [--copy DIR] [--mod FILE]");
    for (const auto& opt : a.opts) {
        bts_quirk_info q{};
        if (quirk_option(opt.first, &q)) usage("check takes no quirk options (" + opt.first + ")");
    }
    bool probe = a.has("--probe");
    int level = int(a.get_int("--level", 1));
    if (level < 1 || level > 13) usage("--level is 1..13");
    // --engine, --game-root (and BTS_ENGINE, BTS_GAME_ROOT) apply to the backend asked for, else x87soft, as on every
    // other command.
    std::string asked = ctx.backend.empty() ? "x87soft" : ctx.backend;
    yyjson_mut_val* o = out.obj();
    out.put(o, "settings", bts_settings_path());
    yyjson_mut_val* backends = out.obj();
    bool usable = true;
    std::string why;  // per backend that counts and cannot be used: only what is missing
    for (const char* name : {"x87soft", "phys2002"}) {
        int32_t backend = std::string(name) == "phys2002" ? BTS_BACKEND_PHYS2002 : BTS_BACKEND_X87SOFT;
        bool own = asked == name;
        std::string engine = own ? ctx.engine : "", root = own ? ctx.game_root : "";
        bts_session_options so{};
        so.struct_size = sizeof so;
        so.backend = backend;
        so.engine_path = engine.empty() ? nullptr : engine.c_str();
        so.game_root = root.empty() ? nullptr : root.c_str();
        bts_ready_info ri{};
        ri.struct_size = sizeof ri;
        check(bts_backend_ready(&so, &ri));
        yyjson_mut_val* b = out.obj();
        bool ok = ri.ready != 0;
        out.put(b, "ready", ok);
        if (!ok) {
            yyjson_mut_val* problems = out.arr();
            std::string text = ri.message;
            for (size_t start = 0; start < text.size();) {
                size_t end = std::min(text.find('\n', start), text.size());
                out.push(problems, out.str(text.substr(start, end - start)));
                start = end + 1;
            }
            out.put(b, "problems", problems);
        }
        out.put(b, "engine", engine_json(out, backend, engine));
        out.put(b, "game_root", *ri.game_root ? out.str(ri.game_root) : out.null());
        if (*ri.game_root) {
            const bts_game_item* items = nullptr;
            int32_t count = 0, all_ok = 0;
            bts_status st = bts_game_check(ri.game_root, backend, &items, &count, &all_ok);
            if (st == BTS_E_NOT_FOUND) out.put(b, "game_check_error", bts_last_error());  // not there, or a file
            else check(st);
            out.put(b, "game_check_ok", all_ok != 0);
            out.put(b, "game_check", items_json(out, items, count));
        }
        if (probe) {
            bool probed = false;
            out.put(b, "probe", probe_json(out, backend, engine, root, level, ctx.timeout_s, &probed));
            ok = ok && probed;
        }
        out.put(b, "usable", ok);
        const bool counts = backend == BTS_BACKEND_X87SOFT || own;
        if (counts && !ok) {
            std::string reason = ri.ready ? "its probe failed: see backends." + std::string(name) + ".probe"
                                          : "set it with " + fix_settings(name, ri.problems);
            why += std::string(why.empty() ? "" : "; ") + name + " (" + reason + ")";
        }
        if (counts) usable = usable && ok;
        out.put(backends, name, b);
    }
    out.put(o, "backends", backends);
    // The Game View's render engine: shown, and probed with --probe, but not part of the exit status. It runs on the
    // game folder given (--game-root or BTS_GAME_ROOT, whatever the backend: the Game View draws that game), else the
    // setting game_root.x87soft.
    yyjson_mut_val* render = engine_json(out, BTS_ENGINE_KIND_RENDER, "");
    if (probe) {
        bool probed = false;
        out.put(render, "probe",
                probe_json(out, BTS_ENGINE_KIND_RENDER, "", ctx.game_root, level, ctx.timeout_s, &probed));
    }
    out.put(o, "render", render);
    // The original game: shown, and with --probe started to its main menu, but not part of the exit status.
    out.put(o, "retail", retail_check_entry(ctx, a, out, probe, level));
    out.put(o, "usable", usable);
    if (!usable) throw Error{"not_ready", "not usable: " + why, kExitFailed, o};
    return o;
}

// ---------------------------------------------------------------------------------------------------------------------
// Settings and projects

// A user setting as text ("" when it is not set).
std::string setting(const std::string& key) {
    const char* v = nullptr;
    return bts_settings_get(key.c_str(), &v) == BTS_OK && v ? v : "";
}

// A setting's positive number as the core reads it (snapshot_settings); `none` when it is not one.
double setting_number(const std::string& key, double none) {
    const std::string text = setting(key);
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    return !text.empty() && end && *end == 0 && v > 0 && v < 1e9 ? v : none;
}

// What a session opened now would read of the options and the settings, as the engines read them (two ways of
// writing one value compare equal): the engine and the game folder of its backend (the option, else the setting),
// the process count, the scratch folder and, on x87-soft, the snapshot interval with its budget and idle homes.
std::string session_reads(Context& ctx) {
    const std::string backend = backend_of(ctx);
    const int pool = std::atoi(setting("pool_size").c_str());
    std::string s = (ctx.engine.empty() ? setting("engine." + backend) : ctx.engine) + "|" +
                    (ctx.game_root.empty() ? setting("game_root." + backend) : ctx.game_root) + "|" +
                    (pool > 0 ? std::to_string(pool) : "auto") + "|" + setting("scratch_dir");
    if (backend == "phys2002") return s;  // keeps no snapshots
    const int64_t every = snapshot_setting_interval(ctx);
    if (every < 0) return s + "|off";
    const double budget = ctx.snapshot_budget_mb ? ctx.snapshot_budget_mb : setting_number("snapshot_budget_mb", 1024);
    const double homes = setting("snapshot_homes") == "0" ? 0 : std::min(setting_number("snapshot_homes", 2), 64.0);
    return s + "|" + std::to_string(every) + "|" + std::to_string(int64_t(budget)) + "|" + std::to_string(int64_t(homes));
}

yyjson_mut_val* cmd_settings(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 2 || (a.has("--unset") && !a.pos.empty())) usage("settings [KEY [VALUE]] or settings --unset KEY");
    const std::string before = ctx.session ? session_reads(ctx) : "";
    bool changed = false;
    if (const std::string* key = a.get("--unset")) check(bts_settings_set(key->c_str(), nullptr)), changed = true;
    if (a.pos.size() == 2) check(bts_settings_set(a.pos[0].c_str(), a.pos[1].c_str())), changed = true;
    if (changed) check(bts_settings_save());
    // The line changed what a session would read, that is not what the open one read, and the open one stays (an
    // option given on this line that the session is opened with makes the next command open a new one anyway).
    const std::string now = ctx.session ? session_reads(ctx) : "";
    const bool later = now != before && now != ctx.session_reads && session_key(ctx) == ctx.session_key;
    yyjson_mut_val* o = out.obj();
    out.put(o, "path", bts_settings_path());
    // Nothing restarts the REPL's engines but the user's word: the open session keeps what it started with, and the
    // commands keep reporting that.
    if (later)
        out.put(o, "note", "saved; the open session keeps the settings it started with: the change takes effect when "
                           "the engines restart (the REPL command restart, or a new btstudio repl)");
    yyjson_mut_val* values = out.obj();
    if (a.pos.size() == 1) {
        const char* v = nullptr;
        check(bts_settings_get(a.pos[0].c_str(), &v));
        out.put(values, a.pos[0], v ? out.str(v) : out.null());
    } else {
        const char *k = nullptr, *v = nullptr;
        for (int32_t i = 0; bts_settings_at(i, &k, &v) == BTS_OK; ++i) out.put(values, k, v);
    }
    out.put(o, "values", values);
    return o;
}

const char* engine_role_name(int32_t role) {
    switch (role) {
        case BTS_ENGINE_ROLE_RUN: return "run";
        case BTS_ENGINE_ROLE_HOME: return "home";
        case BTS_ENGINE_ROLE_SPARE: return "spare";
        case BTS_ENGINE_ROLE_CHECK: return "check";
        case BTS_ENGINE_ROLE_ENDING: return "ending";
        default: return "other";
    }
}
const char* engine_activity_name(int32_t activity) {
    switch (activity) {
        case BTS_ENGINE_STARTING: return "starting";
        case BTS_ENGINE_LOADING: return "loading";
        case BTS_ENGINE_PLAYING: return "playing";
        case BTS_ENGINE_RESTORING: return "restoring";
        case BTS_ENGINE_WAITING: return "waiting";
        default: return "ended";
    }
}

// What the REPL's session runs with and its engine processes now. Starts nothing: without a session, session is
// null and the list is empty.
yyjson_mut_val* cmd_engines(Context& ctx, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("engines takes no arguments");
    const double mb = 1024.0 * 1024.0;
    yyjson_mut_val* o = out.obj();
    yyjson_mut_val* list = out.arr();
    if (!ctx.session) {
        out.put(o, "session", out.null());
        out.put(o, "engines", list);
        return o;
    }
    // As status does: take what the engines have sent, so the rows are of now (a run's frame, a run that was due,
    // engines that have gone).
    std::vector<Note> notes;
    drain(ctx, notes);
    bts_session_info si{};
    si.struct_size = sizeof si;
    check(bts_session_get_info(ctx.session, &si));
    yyjson_mut_val* s = out.obj();
    out.put(s, "backend", si.backend == BTS_BACKEND_PHYS2002 ? "phys2002" : "x87soft");
    out.put(s, "engine", si.engine_path);
    out.put(s, "game_root", si.game_root);
    out.put(s, "scratch_dir", si.scratch_dir);
    out.put(s, "pool_size", si.pool_size);
    out.put(s, "spare", si.spare != 0);
    yyjson_mut_val* ss = out.obj();
    out.put(ss, "interval_s", si.snapshot_interval_ms > 0 ? out.num(si.snapshot_interval_ms / 1000.0) : out.null());
    out.put(ss, "budget_mb", double(si.snapshot_budget_bytes) / mb);
    out.put(ss, "engine_budget_mb", double(si.engine_budget_bytes) / mb);
    out.put(ss, "homes", si.snapshot_homes);
    out.put(s, "snapshots", ss);
    out.put(o, "session", s);

    int32_t n = 0;
    check(bts_session_engines(ctx.session, nullptr, 0, &n));
    std::vector<bts_engine_state> rows(size_t(std::max(n, 0)));
    if (n > 0) check(bts_session_engines(ctx.session, rows.data(), n, &n));
    rows.resize(std::min(rows.size(), size_t(std::max(n, 0))));
    for (const bts_engine_state& e : rows) {
        yyjson_mut_val* r = out.obj();
        out.put(r, "role", engine_role_name(e.role));
        out.put(r, "activity", engine_activity_name(e.activity));
        out.put(r, "record", e.record ? out.str(record_info(ctx, e.record).name) : out.null());
        out.put(r, "level", e.level);
        out.put(r, "pid", int64_t(e.pid));
        out.put_opt(r, "frame", e.frame);
        out.put_opt(r, "frames", e.frames);
        out.put(r, "states", e.states);
        out.put(r, "state_mb", double(e.state_bytes) / mb);
        out.put(r, "memory_mb", e.memory_bytes ? out.num(double(e.memory_bytes) / mb) : out.null());
        out.put(r, "build", e.build);
        out.push(list, r);
    }
    out.put(o, "engines", list);
    return o;
}

// Closes the REPL's session: its engines stop, and its traces and snapshots go with it. The next run opens a session
// with the settings as they are now.
yyjson_mut_val* cmd_restart(Context& ctx, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("restart takes no arguments");
    yyjson_mut_val* o = out.obj();
    out.put(o, "closed", ctx.session != nullptr);
    close_session(ctx);
    return o;
}

yyjson_mut_val* project_json(Context& ctx, Out& out) {
    bts_project* p = ctx.project;
    yyjson_mut_val* o = out.obj();
    out.put(o, "path", bts_project_path(p));
    out.put(o, "dirty", bts_project_dirty(p) != 0);
    yyjson_mut_val* settings = out.obj();
    for (const char* key : {"backend", "default_rate", "playback_speed", "view.display_rate", "compare.reference",
                            "compare.others"}) {
        const char* v = nullptr;
        if (bts_project_get_setting(p, key, &v) == BTS_OK && v) out.put(settings, key, v);
    }
    out.put(o, "settings", settings);
    yyjson_mut_val* records = out.arr();
    for (int32_t i = 0; i < bts_project_record_count(p); ++i) {
        bts_record_info r = record_info(ctx, bts_project_record_at(p, i));
        yyjson_mut_val* x = out.obj();
        out.put(x, "name", r.name);
        out.put(x, "level", r.level);
        out.put(x, "frames", r.frames);
        out.put(x, "game_time_ms", r.game_time_ms);
        out.put(x, "colour", colour_text(r.colour));
        out.put(x, "ball_order", r.ball_order);
        out.put(x, "quirks", quirks_json(ctx, out, r.id));
        out.put(x, "modified", r.modified != 0);
        out.put(x, "tas", r.tas_path);
        out.put(x, "notes", r.notes);
        out.push(records, x);
    }
    out.put(o, "records", records);
    const bts_marker* m = nullptr;
    int32_t n = 0;
    check(bts_marker_list(p, 0, &m, &n));
    yyjson_mut_val* markers = out.arr();
    for (int32_t i = 0; i < n; ++i) {
        yyjson_mut_val* x = out.obj();
        out.put(x, "id", m[i].id);
        out.put(x, "record", record_info(ctx, m[i].record).name);
        out.put(x, "frame", m[i].frame);
        out.put(x, "name", m[i].name);
        out.put(x, "colour", colour_text(m[i].colour));
        out.push(markers, x);
    }
    out.put(o, "markers", markers);
    const bts_map_mark* mm = nullptr;
    check(bts_map_mark_list(p, 0, &mm, &n));
    yyjson_mut_val* marks = out.arr();
    for (int32_t i = 0; i < n; ++i) {
        yyjson_mut_val* x = out.obj();
        out.put(x, "id", mm[i].id);
        out.put(x, "level", mm[i].level);
        out.put(x, "x", double(mm[i].pos[0]));
        out.put(x, "y", double(mm[i].pos[1]));
        out.put(x, "z", double(mm[i].pos[2]));
        out.put(x, "name", mm[i].name);
        out.put(x, "kind", mm[i].kind);
        out.push(marks, x);
    }
    out.put(o, "map_marks", marks);
    const bts_colour_rule* rules = nullptr;
    check(bts_colour_rule_list(p, &rules, &n));
    yyjson_mut_val* rl = out.arr();
    for (int32_t i = 0; i < n; ++i) {
        yyjson_mut_val* x = out.obj();
        out.put(x, "channel", rules[i].channel);
        out.put(x, "palette", rules[i].palette);
        out.put(x, "range_min", rules[i].range_min);
        out.put(x, "range_max", rules[i].range_max);
        out.push(rl, x);
    }
    out.put(o, "colour_rules", rl);
    int32_t undo = 0, redo = 0;
    check(bts_edit_history(p, &undo, &redo, nullptr, nullptr));
    out.put(o, "undo_steps", undo);
    out.put(o, "redo_steps", redo);
    return o;
}

// One-shot: project SUB FILE ARGS... (the file is saved after a change). REPL: project SUB ARGS... on the open project.
yyjson_mut_val* cmd_project(Context& ctx, const Args& a, Out& out) {
    if (a.pos.empty()) usage("project new|show|add|remove|record|setting|marker-add|marker-remove ...");
    const std::string& sub = a.pos[0];
    std::vector<std::string> rest(a.pos.begin() + 1, a.pos.end());
    auto need = [&](size_t lo, size_t hi, const char* form) {
        if (rest.size() < lo || rest.size() > hi) usage(std::string("project ") + sub + " " + form);
    };
    if (sub == "new") {
        need(1, 1, "FILE.btsproj");
        ctx.close_project();
        check(bts_project_new(&ctx.project));
        check(bts_project_save(ctx.project, rest[0].c_str()));
        return project_json(ctx, out);
    }
    if (!ctx.repl) {
        if (rest.empty()) usage("project " + sub + " FILE.btsproj ...");
        ctx.close_project();
        check(bts_project_open(rest[0].c_str(), &ctx.project));
        rest.erase(rest.begin());
    } else if (!ctx.project) {
        usage("no project is open");
    }
    bts_project* p = ctx.project;
    bool changed = true;
    if (sub == "show") {
        need(0, 0, "");
        changed = false;
    } else if (sub == "add") {
        need(1, 1, "TAS [--level N] [--name NAME]");
        bts_record_id id = resolve(ctx, a, &rest[0]);
        if (const std::string* name = a.get("--name")) check(bts_record_set(p, id, "name", name->c_str()));
    } else if (sub == "remove") {
        need(1, 1, "RECORD");
        bts_record_id id = find_record(ctx, rest[0]);
        check(bts_record_remove(p, id));
        if (ctx.current == id) ctx.current = 0;
    } else if (sub == "record") {
        need(2, 64, "RECORD key=value ... (name, level, colour, ball_order, notes, tas, quirk.ID)");
        bts_record_id id = find_record(ctx, rest[0]);
        for (size_t i = 1; i < rest.size(); ++i) {
            size_t eq = rest[i].find('=');
            if (eq == std::string::npos) usage("project record takes key=value pairs");
            std::string key = rest[i].substr(0, eq), value = rest[i].substr(eq + 1);
            bts_quirk_info q{};
            if (key.rfind("quirk.", 0) == 0) {
                if (!quirk_option("--" + key.substr(6), &q)) usage("no settable quirk " + key.substr(6) + " (btstudio quirks)");
                check(bts_record_quirk_set(p, id, q.id, quirk_value(q, value)));
            } else {
                check(bts_record_set(p, id, key.c_str(), value.c_str()));
            }
        }
    } else if (sub == "setting") {
        need(1, 2, "KEY [VALUE]");
        if (rest.size() == 2) check(bts_project_set_setting(p, rest[0].c_str(), rest[1].c_str()));
        changed = rest.size() == 2;
    } else if (sub == "marker-add") {
        need(3, 3, "RECORD FRAME NAME [--colour #rrggbb]");
        bts_record_id id = find_record(ctx, rest[0]);
        uint32_t colour = a.get("--colour") ? parse_colour(*a.get("--colour")) : 0x40C0FF;
        check(bts_marker_add(p, id, parse_int(rest[1], "FRAME"), rest[2].c_str(), colour, nullptr));
    } else if (sub == "marker-remove") {
        need(1, 1, "ID");
        check(bts_marker_remove(p, int32_t(parse_int(rest[0], "ID"))));
    } else {
        usage("unknown project command " + sub);
    }
    if (!ctx.repl && changed) check(bts_project_save(p, nullptr));
    return project_json(ctx, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// REPL-only commands

yyjson_mut_val* cmd_open(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() != 1) usage("open FILE.btsproj | FILE.tas [--level N]");
    ctx.close_project();
    if (extension(a.pos[0]) == ".btsproj") {
        check(bts_project_open(a.pos[0].c_str(), &ctx.project));
        if (bts_project_record_count(ctx.project) > 0) ctx.current = bts_project_record_at(ctx.project, 0);
    } else {
        resolve(ctx, a, &a.pos[0]);
    }
    return project_json(ctx, out);
}

// A project opened from a .tas has no project file: then save writes the changed records back to their .tas files.
yyjson_mut_val* cmd_save(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("save [FILE.btsproj]");
    if (!ctx.project) usage("no project is open");
    yyjson_mut_val* written = out.arr();
    if (a.pos.empty() && !*bts_project_path(ctx.project)) {
        for (int32_t i = 0; i < bts_project_record_count(ctx.project); ++i) {
            bts_record_id id = bts_project_record_at(ctx.project, i);
            bts_record_info r = record_info(ctx, id);
            if (!r.modified) continue;
            if (!*r.tas_path) fail("BTS_E_ARG", "record " + std::string(r.name) + " has no .tas file: save FILE.btsproj");
            check(bts_record_export_tas(ctx.project, id, r.tas_path));
            out.push(written, out.str(r.tas_path));
        }
    } else {
        check(bts_project_save(ctx.project, a.pos.empty() ? nullptr : a.pos[0].c_str()));
    }
    yyjson_mut_val* o = project_json(ctx, out);
    out.put(o, "written", written);
    return o;
}

yyjson_mut_val* cmd_seek(Context& ctx, const Args& a, Out& out) {
    if (a.pos.empty() || a.pos.size() > 2) usage("seek FRAME [RECORD]");
    int64_t frame = parse_int(a.pos[0], "FRAME");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 1));
    bts_trace* t = simulated(ctx, out, id);
    if (frame < 0 || frame >= bts_trace_frames_ready(t))
        fail("BTS_E_RANGE", "the trace has frames 0.." + std::to_string(bts_trace_frames_ready(t) - 1));
    yyjson_mut_val* values = out.obj();
    for (int32_t i = 0; i < bts_channel_count(); ++i) {
        bts_channel_info c{};
        check(bts_channel_at(i, &c));
        out.put(values, c.name, channel_at(t, c.name, frame));
    }
    yyjson_mut_val* events = out.arr();
    for (int64_t e = 0; e < bts_trace_event_count(t); ++e) {
        bts_event_info ev{};
        check(bts_trace_event(t, e, &ev));
        if (ev.frame == frame && !ev.stale) out.push(events, event_json(out, ev));
    }
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", record_info(ctx, id).name);
    out.put(o, "frame", frame);
    out.put(o, "events", events);
    out.put(o, "values", values);
    return o;
}

yyjson_mut_val* history_step(Context& ctx, Out& out, bool undo) {
    if (!ctx.project) usage("no project is open");
    const char *ul = nullptr, *rl = nullptr;
    check(bts_edit_history(ctx.project, nullptr, nullptr, &ul, &rl));
    std::string label = undo ? ul : rl;
    check(undo ? bts_edit_undo(ctx.project) : bts_edit_redo(ctx.project));
    int32_t u = 0, r = 0;
    check(bts_edit_history(ctx.project, &u, &r, nullptr, nullptr));
    yyjson_mut_val* o = out.obj();
    out.put(o, undo ? "undone" : "redone", label);
    out.put(o, "undo_steps", u);
    out.put(o, "redo_steps", r);
    return o;
}
yyjson_mut_val* cmd_undo(Context& ctx, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("undo takes no arguments");
    return history_step(ctx, out, true);
}
yyjson_mut_val* cmd_redo(Context& ctx, const Args& a, Out& out) {
    if (!a.pos.empty()) usage("redo takes no arguments");
    return history_step(ctx, out, false);
}

std::vector<bts_record_id> reported(Context& ctx, const Args& a);

// Waits for the runs the session has going (edits re-simulate the records it follows) and reports the records named,
// or every record the session has simulated.
yyjson_mut_val* cmd_wait(Context& ctx, const Args& a, Out& out) {
    std::vector<bts_record_id> ids = reported(ctx, a);
    yyjson_mut_val* list = out.arr();
    yyjson_mut_val* o = out.obj();
    out.put(o, "records", list);
    if (!ctx.session) return o;
    std::vector<Note> notes;
    auto start = std::chrono::steady_clock::now();
    wait_idle(ctx, ids, notes);
    double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (bts_record_id id : ids) out.push(list, summary(ctx, out, id, notes, wall));
    for (bts_record_id id : ids) require_complete(ctx, id, o);
    return o;
}

// The records a REPL report covers: those named, or every record the session has simulated.
std::vector<bts_record_id> reported(Context& ctx, const Args& a) {
    std::vector<bts_record_id> ids;
    for (const auto& name : a.pos) ids.push_back(resolve(ctx, a, &name));
    if (a.pos.empty() && ctx.session)
        for (int32_t i = 0; i < bts_project_record_count(ctx.project); ++i) {
            bts_record_id id = bts_project_record_at(ctx.project, i);
            if (trace_info(trace_of(ctx, id)).state != BTS_TRACE_EMPTY) ids.push_back(id);
        }
    return ids;
}

// wait's report without the wait: where each run is now and how it started.
yyjson_mut_val* cmd_status(Context& ctx, const Args& a, Out& out) {
    std::vector<bts_record_id> ids = reported(ctx, a);
    std::vector<Note> notes;
    if (ctx.session) drain(ctx, notes);
    yyjson_mut_val* list = out.arr();
    yyjson_mut_val* o = out.obj();
    out.put(o, "busy", ctx.session && bts_session_busy(ctx.session));
    if (ctx.session)
        for (bts_record_id id : ids) out.push(list, summary(ctx, out, id, notes, -1));
    out.put(o, "records", list);
    return o;
}

// The snapshots the session holds for a record. One-shot: the record is simulated first.
yyjson_mut_val* cmd_states(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("states takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    std::vector<Note> notes;
    if (!ctx.repl) simulated(ctx, out, id);
    else if (ctx.session) drain(ctx, notes);
    int64_t interval = snapshot_interval(ctx);
    yyjson_mut_val* r = out.obj();
    out.put(r, "record", record_info(ctx, id).name);
    out.put(r, "interval_s", interval > 0 ? out.num(double(interval) / 1000) : out.null());
    put_snapshots(ctx, out, id, r);
    // The frames of the states an edit could continue from now (those after an edit not yet replayed left out).
    yyjson_mut_val* frames = out.arr();
    if (ctx.session) {
        int32_t n = 0;
        check(bts_session_snapshot_frames(ctx.session, id, nullptr, 0, &n));
        std::vector<int64_t> f(size_t(std::max(n, 0)));
        if (n > 0) check(bts_session_snapshot_frames(ctx.session, id, f.data(), n, &n));
        for (size_t i = 0; i < f.size() && i < size_t(std::max(n, 0)); ++i) out.push(frames, out.integer(f[i]));
    }
    out.put(r, "frames", frames);
    out.put(r, "run_start", run_start_json(ctx, out, id));
    return r;
}

// Plays the record's current version again from frame 0 on a fresh engine and compares it with the trace. One-shot:
// the record is simulated first.
yyjson_mut_val* cmd_verify(Context& ctx, const Args& a, Out& out) {
    if (a.pos.size() > 1) usage("verify takes one record");
    bts_record_id id = resolve(ctx, a, pos_or_null(a, 0));
    std::vector<Note> notes;
    auto start = std::chrono::steady_clock::now();
    auto spent = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    // Nothing to do when the current version's trace is there. A check the session began by itself may end while this
    // waits: what it finds counts too.
    run_records(ctx, {id}, notes);
    require_complete(ctx, id, summary(ctx, out, id, notes, -1));
    if (bts_status st = bts_session_verify(ctx.session, id); st != BTS_OK) {
        std::string hint;
        if (st == BTS_E_UNSUPPORTED)
            hint = backend_of(ctx) == "phys2002" ? " (the 2002 physics keeps no snapshots)"
                   : !snapshots_asked(ctx)     ? " (turn them on with --snapshots on)"
                                                : "";
        throw Error{bts_status_name(st), bts_last_error() + hint};
    }
    const size_t first_note = notes.size();
    int32_t result = BTS_SNAPSHOT_CHECK_PENDING;
    for (;;) {
        drain(ctx, notes);
        result = snapshots_of(ctx, id).check;
        if (result != BTS_SNAPSHOT_CHECK_PENDING) break;
        if (ctx.timeout_s > 0 && spent() > ctx.timeout_s)
            fail("BTS_E_TIMEOUT", "the check did not end within --timeout " + number(ctx.timeout_s) + " s");
        bts_session_wait(ctx.session, 200);
    }
    const Note* difference = nullptr;
    const Note* warning = nullptr;
    for (size_t i = 0; i < notes.size(); ++i) {
        if (notes[i].record != id) continue;
        if (notes[i].kind == "determinism" && !difference) difference = &notes[i];
        if (notes[i].kind == "warning" && i >= first_note) warning = &notes[i];
    }
    if (difference) result = BTS_SNAPSHOT_CHECK_FAULT;
    const std::string name = record_info(ctx, id).name;
    // A difference makes the session play the record again from frame 0: the trace the command reports is that one.
    std::vector<Note> later;
    if (result == BTS_SNAPSHOT_CHECK_FAULT) wait_idle(ctx, {id}, later);
    double wall = spent();
    bts_trace_info ti = trace_info(trace_of(ctx, id));
    yyjson_mut_val* o = out.obj();
    out.put(o, "record", name);
    out.put(o, "check", check_name(result));
    out.put(o, "frames", ti.frames);
    out.put(o, "trace_hash", ti.state == BTS_TRACE_COMPLETE ? out.str(hex64(ti.trace_hash)) : out.null());
    yyjson_mut_val* d = out.null();
    if (difference) {
        d = out.obj();
        out.put_opt(d, "frame", difference->frame);
        out.put(d, "text", difference->text);
    }
    out.put(o, "difference", d);
    out.put(o, "wall_s", wall);
    out.put(o, "snapshots", snapshots_json(ctx, out, id));
    if (result == BTS_SNAPSHOT_CHECK_PASSED) return o;
    if (result == BTS_SNAPSHOT_CHECK_FAULT)
        throw Error{"mismatch", name + ": " + (difference ? difference->text : std::string("the check from frame 0 differs")) +
                                    "; the record was played again from frame 0",
                    kExitFailed, o};
    throw Error{"BTS_E_ENGINE", name + ": the check from frame 0 could not run" + (warning ? ": " + warning->text : std::string()),
                kExitFailed, o};
}

yyjson_mut_val* cmd_help(Context&, const Args&, Out& out) { return out.str(help_text()); }

// ---------------------------------------------------------------------------------------------------------------------
// The command table

using Handler = yyjson_mut_val* (*)(Context&, const Args&, Out&);
struct Command {
    const char* name;
    bool repl_only;
    bool snapshots;  // run as a one-shot command without --snapshots: follows the setting (else it keeps none)
    std::vector<std::string> options;
    Handler fn;
};

// Whether the command follows the setting `snapshots` when --snapshots is not given. In the REPL every command
// does. A one-shot command plays each record once and exits, so snapshots would cost their capture time and memory
// for no later edit: it keeps none, except the commands about snapshots (the table's `snapshots` column).
bool follows_snapshot_setting(const Context& ctx, const Command& c) { return ctx.repl || c.snapshots; }

const std::vector<Command>& commands() {
    static const std::vector<Command> list = {
        {"info", false, false, {"--level"}, cmd_info},
        {"sim", false, false, {"--level"}, cmd_sim},
        {"trace", false, false, {"--level", "--fields", "--from", "--to", "--every", "--csv", "--raw"}, cmd_trace},
        {"events", false, false, {"--level"}, cmd_events},
        {"edit", false, false, {"--level", "--set-keys", "--insert", "--delete", "--rate", "--keep-time", "-o"},
         cmd_edit},
        {"compare", false, false, {"--level", "--splits", "--delta-curve"}, cmd_compare},
        {"map", false, false, {"--level", "--png", "--colour", "--width"}, cmd_map},
        {"render", false, false, {}, cmd_render},  // render refuses before looking at its arguments
        {"retail", false, false,
         {"--level", "--copy", "--mod", "--yes", "--verify", "--raw", "--trace-text", "--events", "--visible",
          "--keep-focus", "--run-delay-ms", "--at", "--every", "--pictures", "--pause-ms", "--size", "--draw-all"},
         cmd_retail},
        {"project", false, false, {"--level", "--name", "--colour"}, cmd_project},
        {"channels", false, false, {}, cmd_channels},
        {"quirks", false, false, {}, cmd_quirks},
        {"settings", false, false, {"--unset"}, cmd_settings},
        {"check", false, false, {"--probe", "--level", "--copy", "--mod"}, cmd_check},
        {"states", false, true, {"--level"}, cmd_states},
        {"verify", false, true, {"--level"}, cmd_verify},
        {"help", false, false, {}, cmd_help},
        {"open", true, true, {"--level"}, cmd_open},
        {"save", true, true, {}, cmd_save},
        {"seek", true, true, {"--level"}, cmd_seek},
        {"undo", true, true, {}, cmd_undo},
        {"redo", true, true, {}, cmd_redo},
        {"wait", true, true, {}, cmd_wait},
        {"status", true, true, {}, cmd_status},
        {"restart", true, true, {}, cmd_restart},
        {"engines", true, true, {}, cmd_engines},
    };
    return list;
}

}  // namespace

yyjson_mut_val* run_command(Context& ctx, const std::vector<std::string>& argv, Out& out) {
    const std::string& name = argv.at(0);
    auto it = std::find_if(commands().begin(), commands().end(), [&](const Command& c) { return name == c.name; });
    if (it == commands().end()) usage("unknown command " + name + " (btstudio help)");
    if (it->repl_only && !ctx.repl) usage(name + " works only in the REPL (btstudio repl)");
    if (it->fn == cmd_render) return it->fn(ctx, Args{}, out);
    Args a = parse_args(std::vector<std::string>(argv.begin() + 1, argv.end()), it->options);
    if (ctx.repl && a.has("--config-dir")) usage("--config-dir works only on the btstudio command line");
    apply_globals(ctx, a);
    if (ctx.snapshot_ms == 0 && !follows_snapshot_setting(ctx, *it)) ctx.snapshot_ms = -1;  // --snapshots not given
    return it->fn(ctx, a, out);
}

const char* help_text() {
    return R"(btstudio - Ballance TAS Studio command line

  btstudio info <file.tas>
  btstudio sim <file.tas> --level N
  btstudio trace <file.tas> --level N --fields pos,speed,... [--from A] [--to B] [--every K] [--csv OUT]
  btstudio trace <file.tas> --level N --raw OUT [--from A] [--to B] [--every K]
  btstudio events <file.tas> --level N
  btstudio edit <file.tas> [--set-keys A:B up=1,shift=0] [--insert AT:COUNT] [--delete A:B]
                [--rate A:B 264 [--keep-time]] [-o out.tas]      (no -o: the input file is rewritten)
  btstudio compare <ref.tas> <other.tas> --level N [--splits] [--delta-curve OUT.csv]
  btstudio map <file.tas> --level N --png OUT [--colour CHANNEL] [--width PX]
  btstudio render ...            not available (frames: retail play --at FRAME --pictures DIR)
  btstudio retail check [--copy DIR] [--mod FILE]
                                 the game copy for playing in the original game: files, versions, the mod
  btstudio retail install [--copy DIR] [--mod FILE] [--yes]
  btstudio retail uninstall [--copy DIR] [--yes]
                                 without --yes: show what would change and change nothing
  btstudio retail play <file.tas> --level N [--copy DIR] [--mod FILE] [--verify] [--raw OUT]
                [--trace-text OUT] [--events OUT] [--visible] [--keep-focus] [--run-delay-ms N]
                [--at LIST | --every N] [--pictures DIR] [--pause-ms N] [--size WxH] [--draw-all]
                                 the record in the original game, hidden; --verify also runs it headless
                                 (--backend, default phys2002) and compares the ball frame by frame;
                                 --at/--every seek the game to those frames in turn (paced), --pictures
                                 writes each one's picture as PNG, --draw-all draws every frame (diagnosis)
  btstudio project new|show|add|remove|record|setting|marker-add|marker-remove FILE.btsproj ...
  btstudio channels              trace channel names
  btstudio quirks                the engine's accuracy switches; set one with --<id> VALUE on any command
                                 that takes --level (--extra-x87 off, --screen-modes 28)
  btstudio settings [KEY [VALUE]] [--unset KEY]
  btstudio check [--backend B] [--probe] [--level N] [--copy DIR] [--mod FILE]
                                 the engines, game folders, the game copy and (--probe) a test load;
                                 exit 0 when x87soft runs
  btstudio states <file.tas> --level N
                                 the snapshots held for the record: how many, their size, the first
                                 and the last frame, restores and refusals
  btstudio verify <file.tas> --level N
                                 plays the record again from frame 0 on a fresh engine and compares
                                 every frame, every event and the run's end with its trace
  btstudio repl                  one command per line; also open, save, seek, undo, redo, wait, status,
                                 engines, restart, quit (status: where each run is and how it started,
                                 without waiting; engines: what the session runs with and its engine
                                 processes now; restart: stop the engines, so the next run starts them
                                 with the settings as they are now)

Ranges A:B are frames A to B-1. Global options: --json, --engine EXE, --game-root DIR,
--backend x87soft|phys2002, --timeout SECONDS, --config-dir DIR,
--snapshots off|on|SECONDS (on = a state every 2 s of game time; default in the REPL and for
states and verify: the setting snapshots, else on; any other one-shot command keeps none unless
the option is given): after an edit the run continues from the newest snapshot at or before it
instead of from frame 0, and wait, status and sim say which it did and why,
--snapshot-budget MB (all snapshots of the session together; default: the setting
snapshot_budget_mb, else 1024).
The game copy is --copy, else the setting retail.copy.
btstudio --version prints the version.
Exit codes: 0 ok, 1 failed, 2 usage error, 3 not available.
)";
}

}  // namespace cli
