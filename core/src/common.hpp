// Shared helpers of the core: the error type thrown inside the core and turned into a status at the C boundary,
// UTF-8 paths, whole-file I/O.
#pragma once

#include <btstudio/btstudio.h>

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace bts {

namespace fs = std::filesystem;

struct Error : std::runtime_error {
    bts_status status;
    Error(bts_status s, const std::string& message) : std::runtime_error(message), status(s) {}
};

[[noreturn]] void fail(bts_status status, const std::string& message);

void set_last_error(const std::string& message);
const char* last_error_text();

// Runs f and turns an exception into a status (and the thread's last error).
template <class F>
bts_status guard(F&& f) noexcept {
    try {
        f();
        return BTS_OK;
    } catch (const Error& e) {
        set_last_error(e.what());
        return e.status;
    } catch (const std::bad_alloc&) {
        set_last_error("out of memory");
        return BTS_E_IO;
    } catch (const std::exception& e) {
        set_last_error(e.what());
        return BTS_E_IO;
    }
}

fs::path path_from_utf8(const std::string& s);
std::string path_to_utf8(const fs::path& p);

std::vector<uint8_t> read_file(const fs::path& path);
// Writes through a temporary file and a rename, so a failed write never leaves half a file.
void write_file(const fs::path& path, const void* data, size_t size);

std::string colour_to_string(uint32_t rgb);
bool colour_from_string(const std::string& s, uint32_t* rgb);

}  // namespace bts
