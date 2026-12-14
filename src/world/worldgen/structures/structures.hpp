#pragma once

// The structures Terila builds. The runner below walks the spread grid of every structure set
// and asks the type behind it what stands at a candidate site. The types live one per file
// under `types/` (a ruined portal, a shipwreck, a jigsaw structure), the way the game keeps
// one class per structure type; how often a set places, how far apart, at which height and
// how the terrain is made to meet the result all come from the data.

#include "data/input_store.hpp"
#include "log/logger.hpp"
#include "world/terrain_biomes.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/structures/catalog.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/worldgen/structures/types/jigsaw_structure.hpp"
#include "world/worldgen/structures/types/ruined_portal.hpp"
#include "world/worldgen/structures/types/shipwreck.hpp"
#include "world/worldgen/structures/writer.hpp"

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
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
                const StructureSpread spread = spread_of_set(kind.set_id);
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
                const std::vector<std::string> biome_names = biome_names_of(kind.id);
                std::vector<int> biomes;
                for (const std::string& name : biome_names) {
                    const int id = biome_id(name);
                    if (id >= 0) {
                        biomes.push_back(id);
                    }
                }
                // A list nobody could name is not an empty list: the data asks for biomes and
                // this build cannot say which, so the structure is left out instead of being
                // placed in every biome of the world.
                if (!biome_names.empty() && biomes.empty()) {
                    LOG_WARN(Chunk, "worldgen: no biome of {} resolves, the structure is left "
                        "out", kind.id);
                    continue;
                }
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
                const StructureSpread spread = spread_of_set(spec.set_id);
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
                if (!spec.biome_names.empty() && biomes.empty()) {
                    LOG_WARN(Chunk, "worldgen: no biome of {} resolves, the structure is left "
                        "out", spec.id);
                    continue;
                }
                jigsaws_.emplace_back(spec, spread, std::move(biomes), resolve, rotate_);
            }
            return !portals_.empty() || !wrecks_.empty() || !jigsaws_.empty();
        }

        bool empty() const { return portals_.empty() && wrecks_.empty() && jigsaws_.empty(); }

        // Writes every structure that reaches into the chunk. `sea_level` keeps a wreck under
        // the water and a portal above it.
        template<class SurfaceFn, class BiomeFn, class Write>
        int apply(std::int32_t chunk_x, std::int32_t chunk_z, std::int32_t sea_level,
            SurfaceFn&& surface, BiomeFn&& biome_of, Write&& write) const {
            return apply_types(portals_, chunk_x, chunk_z, sea_level, surface, biome_of, write) +
                apply_types(wrecks_, chunk_x, chunk_z, sea_level, surface, biome_of, write) +
                apply_types(jigsaws_, chunk_x, chunk_z, sea_level, surface, biome_of, write);
        }

    private:
        // Every type is asked the same way: the sites of its spread grid that reach into this
        // chunk, the sites it wants, the plan it draws and the walk into the chunk.
        template<class Type, class SurfaceFn, class BiomeFn, class Write>
        int apply_types(const std::vector<Type>& types, std::int32_t chunk_x,
            std::int32_t chunk_z, std::int32_t sea_level, SurfaceFn&& surface,
            BiomeFn&& biome_of, Write&& write) const {
            int placed = 0;
            for (const Type& type : types) {
                // A site only reaches the chunks its own pieces can put a block in, and most of
                // the sites of the grid around a chunk are far outside that. Asking their
                // ground and biome walks a density column each, so the reach is checked first.
                const std::int32_t reach = type.reach_chunks();
                scan_sites(type.spread(), chunk_x, chunk_z,
                    [chunk_x, chunk_z, reach](std::int32_t site_x, std::int32_t site_z) {
                        return std::abs(site_x - chunk_x) <= reach &&
                            std::abs(site_z - chunk_z) <= reach;
                    },
                    sea_level, surface, biome_of, [&](const SiteQuery& site) {
                        if (!type.wants(site)) {
                            return;
                        }
                        // A large structure reaches into the chunks around the one it starts
                        // in, so it is only written for a chunk one of its pieces covers.
                        const StructurePlan& plan = cached_plan(type, site);
                        if (!plan_reaches_chunk(plan.pieces, chunk_x, chunk_z)) {
                            return;
                        }
                        placed += write_plan(plan.pieces, type.adaptation(), chunk_x, chunk_z,
                            surface, filler_, rotate_, write);
                    });
            }
            return placed;
        }

        // Hands every site of the spread grid around this chunk to the structure type. A
        // template reaches at most a few chunks, so the neighbouring cells are the only ones
        // that can cover the chunk being generated.
        template<class ReachFn, class SurfaceFn, class BiomeFn, class Visit>
        void scan_sites(const StructureSpread& spread, std::int32_t chunk_x,
            std::int32_t chunk_z, ReachFn&& in_reach, std::int32_t sea_level,
            SurfaceFn&& surface, BiomeFn&& biome_of, Visit&& visit) const {
            const std::int32_t base_x = spread_cell(chunk_x, spread.spacing);
            const std::int32_t base_z = spread_cell(chunk_z, spread.spacing);
            for (std::int32_t gz = base_z - 2; gz <= base_z + 2; ++gz) {
                for (std::int32_t gx = base_x - 2; gx <= base_x + 2; ++gx) {
                    const StructureSite site = spread_site(seed_, spread, gx, gz);
                    if (!site.valid || !in_reach(site.chunk_x, site.chunk_z)) {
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

        // A plan is the same for every chunk its pieces reach, and assembling one walks the
        // pools of the structure again; a village asks for its plan from the twenty odd chunks
        // its pieces can touch. The cache is per thread and holds the plan itself, because the
        // pieces of a plan point into the assembly it carries.
        struct PlanCache {
            // The working set is one plan per site of the four grid cells a chunk can see, per
            // structure set: a few dozen entries, so eight times that is plenty.
            static constexpr std::size_t kSlots = 256;

            struct Slot {
                const void* owner = nullptr;
                const void* type = nullptr;
                std::uint64_t seed = 0;
                std::int32_t chunk_x = 0;
                std::int32_t chunk_z = 0;
                bool valid = false;
                std::shared_ptr<const StructurePlan> plan;
            };

            Slot slots[kSlots]{};
        };

        static PlanCache& thread_plans() {
            static thread_local PlanCache cache;
            return cache;
        }

        template<class Type>
        const StructurePlan& cached_plan(const Type& type, const SiteQuery& site) const {
            const std::uint64_t key = terrain::detail::hash64(
                static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&type)) ^
                seed_ * 0x9E3779B97F4A7C15ull ^
                (static_cast<std::uint64_t>(static_cast<std::uint32_t>(site.chunk_x)) << 32) ^
                static_cast<std::uint32_t>(site.chunk_z));
            PlanCache& cache = thread_plans();
            PlanCache::Slot& slot =
                cache.slots[static_cast<std::size_t>(key) & (PlanCache::kSlots - 1)];
            if (slot.valid && slot.owner == this && slot.type == &type &&
                slot.seed == seed_ && slot.chunk_x == site.chunk_x &&
                slot.chunk_z == site.chunk_z) {
                return *slot.plan;
            }
            slot.owner = this;
            slot.type = &type;
            slot.seed = seed_;
            slot.chunk_x = site.chunk_x;
            slot.chunk_z = site.chunk_z;
            slot.valid = true;
            slot.plan = std::make_shared<const StructurePlan>(type.plan(site));
            return *slot.plan;
        }

        std::uint64_t seed_ = 0;
        std::vector<RuinedPortalType> portals_;
        std::vector<ShipwreckType> wrecks_;
        std::vector<JigsawStructureType> jigsaws_;
        StateRotator rotate_;
        std::int32_t filler_ = 0;
    };

} // namespace terila::world::worldgen
