#include "plugin/plugin_state.hpp"

#include <algorithm>
#include <exception>
#include <fstream>
#include <system_error>

#include <nlohmann/json.hpp>

#include "log/logger.hpp"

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
            nlohmann::json document;
            try {
                in >> document;
            }
            catch (const std::exception& failure) {
                LOG_WARN(Plugin, "the stopped list {} is not valid JSON: {}", path.string(),
                    failure.what());
                return;
            }
            if (document.is_discarded()) {
                LOG_WARN(Plugin, "the stopped list {} is not valid JSON", path.string());
                return;
            }

            const auto list = document.find("stopped");
            if (list == document.end() || !list->is_array()) return;
            for (const auto& entry : *list) {
                if (!entry.is_string()) continue;
                const std::string id = entry.get<std::string>();
                if (!id.empty()) ids.push_back(id);
            }
        }

        void StopList::write() const {
            if (path.empty()) return;

            nlohmann::json document;
            document["schema"] = 1;
            document["stopped"] = ids;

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
                out << document.dump(2) << '\n';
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
