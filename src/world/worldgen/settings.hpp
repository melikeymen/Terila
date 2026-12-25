#pragma once

// The noise settings of a dimension: which noise fields the router names, where the sea
// level is, what the default blocks are and which material rule chain paints the surface.
// Everything the generator needs to describe the overworld lives here, read from the game's
// own JSON instead of being written into the code.

#include "data/input_store.hpp"
#include "world/worldgen/json_alias.hpp"
#include "world/worldgen/aquifer.hpp"
#include "world/worldgen/carver.hpp"
#include "world/worldgen/density/climate.hpp"
#include "world/worldgen/density/density.hpp"
#include "log/logger.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace terila::world::worldgen {


    class Settings {
    public:
        bool load(std::uint32_t seed, std::string_view preset = "minecraft:overworld",
            std::string_view biome_preset = "minecraft/overworld") {
            seed_ = seed;

            std::string text;
            if (!read_text("worldgen/noise_settings.json", text)) {
                return false;
            }
            json::Document settings_document;
            if (std::string error; !settings_document.load_text(text, error)) {
                LOG_WARN(Chunk, "worldgen: cannot parse noise_settings: {}", error);
                return false;
            }
            const auto root = json::Value{ settings_document.root(), true };

            const auto data = find_preset(root, preset);
            if (!data.valid()) {
                LOG_WARN(Chunk, "worldgen: preset '{}' is missing from noise_settings", preset);
                return false;
            }

            if (data["noise"].is_object()) {
                min_y_ = static_cast<int>(data["noise"].value("min_y", -64));
                height_ = static_cast<int>(data["noise"].value("height", 384));
            }
            sea_level_ = static_cast<int>(data.value("sea_level", 63));
            default_block_ = data.value("default_block", std::string("minecraft:stone"));
            default_fluid_ = data.value("default_fluid", std::string("minecraft:water"));
            material_rule_id_ = data.value("material_rule", std::string("minecraft:overworld"));

            std::string functions_text;
            std::string noises_text;
            if (!read_text("worldgen/density_functions.json", functions_text) ||
                !read_text("registries/dump/minecraft/worldgen/noise.json", noises_text)) {
                return false;
            }
            if (!density_.load(seed, functions_text, noises_text)) {
                LOG_WARN(Chunk, "worldgen: cannot load the density functions");
                return false;
            }

            // The End has no climate table: its biomes follow the island noise instead, so
            // an empty preset leaves the multi-noise source unused.
            if (!biome_preset.empty()) {
                std::string parameters_text;
                if (!read_text("worldgen/biome_parameters.json", parameters_text) ||
                    !climate_.load(parameters_text, biome_preset)) {
                    LOG_WARN(Chunk, "worldgen: cannot load the biome parameters of {}",
                        preset);
                    return false;
                }
                climate_ready_ = true;
            }

            std::string biomes_text;
            if (!read_text("worldgen/biomes.json", biomes_text)) {
                return false;
            }
            load_ground(biomes_text);

            if (!read_text("registries/dump/minecraft/worldgen/material_rule.json",
                    material_rules_text_) ||
                !read_text("registries/dump/minecraft/worldgen/material_condition.json",
                    material_conditions_text_)) {
                return false;
            }
            load_ground(biomes_text);

            const auto router = data["noise_router"];
            if (router.is_object()) {
                for (const auto& [key, entry] : router.members()) {
                    if (entry.is_string()) {
                        router_[key] = density_.find(entry.get<std::string>());
                    }
                    else if (!entry.is_null()) {
                        // Some dimensions spell a field out inline (the nether's temperature
                        // and vegetation are plain noise nodes) instead of naming it.
                        router_[key] = density_.compile(entry);
                    }
                }
            }

            final_density_ = root_field("final_density");
            if (!final_density_) {
                LOG_WARN(Chunk, "worldgen: the density router has no final_density");
                return false;
            }

            // The aquifer names six fields of its own, spelled inline in the preset rather
            // than in the router. A preset that has none (a superflat) keeps the plain sea.
            const auto aquifers = data["aquifers"];
            if (aquifers.is_object()) {
                const auto field = [this, &aquifers](const char* name) -> DfPtr {
                    return aquifers.contains(name) ? density_.compile(aquifers[name]) : nullptr;
                };
                aquifer_functions_.barrier = field("barrier");
                aquifer_functions_.floodedness = field("fluid_level_floodedness");
                aquifer_functions_.spread = field("fluid_level_spread");
                aquifer_functions_.lava = field("lava");
                aquifer_functions_.exclusion = field("exclusion");
                aquifer_functions_.surface = field("surface_level");
                if (!aquifer_functions_.ready()) {
                    LOG_WARN(Chunk, "worldgen: the aquifer of {} names a field that cannot be "
                        "read, the dimension keeps its plain sea", preset);
                }
            }
            std::vector<DfPtr> roots;
            roots.reserve(router_.size() + 8);
            for (const auto& [name, function] : router_) {
                roots.push_back(function);
            }
            roots.push_back(final_density_);
            for (const DfPtr* function : { &aquifer_functions_.barrier,
                &aquifer_functions_.floodedness, &aquifer_functions_.spread,
                &aquifer_functions_.lava, &aquifer_functions_.exclusion,
                &aquifer_functions_.surface }) {
                roots.push_back(*function);
            }
            density_.prepare_column_caches(roots);
            ready_ = true;
            return true;
        }

        bool ready() const noexcept { return ready_; }
        std::uint32_t seed() const noexcept { return seed_; }
        int min_y() const noexcept { return min_y_; }
        int height() const noexcept { return height_; }
        int world_top() const noexcept { return min_y_ + height_; }
        int sea_level() const noexcept { return sea_level_; }
        int section_count() const noexcept { return height_ / 16; }

        std::string_view default_block() const noexcept { return default_block_; }
        std::string_view default_fluid() const noexcept { return default_fluid_; }
        std::string_view material_rule_id() const noexcept { return material_rule_id_; }

        const DensityGraph& density() const noexcept { return density_; }
        DensityGraph& density() noexcept { return density_; }
        const BiomeParameters& climate() const noexcept { return climate_; }
        bool has_climate() const noexcept { return climate_ready_; }

        // The two registry files travel as text: the material loader parses them into its own
        // document, so nothing here has to outlive it.
        std::string_view material_rules_text() const noexcept { return material_rules_text_; }
        std::string_view material_conditions_text() const noexcept {
            return material_conditions_text_;
        }

        DfPtr root(std::string_view name) const {
            const auto found = router_.find(name);
            return found == router_.end() ? nullptr : found->second;
        }

        // What a biome's own sky does at its surface: the temperature it settles at and whether
        // anything falls out of it. The caller runs the height term of the game's snow line on
        // top of these; a name the data does not list answers nothing.
        struct Ground {
            float temperature = 1.0f;
            bool precipitation = false;
        };

        std::optional<Ground> ground(std::string_view biome) const {
            const auto found = ground_.find(biome);
            if (found == ground_.end()) {
                return std::nullopt;
            }
            return found->second;
        }

        DfPtr final_density() const noexcept { return final_density_; }
        const AquiferFunctions& aquifers() const noexcept { return aquifer_functions_; }
        const Carvers& carvers() const noexcept { return carvers_; }

        // The biome registry carries the two values the surface freeze reads: the temperature a
        // biome settles at, and whether anything falls out of its sky at all.
        void load_ground(std::string_view text) {
            json::Document document;
            if (std::string error; !document.load_text(text, error)) {
                return;
            }
            const auto root = json::Value{ document.root(), true };
            for (const auto& entry : root["data"]) {
                const auto data = entry["data"];
                if (!data.is_object()) {
                    continue;
                }
                Ground ground;
                ground.precipitation = data.value("has_precipitation", true);
                ground.temperature = static_cast<float>(data.value("temperature", 1.0));
                ground_[entry.value("id", std::string())] = ground;
            }
        }

        // The carvers are named by the biome list, so they are read once the biome registry of
        // this build is known.
        bool load_carvers() {
            std::string configured;
            std::string biomes;
            if (!read_text("registries/dump/minecraft/worldgen/carver.json", configured) ||
                !read_text("worldgen/biomes.json", biomes)) {
                return false;
            }
            return carvers_.load(configured, biomes);
        }

    private:
        static json::Value find_preset(const json::Value& root, std::string_view id) {
            for (const auto& entry : root["data"]) {
                if (entry.value("id", std::string()) == id && entry.contains("data")) {
                    return entry["data"];
                }
            }
            return json::Value{};
        }

        DfPtr root_field(const char* name) const {
            const auto found = router_.find(name);
            return found == router_.end() ? nullptr : found->second;
        }

        static bool read_text(const std::string& relative, std::string& text) {
            if (data::input::read_text_anywhere(relative, text)) {
                return true;
            }
            LOG_WARN(Chunk, "worldgen: cannot find {}", relative);
            return false;
        }

        DensityGraph density_;
        BiomeParameters climate_;
        std::string material_rules_text_;
        std::string material_conditions_text_;
        // Density field roots and per-biome ground answers are read once per sampled cell,
        // so the maps hash the name view instead of building a temporary std::string.
        struct SettingNameHash {
            using is_transparent = void;
            std::size_t operator()(std::string_view name) const noexcept {
                return std::hash<std::string_view>{}(name);
            }
        };
        std::unordered_map<std::string, DfPtr, SettingNameHash,
            std::equal_to<>> router_;
        std::unordered_map<std::string, Ground, SettingNameHash,
            std::equal_to<>> ground_;
        DfPtr final_density_;
        AquiferFunctions aquifer_functions_;
        Carvers carvers_;
        std::string default_block_ = "minecraft:stone";
        std::string default_fluid_ = "minecraft:water";
        std::string material_rule_id_ = "minecraft:overworld";
        std::uint32_t seed_ = 0;
        int min_y_ = -64;
        int height_ = 384;
        int sea_level_ = 63;
        bool ready_ = false;
        bool climate_ready_ = false;
    };

} // namespace terila::world::worldgen
