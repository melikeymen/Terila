#include "plugin/plugin_state.hpp"

#include "data/json_dom.hpp"
#include "log/logger.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

namespace terila::plugin {
    namespace internal {

        bool StopList::holds(std::string_view id) const {
            const std::string wanted(id);
            return std::find(ids.begin(), ids.end(), wanted) != ids.end();
        }

        void StopList::read() {
            ids.clear();
            if (path.empty()) return;
            std::error_code ec;
            // No file is the ordinary case: nothing was ever stopped on this server.
            if (!std::filesystem::is_regular_file(path, ec)) return;

            std::ifstream in(path, std::ios::binary);
            if (!in) {
                LOG_WARN(Plugin, "the stopped list {} cannot be read", path.string());
                return;
            }
            const std::string text((std::istreambuf_iterator<char>(in)),
                std::istreambuf_iterator<char>());
            terila::data::json::Document document;
            if (std::string error; !document.load_text(text, error)) {
                LOG_WARN(Plugin, "the stopped list {} is not valid JSON: {}", path.string(),
                    error);
                return;
            }

            const auto root = terila::data::json::Value{ document.root(), true };
            const auto list = root["stopped"];
            if (!list.is_array()) return;
            for (const auto& entry : list) {
                const std::string id = entry.text();
                if (!id.empty()) ids.push_back(id);
            }
        }

        void StopList::write() const {
            if (path.empty()) return;

            std::string text;
            text.reserve(48 + ids.size() * 40);
            text = "{\n  \"schema\": 1,\n  \"stopped\": [";
            for (std::size_t i = 0; i < ids.size(); ++i) {
                if (i != 0) text += ", ";
                text += terila::data::json::quote(ids[i]);
            }
            text += "]\n}\n";

            std::error_code ec;
            if (!path.parent_path().empty()) {
                std::filesystem::create_directories(path.parent_path(), ec);
            }
            const auto temporary = path.string() + ".tmp";
            {
                std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
                if (!out) {
                    LOG_WARN(Plugin, "the stopped list could not be written to {}",
                        path.string());
                    return;
                }
                out << text;
            }
            std::filesystem::rename(temporary, path, ec);
            if (ec) {
                LOG_WARN(Plugin, "the stopped list could not be moved over {}", path.string());
            }
        }

        void StopList::add(std::string_view id) {
            if (holds(id)) return;
            ids.emplace_back(id);
            write();
        }

        void StopList::remove(std::string_view id) {
            const auto found = std::find(ids.begin(), ids.end(), std::string(id));
            if (found == ids.end()) return;
            ids.erase(found);
            write();
        }

    } // namespace internal
} // namespace terila::plugin
