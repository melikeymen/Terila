#include "data/input_store.hpp"

#include "log/logger.hpp"
#include "version/mc_version.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

#ifdef TERILA_EMBEDDED_INPUT
// Written by tools/embed_input.cpp into the build directory: the files compiled into the
// binary, as a sorted table of path -> chunks of bytes.
#include "embedded_input.hpp"
#endif

namespace terila::data::input {

    namespace {

        std::string g_root;

#ifdef TERILA_EMBEDDED_INPUT

        // The table is sorted by CMake (the manifest lists files in sorted order), so a lookup
        // is a binary search over string comparisons instead of a walk.
        const terila::embedded::Entry* find_entry(std::string_view relative) noexcept {
            const auto begin = terila::embedded::entries;
            const auto end = begin + terila::embedded::entry_count;

            const auto it = std::lower_bound(begin, end, relative,
                [](const terila::embedded::Entry& entry, std::string_view path) {
                    return entry.path < path;
                });
            if (it == end || it->path != relative) {
                return nullptr;
            }
            return it;
        }

#endif

        // A dump that holds one directory per release, input/26.4 next to input/26.3, is read
        // through the directory of the compiled target. A flat dump keeps working, which is
        // what a single checkout of the current release looks like.
        std::filesystem::path version_root() {
            const std::filesystem::path base(g_root);
            const std::filesystem::path per_release = base / std::string(terila::version::name());
            std::error_code ec;
            if (std::filesystem::is_directory(per_release, ec) && !ec) {
                return per_release;
            }
            return base;
        }

        // Rejects a relative path that would escape the input root: absolute paths, leading
        // slashes, backslashes on Windows, and any ".." component that climbs above the root.
        // The resolved path must stay lexically inside the root, otherwise a client- or
        // config-controlled relative name could read files outside input/.
        bool path_escapes_root(const std::filesystem::path& root,
            const std::filesystem::path& relative) noexcept {
            if (relative.is_absolute()) {
                return true;
            }
            // Reject an explicit parent climb before normalisation, so ".." can never appear
            // in any segment.
            for (const auto& part : relative) {
                if (part == "..") {
                    return true;
                }
            }
            const auto resolved = (root / relative).lexically_normal();
            const auto root_normal = root.lexically_normal();
            // resolved must equal root or begin with root followed by a separator.
            if (resolved == root_normal) {
                return false;
            }
            const auto root_string = root_normal.string();
            if (resolved.string().rfind(root_string + "/", 0) == 0 ||
                resolved.string().rfind(root_string + "\\", 0) == 0) {
                return false;
            }
            return true;
        }

        bool read_disk(std::string_view relative, std::vector<std::uint8_t>& out) {
            const std::filesystem::path root = version_root();
            const std::filesystem::path rel_path{std::string(relative)};
            if (path_escapes_root(root, rel_path)) {
                LOG_WARN(Data, "input path escapes root, refused: {}", relative);
                return false;
            }
            const std::filesystem::path path = root / rel_path;

            std::ifstream file(path, std::ios::binary);
            if (!file) {
                LOG_WARN(Data, "cannot open input file: {}", path.string());
                return false;
            }

            file.seekg(0, std::ios::end);
            const auto size = file.tellg();
            file.seekg(0, std::ios::beg);
            if (size < 0) {
                LOG_WARN(Data, "cannot size input file: {}", path.string());
                return false;
            }

            out.resize(static_cast<std::size_t>(size));
            if (!out.empty()) {
                file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()));
            }
            if (!file && !out.empty()) {
                LOG_WARN(Data, "short read on input file: {}", path.string());
                return false;
            }
            return true;
        }

        std::vector<std::string> files_under_disk(std::string_view prefix) {
            std::vector<std::string> files;

            const std::filesystem::path base = version_root();
            std::error_code ec;
            if (!std::filesystem::exists(base, ec) || ec) {
                return files;
            }

            for (const auto& entry : std::filesystem::recursive_directory_iterator(base, ec)) {
                if (ec) {
                    break;
                }
                std::error_code type_ec;
                if (!entry.is_regular_file(type_ec) || type_ec) {
                    continue;
                }
                const auto relative = entry.path().lexically_relative(base).generic_string();
                if (relative.rfind(prefix, 0) == 0) {
                    files.push_back(relative);
                }
            }

            std::sort(files.begin(), files.end());
            return files;
        }

    } // namespace

    void mount(std::string root) {
        g_root = std::move(root);
    }

    const std::string& root() {
        return g_root;
    }

    bool is_embedded() noexcept {
#ifdef TERILA_EMBEDDED_INPUT
        return true;
#else
        return false;
#endif
    }

    bool read(std::string_view relative, std::vector<std::uint8_t>& out) {
#ifdef TERILA_EMBEDDED_INPUT
        const auto* entry = find_entry(relative);
        if (entry == nullptr) {
            LOG_WARN(Data, "not compiled in: {} (add it to TERILA_EMBED_FILES)", relative);
            return false;
        }

        out.clear();
        std::size_t total = 0;
        for (std::size_t i = 0; i < entry->chunk_count; ++i) {
            total += entry->chunks[i].size;
        }
        out.reserve(total);

        for (std::size_t i = 0; i < entry->chunk_count; ++i) {
            const auto& chunk = entry->chunks[i];
            out.insert(out.end(), chunk.data, chunk.data + chunk.size);
        }
        return true;
#else
        return read_disk(relative, out);
#endif
    }

    bool read_text(std::string_view relative, std::string& out) {
        std::vector<std::uint8_t> bytes;
        if (!read(relative, bytes)) {
            return false;
        }
        out.assign(bytes.begin(), bytes.end());
        return true;
    }

    bool read_text_anywhere(std::string_view relative, std::string& out) {
        const bool from_store = is_embedded() || !g_root.empty();
        if (from_store && read_text(relative, out) && !out.empty()) {
            return true;
        }

        std::error_code ec;
        // A dump that keeps one directory per release is read through the directory of the
        // target release, the same way a mounted root is, so a test that never mounts input
        // reads the data of its own release instead of a stale flat copy next to the build.
        for (const char* prefix : { "input/", "", "../input/", "../../input/",
                 "../../../input/" }) {
            for (const std::string& directory : { std::string(terila::version::name()) +
                                                       std::string("/"),
                     std::string() }) {
                const std::filesystem::path path = std::string(prefix) + directory +
                    std::string(relative);
                if (!std::filesystem::is_regular_file(path, ec) || ec) {
                    ec.clear();
                    continue;
                }
                std::ifstream file(path, std::ios::binary);
                if (!file) {
                    continue;
                }
                out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
                if (!out.empty()) {
                    return true;
                }
            }
        }

        return !from_store && read_text(relative, out) && !out.empty();
    }

    std::vector<std::string> files_under(std::string_view prefix) {
#ifdef TERILA_EMBEDDED_INPUT
        std::vector<std::string> files;
        for (std::size_t i = 0; i < terila::embedded::entry_count; ++i) {
            const auto path = terila::embedded::entries[i].path;
            if (path.rfind(prefix, 0) == 0) {
                files.emplace_back(path);
            }
        }
        return files;
#else
        return files_under_disk(prefix);
#endif
    }

    std::size_t file_count() noexcept {
#ifdef TERILA_EMBEDDED_INPUT
        return terila::embedded::entry_count;
#else
        return 0;
#endif
    }

    std::size_t total_bytes() noexcept {
#ifdef TERILA_EMBEDDED_INPUT
        std::size_t total = 0;
        for (std::size_t i = 0; i < terila::embedded::entry_count; ++i) {
            for (std::size_t c = 0; c < terila::embedded::entries[i].chunk_count; ++c) {
                total += terila::embedded::entries[i].chunks[c].size;
            }
        }
        return total;
#else
        return 0;
#endif
    }

    std::string describe() {
#ifdef TERILA_EMBEDDED_INPUT
        const auto bytes = total_bytes();
        char buffer[64] = {};
        if (bytes >= 1024 * 1024) {
            std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                static_cast<double>(bytes) / (1024.0 * 1024.0));
        }
        else {
            std::snprintf(buffer, sizeof(buffer), "%.1f KB", static_cast<double>(bytes) / 1024.0);
        }
        return "embedded, " + std::to_string(file_count()) + " files, " + buffer;
#else
        return "disk, " + (g_root.empty() ? std::string("(not mounted)")
                                          : version_root().string());
#endif
    }

} // namespace terila::data::input
