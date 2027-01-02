#pragma once

// The structures Terila builds. The runner below walks the spread grid of every structure
// set and asks the type of the member picked for that site what stands there. How often a
// set places, how far apart and where its set members sit come from the data; the plan of a
// site is kept for the chunks its pieces reach, and the terrain adaptation of the chosen
// pieces becomes the beardifier of the chunk before the density field is sampled.

#include "data/input_store.hpp"
#include "log/logger.hpp"
#include "world/terrain_biomes.hpp"
#include "world/terrain_noise.hpp"
#include "world/worldgen/beardifier.hpp"
#include "world/worldgen/cache_config.hpp"
#include "world/worldgen/structures/catalog.hpp"
#include "world/worldgen/structures/placement.hpp"
#include "world/worldgen/structures/site.hpp"
#include "world/worldgen/structures/template.hpp"
#include "world/dimension_kind.hpp"
#include "world/worldgen/structures/types/buried_treasure.hpp"
#include "world/worldgen/structures/types/desert_pyramid.hpp"
#include "world/worldgen/structures/types/igloo.hpp"
#include "world/worldgen/structures/types/jungle_temple.hpp"
#include "world/worldgen/structures/types/jigsaw_structure.hpp"
#include "world/worldgen/structures/types/nether_fossil.hpp"
#include "world/worldgen/structures/types/ocean_ruin.hpp"
#include "world/worldgen/structures/types/ruined_portal.hpp"
#include "world/worldgen/structures/types/shipwreck.hpp"
#include "world/worldgen/structures/types/swamp_hut.hpp"
#include "world/worldgen/structures/writer.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace terila::world::worldgen {

    enum class StructureKindType { RuinedPortal, Shipwreck };

    struct StructureKind {
        std::string id;
        std::string set_id;
        StructureKindType type = StructureKindType::RuinedPortal;
        std::vector<std::string> templates;
        bool underwater = false;
    };

    // The whole-template structures: ruined portals and the two shipwreck families.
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
        for (const char* hull : { "with_mast", "upsidedown_full", "upsidedown_fronthalf",
                 "upsidedown_backhalf", "sideways_full", "sideways_fronthalf",
                 "sideways_backhalf", "rightsideup_full", "rightsideup_fronthalf",
                 "rightsideup_backhalf", "with_mast_degraded", "upsidedown_full_degraded",
                 "upsidedown_fronthalf_degraded", "upsidedown_backhalf_degraded",
                 "sideways_full_degraded", "sideways_fronthalf_degraded",
                 "sideways_backhalf_degraded", "rightsideup_full_degraded",
                 "rightsideup_fronthalf_degraded", "rightsideup_backhalf_degraded" }) {
            wreck.templates.push_back(std::string("minecraft:shipwreck/") + hull);
        }

        StructureKind beached = wreck;
        beached.id = "minecraft:shipwreck_beached";
        beached.underwater = false;
        beached.templates.clear();
        for (const char* hull : { "with_mast", "sideways_full", "sideways_fronthalf",
                 "sideways_backhalf", "rightsideup_full", "rightsideup_fronthalf",
                 "rightsideup_backhalf", "with_mast_degraded", "rightsideup_full_degraded",
                 "rightsideup_fronthalf_degraded", "rightsideup_backhalf_degraded" }) {
            beached.templates.push_back(std::string("minecraft:shipwreck/") + hull);
        }

        std::vector<StructureKind> kinds;
        kinds.push_back(std::move(portal));
        kinds.push_back(std::move(wreck));
        kinds.push_back(std::move(beached));
        return kinds;
    }

    // The pieces chosen for the chunk being generated, with the templates of their plans
    // kept alive and the beardifier their terrain adaptation builds.
    struct CollectedStructures {
        std::vector<std::shared_ptr<const StructurePlan>> keep_alive;
        std::vector<PieceView> pieces;
        Beardifier beard;
    };

    class Structures {
    public:
        bool init(std::uint64_t seed, const terrain::IdResolver& block,
            const std::function<int(std::string_view)>& biome_id, std::vector<StructureKind> kinds,
            const StateTextResolver& state = {}, const StateRotator& rotate = {},
            bool include_jigsaw = true, DimensionKind dimension = DimensionKind::Overworld) {
            seed_ = seed;
            // A cached plan belongs to one runner only: a later runner can get the same
            // address on the stack and in the heap, and must not read an old plan.
            static std::atomic<std::uint64_t> next_instance{ 1 };
            instance_id_ = next_instance.fetch_add(1, std::memory_order_relaxed);
            portals_.clear();
            wrecks_.clear();
            jigsaws_.clear();
            igloos_.clear();
            ocean_ruins_.clear();
            swamp_huts_.clear();
            buried_treasures_.clear();
            nether_fossils_.clear();
            desert_pyramids_.clear();
            jungle_temples_.clear();
            members_.clear();
            rotate_ = rotate;

            const StateTextResolver resolve = state ? state : StateTextResolver([block](std::string_view text) {
                const std::size_t bracket = text.find('[');
                const std::string_view name =
                    bracket == std::string_view::npos ? text : text.substr(0, bracket);
                const auto id = block(name);
                return id ? *id : 0;
            });

            auto member_weight = [](const std::string& set_id, const std::string& id) {
                const auto set = structure_set_members().find(set_id);
                if (set != structure_set_members().end()) {
                    for (const StructureSetMember& member : set->second) {
                        if (member.id == id) {
                            return member.weight;
                        }
                    }
                }
                return 1;
            };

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
                if (biomes.empty()) {
                    // No resolved biome means either the data names biomes this build
                    // does not know or the structure has no biome list at all; either
                    // way an empty set must not fall through to "every biome".
                    LOG_WARN(Chunk, "worldgen: no biome of {} resolves, the structure is "
                        "left out", kind.id);
                    continue;
                }
                const int weight = member_weight(kind.set_id, kind.id);
                switch (kind.type) {
                    case StructureKindType::RuinedPortal:
                        portals_.emplace_back(spread, std::move(shapes), std::move(biomes));
                        members_.push_back(MemberRef{ kind.id, kind.set_id, weight,
                            MemberRef::Kind::Portal, portals_.size() - 1 });
                        break;
                    case StructureKindType::Shipwreck:
                        wrecks_.emplace_back(spread, kind.underwater, std::move(shapes),
                            std::move(biomes));
                        members_.push_back(MemberRef{ kind.id, kind.set_id, weight,
                            MemberRef::Kind::Wreck, wrecks_.size() - 1 });
                        break;
                }
            }

            for (const JigsawSpec& spec : include_jigsaw ? jigsaw_specs()
                                                         : std::vector<JigsawSpec>{}) {
                // The bastion is the one jigsaw structure of the nether; the overworld
                // keeps every other jigsaw structure and the end keeps none.
                const bool bastion = spec.id == "minecraft:bastion_remnant";
                if ((dimension == DimensionKind::Overworld && bastion) ||
                    (dimension == DimensionKind::Nether && !bastion) ||
                    dimension == DimensionKind::End) {
                    continue;
                }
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
                if (biomes.empty()) {
                    LOG_WARN(Chunk, "worldgen: no biome of {} resolves, the structure is "
                        "left out", spec.id);
                    continue;
                }
                jigsaws_.emplace_back(spec, spread, std::move(biomes), resolve, rotate_);
                members_.push_back(MemberRef{ spec.id, spec.set_id,
                    member_weight(spec.set_id, spec.id), MemberRef::Kind::Jigsaw,
                    jigsaws_.size() - 1 });
            }

            for (const TemplateStructureSpec& spec :
                include_jigsaw ? template_structure_specs()
                               : std::vector<TemplateStructureSpec>{}) {
                const bool nether_type = spec.type == "minecraft:nether_fossil";
                if ((dimension == DimensionKind::Nether) != nether_type ||
                    dimension == DimensionKind::End) {
                    continue;
                }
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
                if (biomes.empty()) {
                    LOG_WARN(Chunk, "worldgen: no biome of {} resolves, the structure is "
                        "left out", spec.id);
                    continue;
                }
                const int weight = member_weight(spec.set_id, spec.id);
                if (spec.type == "minecraft:igloo") {
                    igloos_.emplace_back(spread, std::move(biomes), resolve);
                    if (igloos_.back().loaded()) {
                        members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                            MemberRef::Kind::Igloo, igloos_.size() - 1 });
                    }
                    else {
                        igloos_.pop_back();
                    }
                }
                else if (spec.type == "minecraft:ocean_ruin") {
                    ocean_ruins_.emplace_back(spread, std::move(biomes), resolve, spec.cold,
                        spec.large_probability, spec.cluster_probability);
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::OceanRuin, ocean_ruins_.size() - 1 });
                }
                else if (spec.type == "minecraft:swamp_hut") {
                    swamp_huts_.emplace_back(spread, std::move(biomes), resolve);
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::SwampHut, swamp_huts_.size() - 1 });
                }
                else if (spec.type == "minecraft:buried_treasure") {
                    buried_treasures_.emplace_back(spread, std::move(biomes), resolve);
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::BuriedTreasure, buried_treasures_.size() - 1 });
                }
                else if (spec.type == "minecraft:nether_fossil") {
                    nether_fossils_.emplace_back(spread, std::move(biomes), resolve,
                        spec.has_height ? spec.height_min_kind : std::string("above_bottom"),
                        spec.height_min_value,
                        spec.has_height ? spec.height_max_kind : std::string("above_bottom"),
                        spec.height_max_value,
                        terrain_adaptation_from(spec.terrain_adaptation));
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::NetherFossil, nether_fossils_.size() - 1 });
                }
                else if (spec.type == "minecraft:desert_pyramid") {
                    desert_pyramids_.emplace_back(spread, std::move(biomes), resolve);
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::DesertPyramid, desert_pyramids_.size() - 1 });
                }
                else if (spec.type == "minecraft:jungle_temple") {
                    jungle_temples_.emplace_back(spread, std::move(biomes), resolve);
                    members_.push_back(MemberRef{ spec.id, spec.set_id, weight,
                        MemberRef::Kind::JungleTemple, jungle_temples_.size() - 1 });
                }
            }
            return !portals_.empty() || !wrecks_.empty() || !jigsaws_.empty() ||
                !igloos_.empty() || !ocean_ruins_.empty() || !swamp_huts_.empty() ||
                !buried_treasures_.empty() || !nether_fossils_.empty() ||
                !desert_pyramids_.empty() || !jungle_temples_.empty();
        }

        bool empty() const {
            return portals_.empty() && wrecks_.empty() && jigsaws_.empty() &&
                igloos_.empty() && ocean_ruins_.empty() && swamp_huts_.empty() &&
                buried_treasures_.empty() && nether_fossils_.empty() &&
                desert_pyramids_.empty() && jungle_temples_.empty();
        }

        // Collects every structure of this chunk and builds the beardifier of the terrain
        // adaptation. The caller sets the beardifier on the density context before sampling
        // the chunk grid, then writes the collected pieces after the terrain is filled.
        template<class SurfaceFn, class BiomeFn>
        CollectedStructures collect(std::int32_t chunk_x, std::int32_t chunk_z,
            std::int32_t sea_level, SurfaceFn&& surface, BiomeFn&& biome_of,
            std::function<std::int32_t(std::int32_t, int, std::int32_t)> state_at = {},
            std::int32_t world_min_y = -64, std::int32_t world_top_y = 320) const {
            CollectedStructures collected;
            if (members_.empty()) {
                return collected;
            }

            struct SetView {
                std::string id;
                StructureSpread spread;
                std::vector<const MemberRef*> members;
                std::int32_t reach = 0;
            };
            std::vector<SetView> sets;
            for (const MemberRef& member : members_) {
                auto found = std::find_if(sets.begin(), sets.end(),
                    [&member](const SetView& set) { return set.id == member.set_id; });
                if (found == sets.end()) {
                    SetView view;
                    view.id = member.set_id;
                    view.spread = spread_of_set(member.set_id);
                    sets.push_back(std::move(view));
                    found = sets.end() - 1;
                }
                found->members.push_back(&member);
            }
            for (SetView& set : sets) {
                for (const MemberRef* member : set.members) {
                    set.reach = std::max(set.reach, member_reach(*member));
                }
            }
            std::sort(sets.begin(), sets.end(),
                [](const SetView& a, const SetView& b) { return a.id < b.id; });

            for (const SetView& set : sets) {
                const StructureSpread& spread = set.spread;
                if (spread.spacing <= 0) {
                    continue;
                }
                const std::int32_t base_x = spread_cell(chunk_x, spread.spacing);
                const std::int32_t base_z = spread_cell(chunk_z, spread.spacing);
                for (std::int32_t gz = base_z - 2; gz <= base_z + 2; ++gz) {
                    for (std::int32_t gx = base_x - 2; gx <= base_x + 2; ++gx) {
                        const StructureSite site = spread_site(seed_, spread, gx, gz);
                        if (!site.valid) {
                            continue;
                        }
                        if (std::abs(site.chunk_x - chunk_x) > set.reach ||
                            std::abs(site.chunk_z - chunk_z) > set.reach) {
                            continue;
                        }
                        if (!spread_frequency_allows(spread, seed_, site.chunk_x,
                                site.chunk_z)) {
                            continue;
                        }
                        if (excluded_by(spread, site.chunk_x, site.chunk_z)) {
                            continue;
                        }
                        SiteQuery query;
                        query.seed = seed_;
                        query.chunk_x = site.chunk_x;
                        query.chunk_z = site.chunk_z;
                        query.centre_x = site.chunk_x * 16 + 8;
                        query.centre_z = site.chunk_z * 16 + 8;
                        query.origin_x = site.chunk_x * 16;
                        query.origin_z = site.chunk_z * 16;
                        query.sea_level = sea_level;
                        query.ground = surface(query.centre_x, query.centre_z);
                        query.biome = biome_of(query.centre_x, query.centre_z);
                        query.terrain_top = [&surface](std::int32_t x, std::int32_t z) {
                            return surface(x, z);
                        };
                        query.world_surface_first_free =
                            [&surface, sea_level](std::int32_t x, std::int32_t z) {
                                return std::max(surface(x, z) + 1, sea_level);
                            };
                        query.ocean_floor_first_free =
                            [&surface](std::int32_t x, std::int32_t z) {
                                return surface(x, z) + 1;
                            };
                        query.world_surface_top =
                            [&query](std::int32_t x, std::int32_t z) {
                                return query.world_surface_first_free(x, z) - 1;
                            };
                        query.state_at = state_at;
                        query.world_min_y = world_min_y;
                        query.world_top_y = world_top_y;

                        // The set draws one member, weighted, from its own random stream;
                        // a member whose biomes reject the site hands the draw back.
                        const MemberRef* chosen = nullptr;
                        const std::size_t count = set.members.size();
                        if (count == 1) {
                            if (member_wants(*set.members[0], query)) {
                                chosen = set.members[0];
                            }
                        }
                        else {
                            LegacyRandom random;
                            random.set_large_feature_seed(static_cast<std::int64_t>(seed_),
                                site.chunk_x, site.chunk_z);
                            int total = 0;
                            for (const MemberRef* member : set.members) {
                                total += std::max(1, member->weight);
                            }
                            std::vector<bool> tried(count, false);
                            for (std::size_t attempt = 0; attempt < count; ++attempt) {
                                int pick = random.next_int(total);
                                std::size_t index = 0;
                                for (std::size_t i = 0; i < count; ++i) {
                                    if (tried[i]) {
                                        continue;
                                    }
                                    pick -= std::max(1, set.members[i]->weight);
                                    if (pick < 0) {
                                        index = i;
                                        break;
                                    }
                                }
                                tried[index] = true;
                                if (member_wants(*set.members[index], query)) {
                                    chosen = set.members[index];
                                    break;
                                }
                            }
                        }
                        if (chosen == nullptr) {
                            continue;
                        }
                        const StructurePlan& plan = cached_plan(*chosen, query);
                        if (!plan_reaches_chunk(plan.pieces, chunk_x, chunk_z)) {
                            continue;
                        }
                        collected.keep_alive.push_back(plan_shared(*chosen, query));
                        for (const PieceView& piece : plan.pieces) {
                            collected.pieces.push_back(piece);
                            if (!piece.terrain_matching) {
                                collected.beard.add_rigid(piece_box(piece),
                                    static_cast<int>(member_adaptation(*chosen)),
                                    piece.ground_delta);
                            }
                            for (const PieceJunction& junction : piece.junctions) {
                                Beardifier::Junction converted;
                                converted.source_x = junction.source_x;
                                converted.source_ground_y = junction.source_ground_y;
                                converted.source_z = junction.source_z;
                                converted.delta_y = junction.delta_y;
                                converted.target_rigid = junction.target_rigid;
                                collected.beard.add_junction(converted);
                            }
                        }
                    }
                }
            }
            collected.beard.finish();
            return collected;
        }

        template<class SurfaceFn, class Write>
        int write(const CollectedStructures& collected, std::int32_t chunk_x,
            std::int32_t chunk_z, SurfaceFn&& surface, Write&& write_fn) const {
            return write_plan(collected.pieces, TerrainAdaptation::None, chunk_x, chunk_z,
                surface, 0, rotate_, write_fn);
        }

        // Writes every structure that reaches into the chunk. Kept for callers that generate
        // terrain without a beardifier pass.
        template<class SurfaceFn, class BiomeFn, class Write>
        int apply(std::int32_t chunk_x, std::int32_t chunk_z, std::int32_t sea_level,
            SurfaceFn&& surface, BiomeFn&& biome_of, Write&& write) const {
            CollectedStructures collected =
                collect(chunk_x, chunk_z, sea_level, surface, biome_of);
            return this->write(collected, chunk_x, chunk_z, surface, write);
        }

        // The jigsaw and whole-template types, exposed for tests that pin one type.
        const std::vector<RuinedPortalType>& portals() const { return portals_; }
        const std::vector<ShipwreckType>& wrecks() const { return wrecks_; }
        const std::vector<JigsawStructureType>& jigsaws() const { return jigsaws_; }
        const std::vector<IglooType>& igloos() const { return igloos_; }
        const std::vector<OceanRuinType>& ocean_ruins() const { return ocean_ruins_; }
        const std::vector<SwampHutType>& swamp_huts() const { return swamp_huts_; }
        const std::vector<BuriedTreasureType>& buried_treasures() const {
            return buried_treasures_;
        }
        const std::vector<NetherFossilType>& nether_fossils() const {
            return nether_fossils_;
        }
        const std::vector<DesertPyramidType>& desert_pyramids() const {
            return desert_pyramids_;
        }
        const std::vector<JungleTempleType>& jungle_temples() const {
            return jungle_temples_;
        }

    private:
        struct MemberRef {
            enum class Kind {
                Portal,
                Wreck,
                Jigsaw,
                Igloo,
                OceanRuin,
                SwampHut,
                BuriedTreasure,
                NetherFossil,
                DesertPyramid,
                JungleTemple
            };
            std::string id;
            std::string set_id;
            int weight = 1;
            Kind kind = Kind::Jigsaw;
            std::size_t index = 0;
        };

        std::int32_t member_reach(const MemberRef& member) const {
            switch (member.kind) {
                case MemberRef::Kind::Portal: return portals_[member.index].reach_chunks();
                case MemberRef::Kind::Wreck: return wrecks_[member.index].reach_chunks();
                case MemberRef::Kind::Jigsaw: return jigsaws_[member.index].reach_chunks();
                case MemberRef::Kind::Igloo: return igloos_[member.index].reach_chunks();
                case MemberRef::Kind::OceanRuin: return ocean_ruins_[member.index].reach_chunks();
                case MemberRef::Kind::SwampHut: return swamp_huts_[member.index].reach_chunks();
                case MemberRef::Kind::BuriedTreasure:
                    return buried_treasures_[member.index].reach_chunks();
                case MemberRef::Kind::NetherFossil:
                    return nether_fossils_[member.index].reach_chunks();
                case MemberRef::Kind::DesertPyramid:
                    return desert_pyramids_[member.index].reach_chunks();
                case MemberRef::Kind::JungleTemple:
                    return jungle_temples_[member.index].reach_chunks();
            }
            return 0;
        }

        TerrainAdaptation member_adaptation(const MemberRef& member) const {
            switch (member.kind) {
                case MemberRef::Kind::Portal: return portals_[member.index].adaptation();
                case MemberRef::Kind::Wreck: return wrecks_[member.index].adaptation();
                case MemberRef::Kind::Jigsaw: return jigsaws_[member.index].adaptation();
                case MemberRef::Kind::Igloo: return igloos_[member.index].adaptation();
                case MemberRef::Kind::OceanRuin: return ocean_ruins_[member.index].adaptation();
                case MemberRef::Kind::SwampHut: return swamp_huts_[member.index].adaptation();
                case MemberRef::Kind::BuriedTreasure:
                    return buried_treasures_[member.index].adaptation();
                case MemberRef::Kind::NetherFossil:
                    return nether_fossils_[member.index].adaptation();
                case MemberRef::Kind::DesertPyramid:
                    return desert_pyramids_[member.index].adaptation();
                case MemberRef::Kind::JungleTemple:
                    return jungle_temples_[member.index].adaptation();
            }
            return TerrainAdaptation::None;
        }

        bool member_wants(const MemberRef& member, const SiteQuery& site) const {
            switch (member.kind) {
                case MemberRef::Kind::Portal: return portals_[member.index].wants(site);
                case MemberRef::Kind::Wreck: return wrecks_[member.index].wants(site);
                case MemberRef::Kind::Jigsaw: return jigsaws_[member.index].wants(site);
                case MemberRef::Kind::Igloo: return igloos_[member.index].wants(site);
                case MemberRef::Kind::OceanRuin: return ocean_ruins_[member.index].wants(site);
                case MemberRef::Kind::SwampHut: return swamp_huts_[member.index].wants(site);
                case MemberRef::Kind::BuriedTreasure:
                    return buried_treasures_[member.index].wants(site);
                case MemberRef::Kind::NetherFossil:
                    return nether_fossils_[member.index].wants(site);
                case MemberRef::Kind::DesertPyramid:
                    return desert_pyramids_[member.index].wants(site);
                case MemberRef::Kind::JungleTemple:
                    return jungle_temples_[member.index].wants(site);
            }
            return false;
        }

        bool excluded_by(const StructureSpread& spread, std::int32_t chunk_x,
            std::int32_t chunk_z) const {
            if (!spread.has_exclusion || spread.exclusion_range <= 0 ||
                spread.exclusion_set.empty()) {
                return false;
            }
            const StructureSpread other = spread_of_set(spread.exclusion_set);
            if (other.spacing <= 0) {
                return false;
            }
            const int range = spread.exclusion_range;
            const std::int32_t gx0 = floor_div(chunk_x - range, other.spacing);
            const std::int32_t gx1 = floor_div(chunk_x + range, other.spacing);
            const std::int32_t gz0 = floor_div(chunk_z - range, other.spacing);
            const std::int32_t gz1 = floor_div(chunk_z + range, other.spacing);
            for (std::int32_t gz = gz0; gz <= gz1; ++gz) {
                for (std::int32_t gx = gx0; gx <= gx1; ++gx) {
                    const StructureSite other_site = spread_site(seed_, other, gx, gz);
                    if (!other_site.valid) {
                        continue;
                    }
                    if (std::abs(other_site.chunk_x - chunk_x) <= range &&
                        std::abs(other_site.chunk_z - chunk_z) <= range) {
                        return true;
                    }
                }
            }
            return false;
        }

        StructurePlan make_plan(const MemberRef& member, const SiteQuery& site) const {
            switch (member.kind) {
                case MemberRef::Kind::Portal: return portals_[member.index].plan(site);
                case MemberRef::Kind::Wreck: return wrecks_[member.index].plan(site);
                case MemberRef::Kind::Jigsaw: return jigsaws_[member.index].plan(site);
                case MemberRef::Kind::Igloo: return igloos_[member.index].plan(site);
                case MemberRef::Kind::OceanRuin: return ocean_ruins_[member.index].plan(site);
                case MemberRef::Kind::SwampHut: return swamp_huts_[member.index].plan(site);
                case MemberRef::Kind::BuriedTreasure:
                    return buried_treasures_[member.index].plan(site);
                case MemberRef::Kind::NetherFossil:
                    return nether_fossils_[member.index].plan(site);
                case MemberRef::Kind::DesertPyramid:
                    return desert_pyramids_[member.index].plan(site);
                case MemberRef::Kind::JungleTemple:
                    return jungle_temples_[member.index].plan(site);
            }
            return StructurePlan{};
        }

        struct PlanCache {
            struct Slot {
                const void* owner = nullptr;
                const void* member = nullptr;
                std::uint64_t instance = 0;
                std::uint64_t seed = 0;
                std::int32_t chunk_x = 0;
                std::int32_t chunk_z = 0;
                bool valid = false;
                std::shared_ptr<const StructurePlan> plan;
            };
            std::vector<Slot> slots;
        };

        static PlanCache& thread_plans() {
            static thread_local PlanCache cache;
            return cache;
        }

        std::shared_ptr<const StructurePlan> plan_shared(const MemberRef& member,
            const SiteQuery& site) const {
            PlanCache& cache = thread_plans();
            const std::size_t wanted = cache_config().structure_plan_slots;
            if (cache.slots.size() != wanted) {
                cache.slots.assign(wanted, PlanCache::Slot{});
            }
            const std::size_t hash =
                (reinterpret_cast<std::uintptr_t>(&member) >> 4) ^
                (static_cast<std::size_t>(site.chunk_x) * 73856093u) ^
                (static_cast<std::size_t>(site.chunk_z) * 19349663u);
            PlanCache::Slot& slot = cache.slots[hash & (cache.slots.size() - 1)];
            if (slot.valid && slot.owner == this && slot.instance == instance_id_ &&
                slot.member == &member && slot.seed == seed_ &&
                slot.chunk_x == site.chunk_x && slot.chunk_z == site.chunk_z) {
                return slot.plan;
            }
            slot.owner = this;
            slot.instance = instance_id_;
            slot.member = &member;
            slot.seed = seed_;
            slot.chunk_x = site.chunk_x;
            slot.chunk_z = site.chunk_z;
            slot.valid = true;
            slot.plan = std::make_shared<const StructurePlan>(make_plan(member, site));
            return slot.plan;
        }

        const StructurePlan& cached_plan(const MemberRef& member, const SiteQuery& site) const {
            return *plan_shared(member, site);
        }

        std::uint64_t seed_ = 0;
        std::uint64_t instance_id_ = 0;
        std::vector<RuinedPortalType> portals_;
        std::vector<ShipwreckType> wrecks_;
        std::vector<JigsawStructureType> jigsaws_;
        std::vector<IglooType> igloos_;
        std::vector<OceanRuinType> ocean_ruins_;
        std::vector<SwampHutType> swamp_huts_;
        std::vector<BuriedTreasureType> buried_treasures_;
        std::vector<NetherFossilType> nether_fossils_;
        std::vector<DesertPyramidType> desert_pyramids_;
        std::vector<JungleTempleType> jungle_temples_;
        std::vector<MemberRef> members_;
        StateRotator rotate_;
    };

} // namespace terila::world::worldgen
