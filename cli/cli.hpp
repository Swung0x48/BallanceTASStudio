// btstudio, the command line of Ballance TAS Studio (docs/design.md section 14, docs/cli.md). It reaches the core only
// through the C API in btstudio.h.
#pragma once

#include <btstudio/btstudio.h>
#include <yyjson.h>

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cli {

// Exit codes (docs/cli.md).
enum Exit { kExitOk = 0, kExitFailed = 1, kExitUsage = 2, kExitNotAvailable = 3 };

// A failed command: `code` is a bts_status name, "usage" or "not_available". `result` (may be null) is a partial
// result that still goes out with the error, for example the summary of a run that ended with an engine error.
struct Error {
    std::string code;
    std::string message;
    int exit = kExitFailed;
    yyjson_mut_val* result = nullptr;
};
[[noreturn]] void usage(const std::string& message);
// Throws an Error for a failed core call, with the core's message.
void check(bts_status status);

// One parsed command line: positionals, and options in the order given (edit operations repeat and keep order).
struct Args {
    std::vector<std::string> pos;
    std::vector<std::pair<std::string, std::vector<std::string>>> opts;

    bool has(const std::string& name) const;
    const std::string* get(const std::string& name) const;  // the last value of a one-value option
    int64_t get_int(const std::string& name, int64_t fallback) const;
};
// Splits argv into Args; `allowed` lists the options the command takes (global options are always allowed).
Args parse_args(const std::vector<std::string>& argv, const std::vector<std::string>& allowed);
int64_t parse_int(const std::string& text, const char* what);
double parse_double(const std::string& text, const char* what);

// The JSON result of one command (yyjson_mut_doc). NaN and infinities are written as null.
struct Out {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    ~Out() { yyjson_mut_doc_free(doc); }
    Out() = default;
    Out(const Out&) = delete;
    Out& operator=(const Out&) = delete;

    yyjson_mut_val* obj() { return yyjson_mut_obj(doc); }
    yyjson_mut_val* arr() { return yyjson_mut_arr(doc); }
    yyjson_mut_val* num(double v) { return std::isfinite(v) ? yyjson_mut_real(doc, v) : yyjson_mut_null(doc); }
    yyjson_mut_val* integer(int64_t v) { return yyjson_mut_sint(doc, v); }
    yyjson_mut_val* str(const std::string& v) { return yyjson_mut_strncpy(doc, v.data(), v.size()); }
    yyjson_mut_val* null() { return yyjson_mut_null(doc); }
    yyjson_mut_val* boolean(bool v) { return yyjson_mut_bool(doc, v); }

    void put(yyjson_mut_val* o, const std::string& key, yyjson_mut_val* v) {
        yyjson_mut_obj_add(o, str(key), v);
    }
    void put(yyjson_mut_val* o, const std::string& key, const std::string& v) { put(o, key, str(v)); }
    void put(yyjson_mut_val* o, const std::string& key, const char* v) { put(o, key, str(v ? v : "")); }
    void put(yyjson_mut_val* o, const std::string& key, double v) { put(o, key, num(v)); }
    void put(yyjson_mut_val* o, const std::string& key, int64_t v) { put(o, key, integer(v)); }
    void put(yyjson_mut_val* o, const std::string& key, int32_t v) { put(o, key, integer(v)); }
    void put(yyjson_mut_val* o, const std::string& key, uint32_t v) { put(o, key, integer(v)); }
    void put(yyjson_mut_val* o, const std::string& key, bool v) { put(o, key, boolean(v)); }
    // -1 (the core's "none") becomes null.
    void put_opt(yyjson_mut_val* o, const std::string& key, int64_t v) { put(o, key, v < 0 ? null() : integer(v)); }
    void push(yyjson_mut_val* a, yyjson_mut_val* v) { yyjson_mut_arr_append(a, v); }
};

// What one process (one-shot) or one REPL keeps between commands.
struct Context {
    bool repl = false;
    bool json = false;
    std::string engine;     // --engine, else BTS_ENGINE, else "" (the core reads the user settings)
    std::string game_root;  // --game-root, else BTS_GAME_ROOT, else ""
    std::string backend;    // --backend, else the project's setting, else x87soft
    double timeout_s = 0;   // --timeout for waits on runs; 0 = none (the core's own load and stall timeouts apply)

    bts_project* project = nullptr;
    bts_session* session = nullptr;
    std::string session_key;      // engine | game root | backend the session was opened with
    bts_record_id current = 0;    // the record a REPL command acts on when it names none

    ~Context();
    void close_project();
};

std::string env_utf8(const char* name);
bool file_exists(const std::string& path);

// Takes the global options (--json, --engine, --game-root, --backend, --timeout) into the context.
void apply_globals(Context& ctx, const Args& args);
// Runs one command (argv[0] is the command name). Returns the result; throws Error.
yyjson_mut_val* run_command(Context& ctx, const std::vector<std::string>& argv, Out& out);
const char* help_text();

}  // namespace cli
