#pragma once

// The structures Terila builds. The runner below walks the spread grid of every structure set
// and asks the type behind it what stands at a candidate site. The types live one per file
// under `types/` (a ruined portal, a shipwreck, a jigsaw structure), the way the game keeps
// one class per structure type; how often a set places, how far apart, at which height and
// how the terrain is made to meet the result all come from the data.

#include "data/input_store.hpp"
#include "world/terrain_biomes.hpp"
#include "world/worldgen/structures/catalog.hpp"
#include "world/worldgen/structures/jigsaw.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/worldgen/structures/types/jigsaw_structure.hpp"
#include "world/worldgen/structures/types/ruined_portal.hpp"
#include "world/worldgen/structures/types/shipwreck.hpp"
#include "world/worldgen/structures/writer.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    // The structure types that are not data-driven jigsaw structures. Everything else the
    // game builds from a start pool comes from the catalog.
    enum class StructureKindType { RuinedPortal, Shipwreck };

    struct StructureKind {
        std::string id;
        std::string set_id;
        StructureKindType type = StructureKindType::RuinedPortal;
        std::vector<std::string> templates;
        bool underwater = false;
    };

    // The two families of structures placed from whole templates. Their shapes are named in
    // the game's own code, so they are the only ones listed here.
    inline std::vector<StructureKind> built_structures() {
        StructureKind portal;
        portal.id = "minecraft:ruined_portal";
        portal.set_id = "minecraft:ruined_portals";
        portal.type = StructureKindType::RuinedPortal;
        for (int index = 1; index <= 10; ++index) {
            portal.templates.push_back("minecraft:ruined_portal/portal_" +
                std::to_string(index));
        }
        for (int index = 1; index <= 3; ++index) {
            portal.templates.push_back("minecraft:ruined_portal/giant_portal_" +
                std::to_string(index));
        }

        StructureKind wreck;
        wreck.id = "minecraft:shipwreck";
        wreck.set_id = "minecraft:shipwrecks";
        wreck.type = StructureKindType::Shipwreck;
        wreck.underwater = true;
        for (const char* hull : { "rightsideup_full", "upsidedown_full", "sideways_full" }) {
            wreck.templates.push_back(std::string("minecraft:shipwreck/") + hull);
        }

        StructureKind beached = wreck;
        beached.id = "minecraft:shipwreck_beached";
        beached.underwater = false;

        std::vector<StructureKind> kinds;
        kinds.push_back(std::move(portal));
        kinds.push_back(std::move(wreck));
        kinds.push_back(std::move(beached));
        return kinds;
    }

    class Structures {
    public:
        bool init(std::uint64_t seed, const terrain::IdResolver& block,
            const std::function<int(std::string_view)>& biome_id, std::vector<StructureKind> kinds,
            const StateTextResolver& state = {}, const StateRotator& rotate = {},
            bool include_jigsaw = true) {
            seed_ = seed;
            portals_.clear();
            wrecks_.clear();
            jigsaws_.clear();
            rotate_ = rotate;

            const StateTextResolver resolve = state ? state : StateTextResolver([block](std::string_view text) {
                // The generator knows block names, not states, so a palette entry lands on
                // the block's default state.
                const std::size_t bracket = text.find('[');
                const std::string_view name =
                    bracket == std::string_view::npos ? text : text.substr(0, bracket);
                const auto id = block(name);
                return id ? *id : 0;
            });
            // The ground a piece stands on is filled with the same block a beard uses.
            filler_ = resolve("minecraft:dirt");

            for (StructureKind& kind : kinds) {
                const StructureSpread spread = spread_of(kind.set_id);
                if (spread.spacing <= 0) {
                    continue;
                }
                std::vector<StructureTemplate> shapes;
                for (const std::string& id : kind.templates) {
                    StructureTemplate shape;
                    if (load_template(id, resolve, shape) && !shape.empty()) {
                        shapes.push_back(std::move(shape));
                    }
                }
                if (shapes.empty()) {
                    continue;
                }
                std::vector<int> biomes = biomes_of(kind.id, biome_id);
                switch (kind.type) {
                    case StructureKindType::RuinedPortal:
                        portals_.emplace_back(spread, std::move(shapes), std::move(biomes));
                        break;
                    case StructureKindType::Shipwreck:
                        wrecks_.emplace_back(spread, kind.underwater, std::move(shapes),
                            std::move(biomes));
                        break;
                }
            }

            // The jigsaw structures come from the data: the catalog names the start pool, the
            // height the start stands at, how far the pieces may grow and the biomes the
            // structure may sit in.
            for (const JigsawSpec& spec : include_jigsaw ? jigsaw_specs()
                                                         : std::vector<JigsawSpec>{}) {
                const StructureSpread spread = spread_of(spec.set_id);
                if (spread.spacing <= 0) {
                    continue;
                }
                std::vector<int> biomes;
                for (const std::string& name : spec.biome_names) {
                    const int id = biome_id(name);
                    if (id >= 0) {
                        biomes.push_back(id);
                    }
                }
                jigsaws_.emplace_back(spec, spread, std::move(biomes), resolve);
            }
            return !portals_.empty() || !wrecks_.empty() || !jigsaws_.empty();
        }

        bool empty() const { return portals_.empty() && wrecks_.empty() && jigsaws_.empty(); }

        // Writes every structure that reaches into the chunk. `sea_level` keeps a wreck under
        // the water and a portal above it.
        template<class SurfaceFn, class BiomeFn, class Write>
        int apply(std::int32_t chunk_x, std::int32_t chunk_z, std::int32_t sea_level,
            SurfaceFn&& surface, BiomeFn&& biome_of, Write&& write) const {
            int placed = 0;
            for (const RuinedPortalType& type : portals_) {
                scan_sites(type.spread(), chunk_x, chunk_z, sea_level, surface, biome_of,
                    [&](const SiteQuery& site) {
                        if (!type.wants(site)) {
                            return;
                        }
                        const std::vector<PieceView> pieces = type.plan(site);
                        if (!plan_reaches_chunk(pieces, chunk_x, chunk_z)) {
                            return;
                        }
                        placed += write_plan(pieces, type.adaptation(), chunk_x, chunk_z,
                            surface, filler_, rotate_, write);
                    });
            }
            for (const ShipwreckType& type : wrecks_) {
                scan_sites(type.spread(), chunk_x, chunk_z, sea_level, surface, biome_of,
                    [&](const SiteQuery& site) {
                        if (!type.wants(site)) {
                            return;
                        }
                        const std::vector<PieceView> pieces = type.plan(site);
                        if (!plan_reaches_chunk(pieces, chunk_x, chunk_z)) {
                            return;
                        }
                        placed += write_plan(pieces, type.adaptation(), chunk_x, chunk_z,
                            surface, filler_, rotate_, write);
                    });
            }
            for (const JigsawStructureType& type : jigsaws_) {
                scan_sites(type.spread(), chunk_x, chunk_z, sea_level, surface, biome_of,
                    [&](const SiteQuery& site) {
                        if (!type.wants(site)) {
                            return;
                        }
                        // A site is only assembled once its biome and its neighbours are
                        // settled, because a large structure reaches into the chunks around
                        // the one it starts in.
                        const std::vector<PlacedPiece> pieces = type.plan(site, rotate_);
                        const std::vector<PieceView> views = piece_views_of(pieces);
                        if (!plan_reaches_chunk(views, chunk_x, chunk_z)) {
                            return;
                        }
                        placed += write_plan(views, type.adaptation(), chunk_x, chunk_z,
                            surface, filler_, rotate_, write);
                    });
            }
            return placed;
        }

    private:
        // Hands every site of the spread grid around this chunk to the structure type. A
        // template reaches at most a few chunks, so the neighbouring cells are the only ones
        // that can cover the chunk being generated.
        template<class SurfaceFn, class BiomeFn, class Visit>
        void scan_sites(const StructureSpread& spread, std::int32_t chunk_x,
            std::int32_t chunk_z, std::int32_t sea_level, SurfaceFn&& surface,
            BiomeFn&& biome_of, Visit&& visit) const {
            const std::int32_t base_x = spread_cell(chunk_x, spread.spacing);
            const std::int32_t base_z = spread_cell(chunk_z, spread.spacing);
            for (std::int32_t gz = base_z - 2; gz <= base_z + 2; ++gz) {
                for (std::int32_t gx = base_x - 2; gx <= base_x + 2; ++gx) {
                    const StructureSite site = spread_site(seed_, spread, gx, gz);
                    if (!site.valid) {
                        continue;
                    }
                    SiteQuery query;
                    query.seed = seed_;
                    query.chunk_x = site.chunk_x;
                    query.chunk_z = site.chunk_z;
                    query.centre_x = site.chunk_x * 16 + 8;
                    query.centre_z = site.chunk_z * 16 + 8;
                    query.ground = surface(query.centre_x, query.centre_z);
                    query.sea_level = sea_level;
                    query.biome = biome_of(query.centre_x, query.centre_z);
                    visit(query);
                }
            }
        }

        // The placement block of a set: salt, spacing and separation from the data.
        static StructureSpread spread_of(const std::string& set_id) {
            StructureSpread spread;
            std::string text;
            if (!data::input::read_text("worldgen/structure_sets.json", text)) {
                return spread;
            }
            try {
                const nlohmann::json parsed = nlohmann::json::parse(text);
                for (const nlohmann::json& entry : parsed.at("data")) {
                    if (entry.at("id").get<std::string>() != set_id) {
                        continue;
                    }
                    const nlohmann::json& placement = entry.at("data").at("placement");
                    spread.salt = placement.value("salt", 0);
                    spread.spacing = placement.value("spacing", 0);
                    spread.separation = placement.value("separation", 0);
                    break;
                }
            }
            catch (const std::exception&) {
                return StructureSpread{};
            }
            return spread;
        }

        // The biomes a structure may sit in, from its `biomes` field in structures.json.
        static std::vector<int> biomes_of(const std::string& structure_id,
            const std::function<int(std::string_view)>& biome_id) {
            std::vector<int> ids;
            nlohmann::json structures;
            if (!read_worldgen_doc("worldgen/structures.json", structures)) {
                return ids;
            }
            try {
                for (const nlohmann::json& entry : structures.at("data")) {
                    if (entry.value("id", std::string()) != structure_id) {
                        continue;
                    }
                    const nlohmann::json& data = entry.at("data");
                    if (data.contains("biomes")) {
                        for (const std::string& name : expand_biomes(data.at("biomes"))) {
                            const int id = biome_id(name);
                            if (id >= 0) {
                                ids.push_back(id);
                            }
                        }
                    }
                    break;
                }
            }
            catch (const std::exception&) {
            }
            return ids;
        }

        std::uint64_t seed_ = 0;
        std::vector<RuinedPortalType> portals_;
        std::vector<ShipwreckType> wrecks_;
        std::vector<JigsawStructureType> jigsaws_;
        StateRotator rotate_;
        std::int32_t filler_ = 0;
    };

} // namespace terila::world::worldgen
