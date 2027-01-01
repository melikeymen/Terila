#pragma once

// ops.json, the server's operator list: one line per op, a uuid, the name it was granted
// under and the capability level. The store reads the file at startup, answers level lookups
// from memory, writes every change back atomically and re-reads the file when it changes on
// disk, so an operator who edits the file by hand does not need a restart.

#include "commands/origin.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace terila::permissions {

    // One loaded entry. The uuid is the canonical dashed, lowercase form; the level is the
    // capability the entry grants, Everyone when the file never named one above it.
    struct Entry {
        std::string uuid;
        std::string name;
        commands::Capability level = commands::Capability::Everyone;
    };

    // The operator store. Single-threaded by design: the server io thread owns the store and
    // is its only caller, so there is no mutex anywhere below.
    class OpStore {
    public:
        // Reads file. A missing file is the ordinary case of a server that never op'd anyone
        // and loads as an empty store; a file that cannot be parsed is warned about and loads
        // empty too, so a broken file grants nothing rather than guessing.
        static OpStore load(const std::filesystem::path& file);

        // Re-reads the file when its write time moved since the last read or write, and
        // empties the store when the file went away. Cheap to call every tick.
        void reload_if_changed();

        // The level a uuid is op'd at. The uuid may be spelled dashed or bare, in any case;
        // anything that is not 32 hex digits, and any uuid the file does not list, reads as
        // Everyone.
        commands::Capability level_for(std::string_view uuid) const;
        commands::Capability level_for(const std::array<std::uint8_t, 16>& uuid) const;

        // Every loaded entry, in the order the file listed them.
        std::vector<Entry> entries() const;

        // Adds the uuid or updates it in place, keeping its position, then writes the file.
        // False when the uuid is not 32 hex digits or the write failed; a failed write leaves
        // the in-memory store exactly as it was before the call.
        bool set(std::string_view uuid, std::string_view name, commands::Capability level);

        // Drops the uuid and writes the file. False when the uuid was not listed or the write
        // failed, and a failed write leaves the store as it was.
        bool remove(std::string_view uuid);

        // Writes the whole store to its file, beside it and moved over it, so a crash halfway
        // through a write leaves the last good file in place. False on any failure.
        bool save() const;

        const std::filesystem::path& path() const noexcept;

    private:
        OpStore() = default;

        // Reads the file into the store and refreshes the write-time sentinel. A missing file
        // empties the store without a word; an unreadable or malformed one empties it with a
        // warning.
        void read_file();
        // Parses text under the load rules, replacing the store. False when the document is
        // malformed or its root is not a list, which leaves the store empty.
        bool parse_text(std::string_view text);
        void rebuild_index();

        std::filesystem::path file_;
        std::vector<Entry> entries_;
        // Canonical uuid to its position in entries_, so a lookup never scans the list.
        std::unordered_map<std::string, std::size_t> index_;
        // save() is const to its callers but leaves the write-time sentinel and the counter
        // that keeps temporary names apart behind, so those live in mutable state.
        mutable std::filesystem::file_time_type last_write_{};
        mutable bool loaded_ = false;
        mutable std::uint64_t save_counter_ = 0;
    };

} // namespace terila::permissions