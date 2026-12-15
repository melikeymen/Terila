#pragma once

// The text parsers the server runs on player input: SNBT (component values, command
// arguments) and the item argument of /give, which parses an item id and a component patch
// written as SNBT. Both take a string, so the input bytes are read as one.

#include "item/item_parser.hpp"
#include "nbt/nbt_text.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace terila::test {

    namespace text_detail {

        // The registry the item parser needs. The fuzzer never loads the real one: the parser
        // only looks names up, so a fixed table of the component types is enough to walk the
        // whole syntax, and it keeps the target free of data files.
        inline const item::ComponentIds& component_ids() {
            static const item::ComponentIds ids = [] {
                static const std::unordered_map<std::string, std::int32_t> components{
                    { "minecraft:enchantments", 1 },
                    { "minecraft:custom_name", 2 },
                    { "minecraft:item_name", 3 },
                    { "minecraft:damage", 4 },
                    { "minecraft:max_stack_size", 5 },
                    { "minecraft:unbreakable", 6 },
                };
                static const std::unordered_map<std::string, std::int32_t> enchantments{
                    { "minecraft:sharpness", 0 },
                    { "minecraft:efficiency", 1 },
                    { "minecraft:protection", 2 },
                };
                return item::component_ids(components, &enchantments);
            }();
            return ids;
        }

    } // namespace text_detail

    inline void probe_text(const std::uint8_t* data, std::size_t size) {
        if (data == nullptr || size == 0 || size > (1u << 20)) {
            return;
        }
        const std::string_view input{ reinterpret_cast<const char*>(data), size };

        std::string error;
        if (const auto value = nbt::parse_snbt(input, error)) {
            // Writing the value back walks every node a second time, including the values
            // the reader accepted only as a corner case.
            (void)nbt::to_snbt(*value);
            (void)nbt::to_snbt_pretty(*value);
            (void)nbt::describe_tree(*value);
        }

        (void)item::parse_item(input, text_detail::component_ids(), error);
    }

} // namespace terila::test
