#pragma once

// The advancement tree: what a player can earn, what each one asks for, and where its icon
// sits on the tab. The tree comes out of the extracted data pack, so the ids, the titles and
// the item tests are the game's own; only the parts a server has to answer itself - the
// layout and the progress - are computed here.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "data/registry_data.hpp"

namespace terila::world::advancements {

    // Lookups arrive as string_view from the gameplay path, so the maps hash the view
    // instead of building a temporary std::string for every criterion check.
    struct NameHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view name) const noexcept {
            return std::hash<std::string_view>{}(name);
        }
    };
    using CriterionTimes = std::unordered_map<std::string, std::int64_t,
        NameHash, std::equal_to<>>;
    using TagItemSet = std::unordered_set<std::string, NameHash, std::equal_to<>>;

    // The parts of a display the client draws: two text components, the icon and the frame
    // the title is written in. A hidden advancement is still sent; the client keeps it out
    // of the tree until a parent shows it.
    struct Display {
        std::vector<std::uint8_t> title;
        std::vector<std::uint8_t> description;
        std::int32_t icon_item = 0;
        std::int32_t icon_count = 1;
        // 0 task, 1 challenge, 2 goal, the numbering the packet carries.
        std::int32_t frame = 0;
        bool toast = true;
        bool hidden = false;
        std::string background;
    };

    // One entry of an inventory_changed test: a single item or a tag, and the count it has
    // to reach. "minecraft:logs" arrives as a name, "#minecraft:logs" as a tag.
    struct ItemTest {
        std::string id;
        bool tag = false;
        std::int32_t min_count = 1;
    };

    struct Criterion {
        std::string name;
        std::string trigger;
        std::vector<ItemTest> items;
    };

    struct Advancement {
        std::string id;
        std::string parent;
        std::optional<Display> display;
        std::vector<Criterion> criteria;
        // Each inner list is a way to finish the advancement: two criteria in one list are
        // alternatives, two lists have to be finished one after the other.
        std::vector<std::vector<std::string>> requirements;
        bool telemetry = false;
        float x = 0.0f;
        float y = 0.0f;
    };

    // Which criteria a player has met, and the moment he met them. The moment is what the
    // client prints next to a finished criterion, so it is kept per criterion, not per
    // advancement.
    struct Progress {
        std::unordered_map<std::string, CriterionTimes, NameHash, std::equal_to<>> criteria;

        bool done(std::string_view advancement, std::string_view criterion) const;
        // False when the criterion was already met, so a caller can tell a change from a
        // repeat without looking first.
        bool grant(std::string_view advancement, std::string_view criterion,
            std::int64_t millis);
        bool revoke(std::string_view advancement, std::string_view criterion);
        // Every criterion of one advancement, in the order the tree lists them.
        CriterionTimes of(std::string_view advancement) const;
    };

    struct InventoryItem {
        std::string name;
        std::int32_t count = 0;
    };

    class Tree {
    public:
        // `json` is the advancement pack dump, `item_tags_json` the item tag dump, and
        // `item_ids` resolves the icon names to the ids the packet carries.
        static Tree load(std::string_view json, std::string_view item_tags_json,
            const data::RegistryData::ItemIds& item_ids);

        const std::vector<Advancement>& all() const { return advances_; }
        const Advancement* find(std::string_view id) const;
        // An inventory stack arrives with its id, and the item tests name items, so the tree
        // keeps the reverse of the table it was loaded with.
        std::string item_name(std::int32_t item_id) const;

        // The advancements the client is shown. A parent without a display is still sent as
        // part of the chain, which is why this is not simply "every root".
        std::vector<const Advancement*> visible() const;

        // True when every requirement list holds at least one finished criterion.
        bool requirements_met(const Advancement& advancement, const Progress& progress) const;

        // The advancement with the chain it grew out of and the ones that grew out of it:
        // ancestors from the root down, the target, then its descendants level by level.
        std::vector<const Advancement*> line_of(const Advancement& target, bool with_parents,
            bool with_children) const;

        // Grants every criterion an inventory matches, and answers what changed so the
        // caller can send just those. A null timestamp is taken as "now".
        std::vector<std::pair<std::string, std::string>> observe_inventory(
            const std::vector<InventoryItem>& items, Progress& progress,
            std::int64_t millis) const;

        // True when the test has something to match against: a tag the pack does not know
        // would otherwise read as "no item qualifies" forever.
        bool test_matches(const ItemTest& test, const InventoryItem& item) const;

    private:
        std::vector<Advancement> advances_;
        std::unordered_map<std::string, std::size_t, NameHash, std::equal_to<>> index_;
        // The criteria an inventory can finish, so a pickup does not walk all 1866.
        std::vector<std::pair<std::size_t, std::size_t>> inventory_criteria_;
        std::unordered_map<std::string, TagItemSet, NameHash, std::equal_to<>> tag_items_;
        std::unordered_map<std::int32_t, std::string> item_names_;

        void lay_out();
    };

    // A chat component as the network carries it: the same shape the pack's JSON holds,
    // written as a tag tree. Exposed because it is the one part of the packet a test can
    // check without a client.
    std::vector<std::uint8_t> component_nbt(std::string_view json);

} // namespace terila::world::advancements
