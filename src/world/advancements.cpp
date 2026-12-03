#include "world/advancements.hpp"

#include "log/logger.hpp"
#include "nbt/nbt_codec.hpp"
#include "nbt/nbt_text.hpp"
#include "nbt/nbt_value.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <unordered_set>

namespace terila::world::advancements {

    namespace {

        using json = nlohmann::json;

        // Keys a component can carry. Anything else - the click and hover events a data pack
        // may name - is dropped, because a malformed one would make the client throw the
        // whole update away instead of losing one tooltip.
        const std::unordered_set<std::string>& component_keys() {
            static const std::unordered_set<std::string> keys = {
                "text", "translate", "with", "fallback", "extra", "color", "bold", "italic",
                "underlined", "strikethrough", "obfuscated", "font", "insertion", "separator",
                "keybind", "score", "selector", "nbt", "interpret"
            };
            return keys;
        }

        nbt::NbtValue to_tag(const json& node) {
            if (node.is_string()) {
                return nbt::NbtValue(node.get<std::string>());
            }
            if (node.is_boolean()) {
                return nbt::NbtValue(static_cast<std::int8_t>(node.get<bool>() ? 1 : 0));
            }
            if (node.is_number_integer()) {
                const auto value = node.get<std::int64_t>();
                if (value >= INT32_MIN && value <= INT32_MAX) {
                    return nbt::NbtValue(static_cast<std::int32_t>(value));
                }
                return nbt::NbtValue(value);
            }
            if (node.is_number_float()) {
                return nbt::NbtValue(node.get<double>());
            }
            if (node.is_array()) {
                nbt::NbtList list;
                for (const auto& child : node) {
                    list.push_back(to_tag(child));
                }
                return nbt::NbtValue(std::move(list));
            }
            if (node.is_object()) {
                nbt::NbtCompound map;
                for (const auto& [key, child] : node.items()) {
                    if (component_keys().count(key) == 0) {
                        continue;
                    }
                    map.insert_or_assign(key, to_tag(child));
                }
                return nbt::NbtValue(std::move(map));
            }
            // A null or an unsigned value the grammar has no shape for reads as empty text,
            // which is still a component the client accepts.
            return nbt::NbtValue(std::string());
        }

        // The count a predicate asks for: either a plain number or {"min": n}.
        std::int32_t count_of(const json& node) {
            if (node.is_number_integer()) {
                return node.get<std::int32_t>();
            }
            if (node.is_object()) {
                if (node.contains("min") && node["min"].is_number_integer()) {
                    return node["min"].get<std::int32_t>();
                }
            }
            return 1;
        }

        void read_item_tests(const json& conditions, std::vector<ItemTest>& tests) {
            const auto found = conditions.find("items");
            if (found == conditions.end() || !found->is_array()) {
                return;
            }
            for (const auto& predicate : *found) {
                if (!predicate.is_object()) {
                    continue;
                }
                ItemTest test;
                if (predicate.contains("count")) {
                    test.min_count = count_of(predicate["count"]);
                }
                const auto items = predicate.find("items");
                if (items == predicate.end()) {
                    continue;
                }
                // A predicate names one item or a list of them; both mean "any of these".
                std::vector<std::string> names;
                if (items->is_string()) {
                    names.push_back(items->get<std::string>());
                }
                else if (items->is_array()) {
                    for (const auto& name : *items) {
                        if (name.is_string()) {
                            names.push_back(name.get<std::string>());
                        }
                    }
                }
                for (const auto& name : names) {
                    ItemTest entry = test;
                    entry.tag = !name.empty() && name.front() == '#';
                    entry.id = entry.tag ? name.substr(1) : name;
                    tests.push_back(std::move(entry));
                }
            }
        }

    } // namespace

    std::vector<std::uint8_t> component_nbt(std::string_view text) {
        try {
            const auto node = json::parse(text.begin(), text.end());
            return nbt::encode_nbt(to_tag(node));
        }
        catch (const std::exception& error) {
            LOG_WARN(Data, "advancement component rejected: {}", error.what());
            return nbt::text_component_nbt(std::string(text));
        }
    }

    bool Progress::done(std::string_view advancement, std::string_view criterion) const {
        const auto found = criteria.find(std::string(advancement));
        if (found == criteria.end()) {
            return false;
        }
        return found->second.count(std::string(criterion)) != 0;
    }

    bool Progress::grant(std::string_view advancement, std::string_view criterion,
        std::int64_t millis) {
        auto& entry = criteria[std::string(advancement)];
        const auto inserted = entry.emplace(std::string(criterion), millis);
        return inserted.second;
    }

    bool Progress::revoke(std::string_view advancement, std::string_view criterion) {
        const auto found = criteria.find(std::string(advancement));
        if (found == criteria.end()) {
            return false;
        }
        return found->second.erase(std::string(criterion)) != 0;
    }

    std::unordered_map<std::string, std::int64_t> Progress::of(std::string_view advancement) const {
        const auto found = criteria.find(std::string(advancement));
        if (found == criteria.end()) {
            return {};
        }
        return found->second;
    }

    Tree Tree::load(std::string_view text, std::string_view item_tags_json,
        const std::unordered_map<std::string, std::int32_t>& item_ids) {
        Tree tree;
        tree.item_names_.reserve(item_ids.size());
        for (const auto& [name, id] : item_ids) {
            tree.item_names_.emplace(id, name);
        }

        // Tags first: the criteria are read against them.
        try {
            const auto tags = json::parse(item_tags_json.begin(), item_tags_json.end());
            if (tags.contains("data") && tags["data"].is_array()) {
                for (const auto& entry : tags["data"]) {
                    if (!entry.contains("id") || !entry.contains("values")) {
                        continue;
                    }
                    auto& items = tree.tag_items_[entry["id"].get<std::string>()];
                    for (const auto& value : entry["values"]) {
                        if (value.is_string()) {
                            items.insert(value.get<std::string>());
                        }
                    }
                }
            }
        }
        catch (const std::exception& error) {
            LOG_WARN(Data, "advancement item tags unreadable: {}", error.what());
        }

        // A tag that names another tag is folded into the one that names it, so a test never
        // has to walk a chain while a player is picking something up.
        std::function<void(const std::string&, std::unordered_set<std::string>&, int)> fold =
            [&](const std::string& tag, std::unordered_set<std::string>& out, int depth) {
                if (depth > 8) {
                    return;
                }
                const auto found = tree.tag_items_.find(tag);
                if (found == tree.tag_items_.end()) {
                    return;
                }
                for (const auto& value : found->second) {
                    if (!value.empty() && value.front() == '#') {
                        fold(value.substr(1), out, depth + 1);
                    }
                    else {
                        out.insert(value);
                    }
                }
            };
        for (auto& entry : tree.tag_items_) {
            std::unordered_set<std::string> folded;
            for (const auto& value : entry.second) {
                if (!value.empty() && value.front() == '#') {
                    fold(value.substr(1), folded, 1);
                }
                else {
                    folded.insert(value);
                }
            }
            entry.second = std::move(folded);
        }

        json root;
        try {
            root = json::parse(text.begin(), text.end());
        }
        catch (const std::exception& error) {
            LOG_ERROR(Data, "advancement pack unreadable: {}", error.what());
            return tree;
        }
        const auto entries = root.find("data");
        if (entries == root.end() || !entries->is_array()) {
            LOG_ERROR(Data, "advancement pack carries no data array");
            return tree;
        }

        for (const auto& entry : *entries) {
            if (!entry.contains("id") || !entry.contains("value")) {
                continue;
            }
            Advancement advancement;
            advancement.id = entry["id"].get<std::string>();
            const auto& value = entry["value"];

            if (value.contains("parent") && value["parent"].is_string()) {
                advancement.parent = value["parent"].get<std::string>();
            }
            if (value.contains("sends_telemetry_event")) {
                advancement.telemetry = value.value("sends_telemetry_event", false);
            }

            if (value.contains("display") && value["display"].is_object()) {
                const auto& display = value["display"];
                Display wire;
                if (display.contains("title")) {
                    wire.title = component_nbt(display["title"].dump());
                }
                else {
                    wire.title = nbt::text_component_nbt(advancement.id);
                }
                if (display.contains("description")) {
                    wire.description = component_nbt(display["description"].dump());
                }
                else {
                    wire.description = nbt::text_component_nbt(advancement.id);
                }
                if (display.contains("icon") && display["icon"].is_object()) {
                    const auto& icon = display["icon"];
                    if (icon.contains("id") && icon["id"].is_string()) {
                        const auto name = icon["id"].get<std::string>();
                        const auto found = item_ids.find(name);
                        if (found != item_ids.end()) {
                            wire.icon_item = found->second;
                        }
                        else {
                            LOG_WARN(Data, "advancement {} names an icon this build has no id "
                                "for: {}", advancement.id, name);
                        }
                    }
                    if (icon.contains("count")) {
                        wire.icon_count = icon["count"].get<std::int32_t>();
                    }
                }
                if (display.contains("frame") && display["frame"].is_string()) {
                    const auto frame = display["frame"].get<std::string>();
                    wire.frame = frame == "challenge" ? 1 : (frame == "goal" ? 2 : 0);
                }
                if (display.contains("show_toast")) {
                    wire.toast = display.value("show_toast", true);
                }
                if (display.contains("hidden")) {
                    wire.hidden = display.value("hidden", false);
                }
                if (display.contains("background") && display["background"].is_string()) {
                    wire.background = display["background"].get<std::string>();
                }
                advancement.display = std::move(wire);
            }

            if (value.contains("criteria") && value["criteria"].is_object()) {
                for (const auto& [name, criterion] : value["criteria"].items()) {
                    Criterion resolved;
                    resolved.name = name;
                    if (criterion.contains("trigger") && criterion["trigger"].is_string()) {
                        resolved.trigger = criterion["trigger"].get<std::string>();
                    }
                    if (resolved.trigger == "minecraft:inventory_changed" &&
                        criterion.contains("conditions") &&
                        criterion["conditions"].is_object()) {
                        read_item_tests(criterion["conditions"], resolved.items);
                    }
                    advancement.criteria.push_back(std::move(resolved));
                }
            }

            if (value.contains("requirements") && value["requirements"].is_array()) {
                for (const auto& group : value["requirements"]) {
                    std::vector<std::string> names;
                    if (group.is_array()) {
                        for (const auto& name : group) {
                            if (name.is_string()) {
                                names.push_back(name.get<std::string>());
                            }
                        }
                    }
                    if (!names.empty()) {
                        advancement.requirements.push_back(std::move(names));
                    }
                }
            }
            else {
                // The pack leaves the requirement out when every criterion is needed, which
                // is the shape most advancements take.
                for (const auto& criterion : advancement.criteria) {
                    advancement.requirements.push_back({ criterion.name });
                }
            }

            tree.index_[advancement.id] = tree.advances_.size();
            tree.advances_.push_back(std::move(advancement));
        }

        for (std::size_t i = 0; i < tree.advances_.size(); ++i) {
            const auto& advancement = tree.advances_[i];
            for (std::size_t c = 0; c < advancement.criteria.size(); ++c) {
                if (advancement.criteria[c].trigger == "minecraft:inventory_changed") {
                    tree.inventory_criteria_.emplace_back(i, c);
                }
            }
        }

        tree.lay_out();
        LOG_INFO(Data, "advancements: {} in the tree, {} shown, {} finished by an inventory",
            tree.advances_.size(), tree.visible().size(), tree.inventory_criteria_.size());
        return tree;
    }

    std::string Tree::item_name(std::int32_t item_id) const {
        const auto found = item_names_.find(item_id);
        return found == item_names_.end() ? std::string() : found->second;
    }

    const Advancement* Tree::find(std::string_view id) const {
        const auto found = index_.find(std::string(id));
        if (found == index_.end()) {
            return nullptr;
        }
        return &advances_[found->second];
    }

    std::vector<const Advancement*> Tree::line_of(const Advancement& target, bool with_parents,
        bool with_children) const {
        std::vector<const Advancement*> line;
        std::unordered_set<std::string> seen;

        if (with_parents) {
            std::vector<const Advancement*> ancestors;
            std::string parent = target.parent;
            // A pack that names a cycle would otherwise walk forever; the first repeat ends
            // the climb, which is also where the root sits.
            while (!parent.empty() && seen.insert(parent).second) {
                const Advancement* named = find(parent);
                if (named == nullptr) {
                    break;
                }
                ancestors.push_back(named);
                parent = named->parent;
            }
            line.assign(ancestors.rbegin(), ancestors.rend());
        }

        line.push_back(&target);
        seen.insert(target.id);

        if (with_children) {
            for (std::size_t at = line.size() - 1; at < line.size(); ++at) {
                const Advancement* node = line[at];
                for (const auto& candidate : advances_) {
                    if (candidate.parent == node->id && seen.insert(candidate.id).second) {
                        line.push_back(&candidate);
                    }
                }
            }
        }
        return line;
    }

    std::vector<const Advancement*> Tree::visible() const {
        std::vector<const Advancement*> shown;
        shown.reserve(advances_.size());
        for (const auto& advancement : advances_) {
            if (advancement.display.has_value()) {
                shown.push_back(&advancement);
            }
        }
        return shown;
    }

    bool Tree::requirements_met(const Advancement& advancement, const Progress& progress) const {
        if (advancement.requirements.empty()) {
            return false;
        }
        for (const auto& group : advancement.requirements) {
            bool any = false;
            for (const auto& name : group) {
                if (progress.done(advancement.id, name)) {
                    any = true;
                    break;
                }
            }
            if (!any) {
                return false;
            }
        }
        return true;
    }

    bool Tree::test_matches(const ItemTest& test, const InventoryItem& item) const {
        if (item.count < test.min_count) {
            return false;
        }
        if (!test.tag) {
            return item.name == test.id;
        }
        const auto found = tag_items_.find(test.id);
        return found != tag_items_.end() && found->second.count(item.name) != 0;
    }

    std::vector<std::pair<std::string, std::string>> Tree::observe_inventory(
        const std::vector<InventoryItem>& items, Progress& progress, std::int64_t millis) const {
        std::vector<std::pair<std::string, std::string>> granted;
        for (const auto& [advancement_index, criterion_index] : inventory_criteria_) {
            const auto& advancement = advances_[advancement_index];
            const auto& criterion = advancement.criteria[criterion_index];
            if (progress.done(advancement.id, criterion.name)) {
                continue;
            }
            bool matched = false;
            for (const auto& test : criterion.items) {
                for (const auto& item : items) {
                    if (test_matches(test, item)) {
                        matched = true;
                        break;
                    }
                }
                if (matched) {
                    break;
                }
            }
            if (matched && progress.grant(advancement.id, criterion.name, millis)) {
                granted.emplace_back(advancement.id, criterion.name);
            }
        }
        return granted;
    }

    void Tree::lay_out() {
        // Only an advancement with a display is drawn. A child of an invisible one hangs
        // from the nearest ancestor the client shows, which is how a recipe advancement
        // never pushes the tree apart.
        constexpr std::size_t kNoParent = static_cast<std::size_t>(-1);
        std::vector<std::size_t> parent_of(advances_.size(), kNoParent);
        for (std::size_t i = 0; i < advances_.size(); ++i) {
            if (!advances_[i].display.has_value()) {
                continue;
            }
            std::string ancestor_id = advances_[i].parent;
            for (int guard = 0; guard < 64 && !ancestor_id.empty(); ++guard) {
                const auto found = index_.find(ancestor_id);
                if (found == index_.end() || found->second == i) {
                    break;
                }
                if (advances_[found->second].display.has_value()) {
                    parent_of[i] = found->second;
                    break;
                }
                ancestor_id = advances_[found->second].parent;
            }
        }

        std::unordered_map<std::size_t, std::vector<std::size_t>> children;
        std::vector<std::size_t> roots;
        for (std::size_t i = 0; i < advances_.size(); ++i) {
            if (!advances_[i].display.has_value()) {
                continue;
            }
            if (parent_of[i] == kNoParent) {
                roots.push_back(i);
            }
            else {
                children[parent_of[i]].push_back(i);
            }
        }

        const auto by_id = [this](std::size_t left, std::size_t right) {
            return advances_[left].id < advances_[right].id;
        };
        for (auto& [parent, list] : children) {
            std::sort(list.begin(), list.end(), by_id);
        }
        std::sort(roots.begin(), roots.end(), by_id);

        // The game puts the depth on x and the row on y: a child sits one column to the
        // right of its parent, and a row is handed out to every leaf, with a parent in the
        // middle of its children.
        float row = 0.0f;
        std::unordered_set<std::size_t> placed;
        std::function<float(std::size_t, int)> place = [&](std::size_t index, int depth) -> float {
            auto& advancement = advances_[index];
            advancement.x = static_cast<float>(depth);
            if (depth > 64 || !placed.insert(index).second) {
                advancement.y = row;
                row += 1.0f;
                return advancement.y;
            }
            const auto found = children.find(index);
            float y = 0.0f;
            if (found == children.end() || found->second.empty()) {
                y = row;
                row += 1.0f;
            }
            else {
                float first = 0.0f;
                float last = 0.0f;
                bool any = false;
                for (const auto child : found->second) {
                    const float child_y = place(child, depth + 1);
                    if (!any) {
                        first = child_y;
                        any = true;
                    }
                    last = child_y;
                }
                y = (first + last) / 2.0f;
            }
            advancement.y = y;
            return y;
        };
        for (const auto root : roots) {
            place(root, 0);
            // A row of empty space between two tabs keeps them from touching.
            row += 1.0f;
        }
    }

} // namespace terila::world::advancements
