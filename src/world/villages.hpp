#pragma once

// Villages: the server-side record of where the villagers live. A village is not a
// structure piece — it is the cluster of points of interest the worldgen left behind:
// beds (a villager's home), a bell (the meeting point) and job-site blocks (the claim a
// profession hangs off, see the job-site issue). Freshly generated chunks are scanned on
// the chunk workers and folded into clusters here; the main thread tops the village up
// with villagers as players approach, and the whole record round-trips through
// villages.nbt beside the world.

#include "world/block_world.hpp"
#include "world/chunk.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace terila::world {

    // One workstation a profession can claim; the profession name is the villager
    // profession registry id ("minecraft:armorer" and friends). `claimed` reports
    // whether a living villager already holds it.
    struct VillageJobSite {
        BlockPos pos;
        std::string profession;
        bool claimed = false;
    };

    // What a caller needs to know about a village: where it meets, where its people sleep
    // and which workstations it has. Returned by value so a merge mid-tick cannot
    // invalidate what a trade or a schedule step is holding.
    struct VillageInfo {
        std::int32_t id = 0;
        BlockPos meeting{};          // the bell, or the beds' centre when none was found
        bool has_meeting_point = false;
        BlockPos center{};           // the beds' centre, always known
        std::vector<BlockPos> beds;
        std::vector<VillageJobSite> job_sites;
        std::size_t villagers = 0;   // villagers the village has already been given
    };

    // A position a villager should be spawned at, drained by the main thread.
    struct VillageSpawn {
        double x = 0.0;
        double z = 0.0;
        std::int32_t village = 0;
    };

    class VillageBook {
    public:
        static VillageBook& shared();

        // The scan tables, built once at startup from the registries: every interesting
        // block state id mapped to what it means for a village.
        void configure(std::unordered_set<std::int32_t> bed_states,
            std::unordered_map<std::int32_t, std::string> job_site_states,
            std::unordered_set<std::int32_t> bell_states);

        // Folds one freshly generated overworld chunk into the POI set. Runs on the chunk
        // workers, so it takes the lock itself; chunks that only came back from the region
        // store are never passed here — their POIs were recorded when they generated.
        void note_chunk(const Chunk& chunk);

        // Main thread, once per tick: villages near a player are topped up to their
        // population and the spawn positions are queued for take_spawn_requests(). The
        // callback answers whether a position is close enough to a player to bother.
        void top_up(const std::function<bool(double x, double z)>& player_near,
            std::mt19937& rng);

        std::vector<VillageSpawn> take_spawn_requests();

        // The village a position belongs to, or nothing. `radius` is measured from the
        // village centre.
        std::optional<VillageInfo> village_near(double x, double z, double radius) const;
        std::optional<VillageInfo> village_by_id(std::int32_t id) const;

        // What a successful job-site claim hands back: the profession and where it is.
        struct JobClaim {
            std::string profession;
            BlockPos pos;
        };

        // Job-site claiming: the free workstation nearest (x, z) in the village is held
        // for `owner` (a villager uuid, so the claim survives a restart) and what it
        // grants is returned. `profession` narrows the claim to sites of that career —
        // an armorer only takes the blast furnace, not the first free bench. Nothing
        // comes back when no matching site is free.
        std::optional<JobClaim> claim_job_site(std::int32_t village_id, double x,
            double z, const std::array<std::uint8_t, 16>& owner,
            std::string_view profession = {});
        // The same for beds: the nearest unclaimed bed becomes the villager's home.
        std::optional<BlockPos> claim_bed(std::int32_t village_id, double x, double z,
            const std::array<std::uint8_t, 16>& owner);
        // Frees every point of interest `owner` held — a dead or removed villager gives
        // its home and work station back.
        void release_claims(const std::array<std::uint8_t, 16>& owner);

        // What the village thinks of a player: trades and gossip move it, and the trade
        // window reads it back through price(). Keyed by player name, per village, and
        // stored with the village record so a restart keeps the standing.
        int reputation(std::int32_t village_id, std::string_view player) const;
        void add_reputation(std::int32_t village_id, std::string_view player, int delta);

        // Counts a villager that already exists towards its village's population; called
        // once per restored villager at startup so the book does not spawn replacements
        // for people it already has.
        void note_villager(double x, double z);

        std::size_t village_count() const;

        // Drops every record; load() starts from empty anyway, and tests need a clean
        // book between cases.
        void clear();

        bool save(const std::filesystem::path& file) const;
        void load(const std::filesystem::path& file);

    private:
        enum class PoiKind : std::uint8_t { Bed, Bell, JobSite };

        struct Poi {
            BlockPos pos;
            PoiKind kind = PoiKind::Bed;
            std::string profession;   // job sites only: the claimable profession
            std::int32_t village = -1; // index into villages_
            // The uuid of the villager holding this site; all zero means unclaimed.
            std::array<std::uint8_t, 16> claimed_by{};
        };

        struct Village {
            std::int32_t id = 0;
            std::vector<std::size_t> pois; // indices into pois_
            std::size_t spawned = 0;       // villagers given to this village so far
            bool merged = false;
            std::int32_t merged_into = -1;
            // Cached for top_up; recomputed whenever a POI lands.
            double center_x = 0.0;
            double center_z = 0.0;
            // player name -> reputation; merges fold the maps together.
            std::unordered_map<std::string, int> reputations;
        };

        void add_poi(BlockPos pos, PoiKind kind, std::string profession);
        std::int32_t index_of_id(std::int32_t id) const;
        std::int32_t resolve(std::int32_t village) const;
        void refresh_center(std::int32_t village);
        std::size_t bed_count(std::int32_t village) const;
        VillageInfo snapshot(std::int32_t village) const;

        mutable std::mutex mutex_;
        std::unordered_set<std::int32_t> bed_states_;
        std::unordered_map<std::int32_t, std::string> job_site_states_;
        std::unordered_set<std::int32_t> bell_states_;
        // Every state id any of the tables above can produce: a section whose palette
        // holds none of them cannot contain a POI and is skipped without a block read.
        std::unordered_set<std::int32_t> interesting_states_;

        std::unordered_set<std::uint64_t> scanned_chunks_;
        std::set<std::array<std::int32_t, 3>> poi_keys_;
        std::vector<Poi> pois_;
        std::vector<Village> villages_;
        std::vector<VillageSpawn> pending_spawns_;
        std::int32_t next_village_id_ = 1;
    };

} // namespace terila::world
