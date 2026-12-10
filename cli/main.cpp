// btstudio entry: one-shot commands and the REPL. Output: --json writes one JSON object per command on one line of
// stdout ({"ok", "command", "result", "error"}); otherwise the result is printed as indented text and errors go to
// stderr.
#include "cli.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#define isatty _isatty
#define fileno _fileno
#else
#include <unistd.h>
#endif

namespace cli {
namespace {

std::string number_text(yyjson_mut_val* v) {
    if (yyjson_mut_is_int(v)) return std::to_string(yyjson_mut_get_sint(v));
    char buf[32];
    auto r = std::to_chars(buf, buf + sizeof buf, yyjson_mut_get_real(v));
    return std::string(buf, r.ptr);
}

std::string scalar_text(yyjson_mut_val* v) {
    if (yyjson_mut_is_null(v)) return "-";
    if (yyjson_mut_is_bool(v)) return yyjson_mut_get_bool(v) ? "true" : "false";
    if (yyjson_mut_is_num(v)) return number_text(v);
    if (yyjson_mut_is_str(v)) return std::string(yyjson_mut_get_str(v), yyjson_mut_get_len(v));
    return "?";
}

bool is_scalar(yyjson_mut_val* v) { return !yyjson_mut_is_obj(v) && !yyjson_mut_is_arr(v); }

bool all_scalar(yyjson_mut_val* container) {
    size_t i, n;
    yyjson_mut_val *k, *v;
    if (yyjson_mut_is_obj(container)) {
        yyjson_mut_obj_foreach(container, i, n, k, v) if (!is_scalar(v)) return false;
    } else {
        yyjson_mut_arr_foreach(container, i, n, v) if (!is_scalar(v)) return false;
    }
    return true;
}

// The text form of a result: "key: value" lines; arrays of flat objects as tables; arrays of arrays one row a line.
void render(std::string& s, yyjson_mut_val* v, int indent) {
    std::string pad(size_t(indent) * 2, ' ');
    size_t i, n;
    yyjson_mut_val *k, *x;
    if (yyjson_mut_is_obj(v)) {
        yyjson_mut_obj_foreach(v, i, n, k, x) {
            s += pad + yyjson_mut_get_str(k) + ":";
            if (is_scalar(x)) {
                s += " " + scalar_text(x) + "\n";
            } else if (yyjson_mut_is_arr(x) && all_scalar(x)) {
                size_t j, m;
                yyjson_mut_val* e;
                yyjson_mut_arr_foreach(x, j, m, e) s += (j ? ", " : " ") + scalar_text(e);
                s += "\n";
            } else {
                s += "\n";
                render(s, x, indent + 1);
            }
        }
        return;
    }
    // An array: of flat objects (a table), of flat arrays (rows) or anything else (items).
    bool table = yyjson_mut_arr_size(v) > 0, rows = table;
    yyjson_mut_arr_foreach(v, i, n, x) {
        table = table && yyjson_mut_is_obj(x) && all_scalar(x);
        rows = rows && yyjson_mut_is_arr(x) && all_scalar(x);
    }
    if (table) {
        std::vector<std::string> head;
        std::vector<std::vector<std::string>> cells;
        yyjson_mut_arr_foreach(v, i, n, x) {
            std::vector<std::string> row;
            size_t j, m;
            yyjson_mut_val *kk, *e;
            yyjson_mut_obj_foreach(x, j, m, kk, e) {
                if (i == 0) head.emplace_back(yyjson_mut_get_str(kk));
                row.push_back(scalar_text(e));
            }
            cells.push_back(std::move(row));
        }
        std::vector<size_t> width(head.size());
        for (size_t c = 0; c < head.size(); ++c) {
            width[c] = head[c].size();
            for (auto& row : cells)
                if (c < row.size()) width[c] = std::max(width[c], row[c].size());
        }
        auto line = [&](const std::vector<std::string>& row) {
            std::string l = pad;
            for (size_t c = 0; c < row.size(); ++c)
                l += row[c] + std::string(c + 1 < row.size() && c < width.size() ? width[c] - row[c].size() + 2 : 0, ' ');
            s += l + "\n";
        };
        line(head);
        for (auto& row : cells) line(row);
    } else if (rows) {
        yyjson_mut_arr_foreach(v, i, n, x) {
            std::string l = pad;
            size_t j, m;
            yyjson_mut_val* e;
            yyjson_mut_arr_foreach(x, j, m, e) l += (j ? " " : "") + scalar_text(e);
            s += l + "\n";
        }
    } else {
        yyjson_mut_arr_foreach(v, i, n, x) {
            if (is_scalar(x)) {
                s += pad + "- " + scalar_text(x) + "\n";
            } else {
                s += pad + "-\n";
                render(s, x, indent + 1);
            }
        }
    }
}

void write_stdout(const std::string& s) {
    std::fwrite(s.data(), 1, s.size(), stdout);
    std::fflush(stdout);
}

// Runs one command and prints its output. Returns the exit code.
int execute(Context& ctx, const std::string& name, const std::function<yyjson_mut_val*(Out&)>& fn) {
    Out out;
    yyjson_mut_val* result = nullptr;
    Error err;
    bool ok = true;
    try {
        result = fn(out);
    } catch (Error& e) {
        ok = false;
        err = e;
        result = e.result;
    } catch (const std::exception& e) {
        ok = false;
        err = {"internal", e.what()};
    }
    if (ctx.json) {
        yyjson_mut_val* root = out.obj();
        out.put(root, "ok", ok);
        out.put(root, "command", name);
        out.put(root, "result", result ? result : out.null());
        yyjson_mut_val* e = out.null();
        if (!ok) {
            e = out.obj();
            out.put(e, "code", err.code);
            out.put(e, "message", err.message);
        }
        out.put(root, "error", e);
        size_t len = 0;
        char* text = yyjson_mut_val_write(root, 0, &len);
        write_stdout(std::string(text, len) + "\n");
        std::free(text);
    } else {
        std::string s;
        if (result && yyjson_mut_is_obj(result)) render(s, result, 0);
        else if (result) s = scalar_text(result) + "\n";
        write_stdout(s);
        if (!ok) {
            std::fprintf(stderr, "error: %s: %s\n", err.code.c_str(), err.message.c_str());
            std::fflush(stderr);
        }
    }
    return ok ? kExitOk : err.exit;
}

// A REPL line: words split on blanks; "..." or '...' group (no escapes, so Windows paths stay as typed).
std::vector<std::string> split_line(const std::string& line) {
    std::vector<std::string> words;
    std::string cur;
    bool in_word = false;
    char quote = 0;
    for (char c : line) {
        if (quote) {
            if (c == quote) quote = 0;
            else cur += c;
        } else if (c == '"' || c == '\'') {
            quote = c, in_word = true;
        } else if (c == ' ' || c == '\t' || c == '\r') {
            if (in_word) words.push_back(cur), cur.clear(), in_word = false;
        } else {
            cur += c, in_word = true;
        }
    }
    if (in_word) words.push_back(cur);
    return words;
}

int repl(Context& ctx) {
    bool prompt = !ctx.json && isatty(fileno(stdin));
    std::string line;
    for (;;) {
        if (prompt) write_stdout("btstudio> ");
        if (!std::getline(std::cin, line)) break;
        auto words = split_line(line);
        if (words.empty() || words[0][0] == '#') continue;
        if (words[0] == "quit" || words[0] == "exit") break;
        execute(ctx, words[0], [&](Out& out) { return run_command(ctx, words, out); });
    }
    return kExitOk;
}

int run(std::vector<std::string> args) {
    if (args.size() == 1 && args[0] == "--version") {
        std::printf("btstudio %s\n", BTS_VERSION);
        return kExitOk;
    }
    // --config-dir must reach bts_init before anything reads the settings.
    std::string config_dir;
    for (size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "--config-dir") config_dir = args[i + 1];
    bts_init_options init{sizeof init, config_dir.empty() ? nullptr : config_dir.c_str()};
    Context ctx;
    for (const auto& a : args) ctx.json = ctx.json || a == "--json";
    if (bts_status s = bts_init(&init); s != BTS_OK)  // a malformed settings file
        return execute(ctx, "init", [&](Out&) -> yyjson_mut_val* { check(s); return nullptr; });
    if (bts_api_version() != BTS_API_VERSION) {
        std::fprintf(stderr, "btstudio: library API version %u, expected %u\n", bts_api_version(), BTS_API_VERSION);
        return kExitFailed;
    }
    ctx.engine = env_utf8("BTS_ENGINE");
    ctx.game_root = env_utf8("BTS_GAME_ROOT");
    // Global options may come before the command name: move the name to the front.
    size_t name = 0;
    while (name < args.size() && args[name].size() > 1 && args[name][0] == '-') name += args[name] == "--json" ? 1 : 2;
    if (name >= args.size()) {
        if (ctx.json) return execute(ctx, "", [](Out&) -> yyjson_mut_val* { usage("no command (btstudio help)"); });
        std::fputs(help_text(), stderr);
        return kExitUsage;
    }
    std::rotate(args.begin(), args.begin() + ptrdiff_t(name), args.begin() + ptrdiff_t(name) + 1);
    if (args[0] == "repl") {
        ctx.repl = true;
        // The REPL's own options (--json, --engine, ...) stay in force for every line.
        int rc = execute(ctx, "repl", [&](Out&) -> yyjson_mut_val* {
            Args a = parse_args(std::vector<std::string>(args.begin() + 1, args.end()), {});
            if (!a.pos.empty()) usage("repl takes no arguments besides the global options");
            apply_globals(ctx, a);
            return nullptr;
        });
        return rc != kExitOk ? rc : repl(ctx);
    }
    return execute(ctx, args[0], [&](Out& out) { return run_command(ctx, args, out); });
}

}  // namespace
}  // namespace cli

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    // UTF-8 in and out while btstudio runs; the console's own code pages come back at the end.
    UINT out_cp = GetConsoleOutputCP(), in_cp = GetConsoleCP();
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        int n = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
        if (n > 1) WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, s.data(), n, nullptr, nullptr);
        args.push_back(std::move(s));
    }
    int rc = cli::run(std::move(args));
    if (out_cp) SetConsoleOutputCP(out_cp);
    if (in_cp) SetConsoleCP(in_cp);
    return rc;
}
#else
int main(int argc, char** argv) { return cli::run(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
