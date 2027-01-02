#include "permissions/op_store.hpp"

#include "data/json_dom.hpp"
#include "log/logger.hpp"

#include <cstddef>
#include <fstream>
#include <iterator>
#include <system_error>

#ifdef _WIN32
#  include <process.h>
#else
#  include <unistd.h>
#endif

namespace terila::permissions {

    namespace {

        namespace json = terila::data::json;

        bool hex_digit(char c) noexcept {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        }

        char lower(char c) noexcept {
            return (c >= 'A' && c <= 'F') ? static_cast<char>(c + ('a' - 'A')) : c;
        }

        // The canonical form every uuid is stored and compared under: 32 hex digits, dashed
        // and lowercase. Dashes in the input are optional; whatever remains must be 32 hex
        // digits, in any case, and anything else reads as empty.
        std::string normalize_uuid(std::string_view text) {
            std::string bare;
            bare.reserve(32);
            for (const char c : text) {
                if (c == '-') continue;
                if (!hex_digit(c)) return {};
                bare.push_back(c);
            }
            if (bare.size() != 32) return {};
            std::string out;
            out.reserve(36);
            for (std::size_t i = 0; i < bare.size(); ++i) {
                if (i == 8 || i == 12 || i == 16 || i == 20) out.push_back('-');
                out.push_back(lower(bare[i]));
            }
            return out;
        }

        // The same canonical form from the 16 bytes a protocol uuid arrives as. protocol/uuid.hpp
        // would do this too, but it drags in OpenSSL and the store must not depend on it.
        std::string format_uuid(const std::array<std::uint8_t, 16>& uuid) {
            constexpr char kHex[] = "0123456789abcdef";
            std::string out;
            out.reserve(36);
            for (std::size_t i = 0; i < uuid.size(); ++i) {
                if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
                out.push_back(kHex[uuid[i] >> 4]);
                out.push_back(kHex[uuid[i] & 0xF]);
            }
            return out;
        }

        int current_pid() {
#ifdef _WIN32
            return static_cast<int>(_getpid());
#else
            return static_cast<int>(getpid());
#endif
        }

    } // namespace

    OpStore OpStore::load(const std::filesystem::path& file) {
        OpStore store;
        store.file_ = file;
        store.read_file();
        return store;
    }

    void OpStore::read_file() {
        entries_.clear();
        index_.clear();

        std::error_code ec;
        // No file is the ordinary case: a server that never op'd anyone starts empty.
        if (!std::filesystem::is_regular_file(file_, ec)) {
            loaded_ = false;
            return;
        }

        std::ifstream in(file_, std::ios::binary);
        if (!in) {
            LOG_WARN(Data, "the operator list '{}' cannot be read", file_.string());
            loaded_ = false;
            return;
        }
        const std::string text((std::istreambuf_iterator<char>(in)),
            std::istreambuf_iterator<char>());
        parse_text(text);

        std::error_code time_ec;
        const auto mtime = std::filesystem::last_write_time(file_, time_ec);
        if (time_ec) {
            loaded_ = false;
            return;
        }
        last_write_ = mtime;
        loaded_ = true;
    }

    bool OpStore::parse_text(std::string_view text) {
        entries_.clear();
        index_.clear();

        json::Document document;
        std::string error;
        if (!document.load_text(text, error)) {
            LOG_WARN(Data, "the operator list '{}' is not valid JSON: {}", file_.string(), error);
            return false;
        }

        const auto root = json::Value{ document.root(), true };
        if (!root.is_array()) {
            LOG_WARN(Data, "the operator list '{}' is not a list", file_.string());
            return false;
        }

        for (const auto item : root) {
            if (!item.is_object()) {
                LOG_WARN(Data, "an entry of '{}' is not an object and was skipped",
                    file_.string());
                continue;
            }
            const auto uuid_field = item["uuid"];
            if (!uuid_field.is_string()) {
                LOG_WARN(Data, "an entry of '{}' has no uuid and was skipped", file_.string());
                continue;
            }
            const std::string canonical = normalize_uuid(uuid_field.text());
            if (canonical.empty()) {
                LOG_WARN(Data, "the entry '{}' of '{}' has an unusable uuid and was skipped",
                    uuid_field.text(), file_.string());
                continue;
            }
            const auto level_field = item["level"];
            if (!level_field.is_integer()) {
                LOG_WARN(Data, "the entry '{}' of '{}' has no integer level and was skipped",
                    canonical, file_.string());
                continue;
            }
            const std::int64_t level = level_field.integer();
            if (level < 0 || level > 3) {
                LOG_WARN(Data, "the entry '{}' of '{}' has level {} outside 0..3 and was skipped",
                    canonical, file_.string(), level);
                continue;
            }
            if (index_.contains(canonical)) {
                LOG_WARN(Data, "the entry '{}' appears twice in '{}' and the second was skipped",
                    canonical, file_.string());
                continue;
            }
            index_.emplace(canonical, entries_.size());
            // A missing name reads as empty, the way the game's own reader treats it.
            entries_.push_back(Entry{ canonical, item["name"].text(),
                static_cast<commands::Capability>(level) });
        }
        return true;
    }

    void OpStore::reload_if_changed() {
        // The server io thread calls this and nothing else touches the store, so the
        // sentinel needs no lock.
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(file_, ec);
        if (ec) {
            // A list that cannot be read grants nothing: the in-memory copy is cleared so a
            // delete takes effect without a restart. The warning goes once, with the clear.
            if (!entries_.empty()) {
                entries_.clear();
                index_.clear();
                LOG_WARN(Data, "the operator list '{}' is gone and every op was cleared",
                    file_.string());
            }
            loaded_ = false;
            return;
        }
        if (loaded_ && mtime == last_write_) return;
        read_file();
    }

    commands::Capability OpStore::level_for(std::string_view uuid) const {
        const std::string canonical = normalize_uuid(uuid);
        if (canonical.empty()) return commands::Capability::Everyone;
        const auto found = index_.find(canonical);
        if (found == index_.end()) return commands::Capability::Everyone;
        return entries_[found->second].level;
    }

    commands::Capability OpStore::level_for(const std::array<std::uint8_t, 16>& uuid) const {
        return level_for(format_uuid(uuid));
    }

    std::vector<Entry> OpStore::entries() const {
        return entries_;
    }

    void OpStore::rebuild_index() {
        index_.clear();
        for (std::size_t i = 0; i < entries_.size(); ++i) {
            index_.emplace(entries_[i].uuid, i);
        }
    }

    bool OpStore::set(std::string_view uuid, std::string_view name, commands::Capability level) {
        const std::string canonical = normalize_uuid(uuid);
        if (canonical.empty()) {
            LOG_WARN(Data, "cannot op '{}': not a uuid", uuid);
            return false;
        }

        const auto found = index_.find(canonical);
        if (found != index_.end()) {
            const Entry backup = entries_[found->second];
            entries_[found->second] = Entry{ canonical, std::string(name), level };
            if (!save()) {
                entries_[found->second] = backup;
                LOG_WARN(Data, "the operator list could not be written; the change was undone");
                return false;
            }
            return true;
        }

        index_.emplace(canonical, entries_.size());
        entries_.push_back(Entry{ canonical, std::string(name), level });
        if (!save()) {
            entries_.pop_back();
            index_.erase(canonical);
            LOG_WARN(Data, "the operator list could not be written; the change was undone");
            return false;
        }
        return true;
    }

    bool OpStore::remove(std::string_view uuid) {
        const std::string canonical = normalize_uuid(uuid);
        if (canonical.empty()) return false;

        const auto found = index_.find(canonical);
        if (found == index_.end()) return false;

        const std::size_t position = found->second;
        const Entry backup = entries_[position];
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(position));
        rebuild_index();
        if (!save()) {
            entries_.insert(entries_.begin() + static_cast<std::ptrdiff_t>(position),
                std::move(backup));
            rebuild_index();
            LOG_WARN(Data, "the operator list could not be written; the change was undone");
            return false;
        }
        return true;
    }

    bool OpStore::save() const {
        std::string text;
        if (entries_.empty()) {
            text = "[]\n";
        }
        else {
            text = "[\n";
            for (std::size_t i = 0; i < entries_.size(); ++i) {
                const Entry& entry = entries_[i];
                text += "  {\"uuid\": ";
                text += json::quote(entry.uuid);
                text += ", \"name\": ";
                text += json::quote(entry.name);
                text += ", \"level\": ";
                text += std::to_string(static_cast<int>(entry.level));
                text += (i + 1 == entries_.size()) ? "}\n" : "},\n";
            }
            text += "]\n";
        }

        std::error_code directory_ec;
        std::filesystem::create_directories(file_.parent_path(), directory_ec);

        // The counter keeps two saves of one process from reusing a name, so a temporary an
        // earlier failed save left behind can never be renamed over.
        std::filesystem::path temporary = file_.parent_path() /
            (file_.filename().string() + ".tmp-" + std::to_string(current_pid()) + "-" +
                std::to_string(++save_counter_));
        {
            std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
            if (!out) {
                LOG_WARN(Data, "cannot write the operator list '{}'", temporary.string());
                std::filesystem::remove(temporary, directory_ec);
                return false;
            }
            out.write(text.data(), static_cast<std::streamsize>(text.size()));
            if (!out) {
                LOG_WARN(Data, "writing the operator list '{}' failed", temporary.string());
                std::filesystem::remove(temporary, directory_ec);
                return false;
            }
        }

        // Windows cannot rename over a file that exists, so the old one is removed first;
        // the whole write happened to the temporary beside it.
        std::error_code remove_ec;
        std::filesystem::remove(file_, remove_ec);
        std::error_code rename_ec;
        std::filesystem::rename(temporary, file_, rename_ec);
        if (rename_ec) {
            LOG_WARN(Data, "cannot replace the operator list '{}': {}", file_.string(),
                rename_ec.message());
            std::filesystem::remove(temporary, remove_ec);
            return false;
        }

        // The store now matches what is on disk, so the sentinel moves with it and the next
        // reload_if_changed does not re-read the file this save just wrote.
        std::error_code time_ec;
        last_write_ = std::filesystem::last_write_time(file_, time_ec);
        loaded_ = !time_ec;
        return true;
    }

    const std::filesystem::path& OpStore::path() const noexcept {
        return file_;
    }

} // namespace terila::permissions