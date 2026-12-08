#include "common.hpp"

#include <cstdio>
#include <fstream>

namespace bts {

namespace {
thread_local std::string t_last_error;
}

void fail(bts_status status, const std::string& message) { throw Error(status, message); }

void set_last_error(const std::string& message) { t_last_error = message; }

const char* last_error_text() { return t_last_error.c_str(); }

fs::path path_from_utf8(const std::string& s) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string path_to_utf8(const fs::path& p) {
    std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::vector<uint8_t> read_file(const fs::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) fail(BTS_E_IO, "cannot open " + path_to_utf8(path));
    f.seekg(0, std::ios::end);
    std::streamoff n = f.tellg();
    f.seekg(0);
    std::vector<uint8_t> data(static_cast<size_t>(n));
    if (n > 0 && !f.read(reinterpret_cast<char*>(data.data()), n)) fail(BTS_E_IO, "cannot read " + path_to_utf8(path));
    return data;
}

void write_file(const fs::path& path, const void* data, size_t size) {
    fs::path tmp = path;
    tmp += ".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) fail(BTS_E_IO, "cannot create " + path_to_utf8(tmp));
    if (size) f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    f.close();  // flushes the tail: a full disk shows here
    std::error_code ec;
    if (!f) {
        fs::remove(tmp, ec);
        fail(BTS_E_IO, "cannot write " + path_to_utf8(tmp));
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(tmp, ec);
        fail(BTS_E_IO, "cannot replace " + path_to_utf8(path));
    }
}

std::string colour_to_string(uint32_t rgb) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "#%06x", rgb & 0xFFFFFFu);
    return buf;
}

bool colour_from_string(const std::string& s, uint32_t* rgb) {
    if (s.size() != 7 || s[0] != '#') return false;
    uint32_t v = 0;
    for (size_t i = 1; i < 7; ++i) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = v << 4 | static_cast<uint32_t>(d);
    }
    *rgb = v;
    return true;
}

}  // namespace bts
