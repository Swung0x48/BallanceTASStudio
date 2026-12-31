#include "old_snapshots.hpp"

#include <regex>

namespace bts {

OldSnapshots old_snapshots(const fs::path& dir, bool clear) {
    // Each component of the absolute path, including a link above the folder.
    fs::path prefix = dir.root_path();
    for (const auto& part : dir.relative_path()) {
        prefix /= part;
        if (!fs::is_directory(fs::symlink_status(prefix))) return {};
    }

    // The names written, interrupted writes included: per record a pack, the collision pieces, and per kind of world
    // a folder of loose files (snapshots, their traces, surfaces, and an engine's own, tagged bts-<pid>-<counter>).
    const std::regex top(R"([0-9a-f]{16}-[0-9a-f]{16}\.pack(\.part)?|pieces\.bin)"), world("[0-9a-f]{16}");
    const std::string tag = "bts-[1-9][0-9]{0,9}-[1-9][0-9]{0,9}";
    const std::regex pending(tag + R"(-[1-9][0-9]{0,9}\.snap(\.part)?)");
    const std::regex surface("surface-[0-9a-f]{16}-(0|[1-9][0-9]{0,19})\\.bin(\\.unpack(\\.tmp)?|\\." + tag + "\\.part)?");
    const std::regex state(R"([0-9a-f]{16}-[1-9][0-9]{0,18}-[0-9a-f]{16}\.(snap(\.unpack(\.tmp)?)?|trc(\.unpack(\.tmp)?|\.tmp)?))");

    OldSnapshots size;
    std::string errors;
    auto report = [&](const fs::path& path, std::error_code ec) {
        if (!ec || ec == std::errc::no_such_file_or_directory) return;
        if (!errors.empty()) errors += '\n';
        errors += path_to_utf8(path) + ": " + ec.message();
    };
    auto file = [&](const fs::directory_entry& entry) {
        std::error_code ec;
        if (clear) {
            fs::remove(entry.path(), ec);
        } else {
            const auto bytes = entry.file_size(ec);
            if (!ec) ++size.files, size.bytes += bytes;
        }
        report(entry.path(), ec);
    };
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path path = it->path();
        const std::string name = path_to_utf8(path.filename());
        std::error_code err;
        const auto status = it->symlink_status(err);
        report(path, err);
        if (fs::is_regular_file(status) && std::regex_match(name, top)) file(*it);
        if (!fs::is_directory(status) || !std::regex_match(name, world)) continue;
        bool found = false;
        for (fs::directory_iterator entry(path, err); !err && entry != end; entry.increment(err)) {
            const std::string inner = path_to_utf8(entry->path().filename());
            if (!std::regex_match(inner, pending) && !std::regex_match(inner, surface) &&
                !(std::regex_match(inner, state) && inner.compare(0, 16, name) == 0))
                continue;
            if (fs::is_regular_file(entry->symlink_status(err))) found = true, file(*entry);
            report(entry->path(), err);
        }
        report(path, err);
        if (clear && found) fs::remove(path, err);  // only succeeds if empty
    }
    report(dir, ec);
    if (!errors.empty()) fail(BTS_E_IO, errors);
    return size;
}

}  // namespace bts
