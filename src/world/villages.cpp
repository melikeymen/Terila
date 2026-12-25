#include "world/villages.hpp"

#include "log/logger.hpp"
#include "nbt/nbt_codec.hpp"
#include "nbt/nbt_value.hpp"
#include "world/player_data.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <system_error>

namespace terila::world {

    namespace {

        // Two points of interest belong to the same village while they sit within this
        // distance of each other; the chain closes over a whole street, while two
        // villages the structure spacing keeps apart never touch.
        constexpr double kLinkDistance = 96.0;
        constexpr double kLinkDistanceSq = kLinkDistance * kLinkDistance;

        // A village earns villagers roughly one per two beds, like the houses the beds
        // came from, bounded so a hamlet is not a crowd and a city is not a mob cap.
        constexpr std::size_t kMinVillagers = 2;
        constexpr std::size_t kMaxVillagers = 20;

        // Spawned villagers appear within this radius of the village centre; far enough
        // to look scattered, close enough that they are standing in the village.
        constexpr double kSpawnRadius = 18.0;

        // A restored villager still counts for its village while it stands this close to
        // the centre; wanderers beyond it simply do not hold a place in the count.
        constexpr double kVillageRadius = 160.0;

        std::uint64_t chunk_key(std::int32_t cx, std::int32_t cz) {
            return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
                static_cast<std::uint32_t>(cz);
        }

        std::array<std::int32_t, 3> pos_key(const BlockPos& pos) {
            return { pos.x, pos.y, pos.z };
        }

        double distance_sq(double ax, double az, double bx, double bz) {
            const double dx = ax - bx;
            const double dz = az - bz;
            return dx * dx + dz * dz;
        }

        nbt::NbtValue pos_list(const BlockPos& pos) {
            // Doubles, like the player files: the reader's number helper only accepts
            // real tags, so an int32 triple would come back as zeroes.
            return nbt::NbtValue(nbt::NbtList{
                nbt::NbtValue(static_cast<double>(pos.x)),
                nbt::NbtValue(static_cast<double>(pos.y)),
                nbt::NbtValue(static_cast<double>(pos.z)) });
        }

        BlockPos read_pos(const nbt::NbtValue* value) {
            BlockPos pos;
            const auto numbers = players::detail::numbers_of(value);
            if (numbers.size() == 3) {
                pos.x = static_cast<std::int32_t>(numbers[0]);
                pos.y = static_cast<std::int32_t>(numbers[1]);
                pos.z = static_cast<std::int32_t>(numbers[2]);
            }
            return pos;
        }

    } // namespace

    VillageBook& VillageBook::shared() {
        static VillageBook book;
        return book;
    }

    void VillageBook::configure(
        std::unordered_set<std::int32_t> bed_states,
        std::unordered_map<std::int32_t, std::string> job_site_states,
        std::unordered_set<std::int32_t> bell_states) {
        std::lock_guard lock(mutex_);
        bed_states_ = std::move(bed_states);
        job_site_states_ = std::move(job_site_states);
        bell_states_ = std::move(bell_states);
        interesting_states_.clear();
        interesting_states_.insert(bed_states_.begin(), bed_states_.end());
        interesting_states_.insert(bell_states_.begin(), bell_states_.end());
        for (const auto& [state, profession] : job_site_states_) {
            (void)profession;
            interesting_states_.insert(state);
        }
    }

    void VillageBook::note_chunk(const Chunk& chunk) {
        std::lock_guard lock(mutex_);
        if (interesting_states_.empty() ||
            !scanned_chunks_.insert(chunk_key(chunk.x, chunk.z)).second) {
            return;
        }

        const int base_x = chunk.x * 16;
        const int base_z = chunk.z * 16;
        for (std::size_t sy = 0; sy < chunk.sections.size(); ++sy) {
            const auto& section = chunk.sections[sy];

            // A section whose palette names nothing interesting cannot hold a POI, so
            // the 4096-block walk is skipped for almost every section of terrain.
            bool maybe_poi = false;
            if (section.block_bits == 0) {
                const std::int32_t only = section.block_palette.empty()
                    ? 0 : section.block_palette.front();
                maybe_poi = interesting_states_.count(only) != 0;
            }
            else if (section.block_bits < 9) {
                for (const std::int32_t state : section.block_palette) {
                    if (interesting_states_.count(state) != 0) {
                        maybe_poi = true;
                        break;
                    }
                }
            }
            else {
                maybe_poi = true; // direct states carry no palette to test
            }
            if (!maybe_poi) {
                continue;
            }

            const int base_y = chunk.min_y + static_cast<int>(sy) * 16;
            for (int i = 0; i < 4096; ++i) {
                const std::int32_t state = section_state(section, i);
                if (interesting_states_.count(state) == 0) {
                    continue;
                }
                BlockPos pos{ base_x + (i % 16), base_y + (i / 256),
                    base_z + ((i / 16) % 16) };
                if (bed_states_.count(state) != 0) {
                    add_poi(pos, PoiKind::Bed, {});
                }
                else if (bell_states_.count(state) != 0) {
                    add_poi(pos, PoiKind::Bell, {});
                }
                else if (const auto site = job_site_states_.find(state);
                    site != job_site_states_.end()) {
                    add_poi(pos, PoiKind::JobSite, site->second);
                }
            }
        }
    }

    void VillageBook::add_poi(BlockPos pos, PoiKind kind, std::string profession) {
        // Caller holds mutex_.
        const auto key = pos_key(pos);
        if (!poi_keys_.insert(key).second) {
            return; // the same block was already recorded, e.g. by a regenerated column
        }

        const std::size_t poi_index = pois_.size();
        // Villages this POI touches: every recorded POI within link distance names one,
        // and the POI joins all of them — which is also how two villages become one.
        std::vector<std::int32_t> touched;
        for (std::size_t i = 0; i < pois_.size(); ++i) {
            const Poi& other = pois_[i];
            const double dx = static_cast<double>(pos.x - other.pos.x);
            const double dy = static_cast<double>(pos.y - other.pos.y);
            const double dz = static_cast<double>(pos.z - other.pos.z);
            if (dx * dx + dy * dy + dz * dz <= kLinkDistanceSq) {
                const std::int32_t village = resolve(other.village);
                if (std::find(touched.begin(), touched.end(), village) == touched.end()) {
                    touched.push_back(village);
                }
            }
        }

        std::int32_t village_index;
        if (touched.empty()) {
            Village village;
            village.id = next_village_id_++;
            village_index = static_cast<std::int32_t>(villages_.size());
            villages_.push_back(std::move(village));
        }
        else {
            // The lowest index survives so a merge has one obvious owner.
            village_index = *std::min_element(touched.begin(), touched.end());
            for (const std::int32_t other : touched) {
                if (other == village_index || villages_[other].merged) {
                    continue;
                }
                Village& from = villages_[other];
                for (const std::size_t member : from.pois) {
                    pois_[member].village = village_index;
                    villages_[village_index].pois.push_back(member);
                }
                villages_[village_index].spawned += from.spawned;
                for (const auto& [player, value] : from.reputations) {
                    villages_[village_index].reputations[player] += value;
                }
                from.reputations.clear();
                from.spawned = 0;
                from.merged = true;
                from.merged_into = village_index;
            }
        }

        pois_.push_back(Poi{ pos, kind, std::move(profession), village_index });
        villages_[village_index].pois.push_back(poi_index);
        refresh_center(village_index);
    }

    std::int32_t VillageBook::resolve(std::int32_t village) const {
        while (village >= 0 && village < static_cast<std::int32_t>(villages_.size()) &&
            villages_[village].merged) {
            village = villages_[village].merged_into;
        }
        return village;
    }

    void VillageBook::refresh_center(std::int32_t village) {
        // Caller holds mutex_.
        Village& record = villages_[village];
        double sx = 0.0;
        double sz = 0.0;
        std::size_t beds = 0;
        for (const std::size_t index : record.pois) {
            const Poi& poi = pois_[index];
            if (poi.kind != PoiKind::Bed) {
                continue;
            }
            sx += poi.pos.x;
            sz += poi.pos.z;
            ++beds;
        }
        if (beds == 0) {
            // A cluster with no beds yet (only a bell or a workstation) centres on
            // everything it has, so spawning and queries still have an anchor.
            sx = 0.0;
            sz = 0.0;
            for (const std::size_t index : record.pois) {
                sx += pois_[index].pos.x;
                sz += pois_[index].pos.z;
            }
            beds = record.pois.size();
        }
        if (beds == 0) {
            record.center_x = record.center_z = 0.0;
            return;
        }
        record.center_x = sx / static_cast<double>(beds);
        record.center_z = sz / static_cast<double>(beds);
    }

    std::size_t VillageBook::bed_count(std::int32_t village) const {
        std::size_t count = 0;
        for (const std::size_t index : villages_[village].pois) {
            if (pois_[index].kind == PoiKind::Bed) {
                ++count;
            }
        }
        return count;
    }

    VillageInfo VillageBook::snapshot(std::int32_t village_index) const {
        // Caller holds mutex_.
        village_index = resolve(village_index);
        VillageInfo info;
        if (village_index < 0 ||
            village_index >= static_cast<std::int32_t>(villages_.size())) {
            return info;
        }
        const Village& record = villages_[village_index];
        info.id = record.id;
        info.villagers = record.spawned;
        info.center = BlockPos{ static_cast<std::int32_t>(std::lround(record.center_x)),
            0, static_cast<std::int32_t>(std::lround(record.center_z)) };

        // The meeting point is the bell nearest the centre; with no bell the village
        // still meets at its middle, which is where the schedule paths to.
        double best_distance = 0.0;
        for (const std::size_t index : record.pois) {
            const Poi& poi = pois_[index];
            switch (poi.kind) {
            case PoiKind::Bed:
                info.beds.push_back(poi.pos);
                break;
            case PoiKind::Bell: {
                const double d = distance_sq(record.center_x, record.center_z,
                    poi.pos.x, poi.pos.z);
                if (!info.has_meeting_point || d < best_distance) {
                    best_distance = d;
                    info.meeting = poi.pos;
                    info.has_meeting_point = true;
                }
                break;
            }
            case PoiKind::JobSite:
                info.job_sites.push_back(VillageJobSite{ poi.pos, poi.profession,
                    std::any_of(poi.claimed_by.begin(), poi.claimed_by.end(),
                        [](std::uint8_t byte) { return byte != 0; }) });
                break;
            }
        }
        if (!info.has_meeting_point) {
            info.meeting = info.center;
        }
        return info;
    }

    void VillageBook::top_up(const std::function<bool(double, double)>& player_near,
        std::mt19937& rng) {
        std::lock_guard lock(mutex_);
        if (interesting_states_.empty()) {
            return;
        }
        for (std::size_t index = 0; index < villages_.size(); ++index) {
            Village& record = villages_[index];
            if (record.merged || record.pois.empty()) {
                continue;
            }
            const std::size_t beds = bed_count(static_cast<std::int32_t>(index));
            if (beds == 0) {
                continue; // no homes, no village: a lone workstation is not a settlement
            }
            const std::size_t wanted = std::clamp<std::size_t>(
                (beds + 1) / 2, kMinVillagers, kMaxVillagers);
            if (record.spawned >= wanted) {
                continue;
            }
            if (!player_near(record.center_x, record.center_z)) {
                continue;
            }

            // The meeting point is where a village's people gather, so new arrivals
            // appear around it (or the centre when no bell was ever found).
            VillageInfo info = snapshot(static_cast<std::int32_t>(index));
            const double home_x = static_cast<double>(info.meeting.x);
            const double home_z = static_cast<double>(info.meeting.z);
            std::uniform_real_distribution<double> angle(0.0, 6.283185307179586);
            std::uniform_real_distribution<double> radius(2.0, kSpawnRadius);
            while (record.spawned < wanted) {
                const double a = angle(rng);
                const double r = radius(rng);
                pending_spawns_.push_back(VillageSpawn{ home_x + std::cos(a) * r,
                    home_z + std::sin(a) * r, record.id });
                ++record.spawned;
            }
        }
    }

    std::vector<VillageSpawn> VillageBook::take_spawn_requests() {
        std::lock_guard lock(mutex_);
        std::vector<VillageSpawn> out;
        out.swap(pending_spawns_);
        return out;
    }

    std::optional<VillageInfo> VillageBook::village_near(double x, double z,
        double radius) const {
        std::lock_guard lock(mutex_);
        const double radius_sq = radius * radius;
        std::int32_t best = -1;
        double best_distance = 0.0;
        for (std::size_t index = 0; index < villages_.size(); ++index) {
            const Village& record = villages_[index];
            if (record.merged || record.pois.empty()) {
                continue;
            }
            const double d = distance_sq(x, z, record.center_x, record.center_z);
            if (d <= radius_sq && (best < 0 || d < best_distance)) {
                best = static_cast<std::int32_t>(index);
                best_distance = d;
            }
        }
        if (best < 0) {
            return std::nullopt;
        }
        return snapshot(best);
    }


    std::optional<VillageInfo> VillageBook::village_by_id(std::int32_t id) const {
        std::lock_guard lock(mutex_);
        for (std::size_t index = 0; index < villages_.size(); ++index) {
            if (!villages_[index].merged && villages_[index].id == id) {
                return snapshot(static_cast<std::int32_t>(index));
            }
        }
        return std::nullopt;
    }

    std::optional<VillageBook::JobClaim> VillageBook::claim_job_site(
        std::int32_t village_id, double x, double z,
        const std::array<std::uint8_t, 16>& owner, std::string_view profession) {
        std::lock_guard lock(mutex_);
        std::int32_t index = -1;
        for (std::size_t i = 0; i < villages_.size(); ++i) {
            if (!villages_[i].merged && villages_[i].id == village_id) {
                index = static_cast<std::int32_t>(i);
                break;
            }
        }
        if (index < 0) {
            return std::nullopt;
        }

        // The workstation nearest the villager wins; every other free site stays open
        // for the next claimant, which is what keeps two villagers off one furnace.
        std::size_t best = pois_.size();
        double best_distance = 0.0;
        for (const std::size_t poi_index : villages_[index].pois) {
            Poi& poi = pois_[poi_index];
            if (poi.kind != PoiKind::JobSite ||
                (!profession.empty() && poi.profession != profession) ||
                std::any_of(poi.claimed_by.begin(), poi.claimed_by.end(),
                    [](std::uint8_t byte) { return byte != 0; })) {
                continue;
            }
            const double dx = poi.pos.x - x;
            const double dz = poi.pos.z - z;
            const double d = dx * dx + dz * dz;
            if (best == pois_.size() || d < best_distance) {
                best = poi_index;
                best_distance = d;
            }
        }
        if (best == pois_.size()) {
            return std::nullopt;
        }
        pois_[best].claimed_by = owner;
        return JobClaim{ pois_[best].profession, pois_[best].pos };
    }

    std::optional<BlockPos> VillageBook::claim_bed(std::int32_t village_id,
        double x, double z, const std::array<std::uint8_t, 16>& owner) {
        std::lock_guard lock(mutex_);
        std::int32_t index = -1;
        for (std::size_t i = 0; i < villages_.size(); ++i) {
            if (!villages_[i].merged && villages_[i].id == village_id) {
                index = static_cast<std::int32_t>(i);
                break;
            }
        }
        if (index < 0) {
            return std::nullopt;
        }

        std::size_t best = pois_.size();
        double best_distance = 0.0;
        for (const std::size_t poi_index : villages_[index].pois) {
            Poi& poi = pois_[poi_index];
            if (poi.kind != PoiKind::Bed ||
                std::any_of(poi.claimed_by.begin(), poi.claimed_by.end(),
                    [](std::uint8_t byte) { return byte != 0; })) {
                continue;
            }
            const double dx = poi.pos.x - x;
            const double dz = poi.pos.z - z;
            const double d = dx * dx + dz * dz;
            if (best == pois_.size() || d < best_distance) {
                best = poi_index;
                best_distance = d;
            }
        }
        if (best == pois_.size()) {
            return std::nullopt;
        }
        pois_[best].claimed_by = owner;
        return pois_[best].pos;
    }

    void VillageBook::release_claims(const std::array<std::uint8_t, 16>& owner) {
        std::lock_guard lock(mutex_);
        for (Poi& poi : pois_) {
            if (poi.claimed_by == owner) {
                poi.claimed_by.fill(0);
            }
        }
    }

    // Caller holds mutex_.
    std::int32_t VillageBook::index_of_id(std::int32_t id) const {
        for (std::size_t i = 0; i < villages_.size(); ++i) {
            if (villages_[i].id == id) {
                std::int32_t index = static_cast<std::int32_t>(i);
                while (villages_[index].merged) {
                    index = villages_[index].merged_into;
                }
                return index;
            }
        }
        return -1;
    }

    int VillageBook::reputation(std::int32_t village_id,
        std::string_view player) const {
        std::lock_guard lock(mutex_);
        const std::int32_t index = index_of_id(village_id);
        if (index < 0) {
            return 0;
        }
        const auto found = villages_[index].reputations.find(std::string(player));
        return found == villages_[index].reputations.end() ? 0 : found->second;
    }

    void VillageBook::add_reputation(std::int32_t village_id, std::string_view player,
        int delta) {
        std::lock_guard lock(mutex_);
        const std::int32_t index = index_of_id(village_id);
        if (index < 0) {
            return;
        }
        villages_[index].reputations[std::string(player)] += delta;
    }

    void VillageBook::note_villager(double x, double z) {
        std::lock_guard lock(mutex_);
        const double radius_sq = kVillageRadius * kVillageRadius;
        std::int32_t best = -1;
        double best_distance = 0.0;
        for (std::size_t index = 0; index < villages_.size(); ++index) {
            const Village& record = villages_[index];
            if (record.merged || record.pois.empty()) {
                continue;
            }
            const double d = distance_sq(x, z, record.center_x, record.center_z);
            if (d <= radius_sq && (best < 0 || d < best_distance)) {
                best = static_cast<std::int32_t>(index);
                best_distance = d;
            }
        }
        if (best >= 0) {
            ++villages_[best].spawned;
        }
    }

    std::size_t VillageBook::village_count() const {
        std::lock_guard lock(mutex_);
        std::size_t count = 0;
        for (const Village& village : villages_) {
            if (!village.merged) {
                ++count;
            }
        }
        return count;
    }

    void VillageBook::clear() {
        std::lock_guard lock(mutex_);
        villages_.clear();
        pois_.clear();
        poi_keys_.clear();
        pending_spawns_.clear();
        scanned_chunks_.clear();
        next_village_id_ = 1;
    }

    bool VillageBook::save(const std::filesystem::path& file) const {
        nbt::NbtCompound root;
        root["Version"] = nbt::NbtValue(std::int32_t(1));

        nbt::NbtList list;
        {
            std::lock_guard lock(mutex_);
            for (const Village& record : villages_) {
                if (record.merged) {
                    continue;
                }
                nbt::NbtCompound entry;
                entry["Id"] = nbt::NbtValue(record.id);
                entry["Spawned"] = nbt::NbtValue(static_cast<std::int64_t>(record.spawned));
                entry["Center"] = pos_list(BlockPos{ static_cast<std::int32_t>(
                        std::lround(record.center_x)), 0,
                    static_cast<std::int32_t>(std::lround(record.center_z)) });

                nbt::NbtList beds;
                nbt::NbtList bells;
                nbt::NbtList sites;
                for (const std::size_t index : record.pois) {
                    const Poi& poi = pois_[index];
                    switch (poi.kind) {
                    case PoiKind::Bed: {
                        nbt::NbtCompound bed;
                        bed["Pos"] = pos_list(poi.pos);
                        if (std::any_of(poi.claimed_by.begin(), poi.claimed_by.end(),
                            [](std::uint8_t byte) { return byte != 0; })) {
                            bed["ClaimedBy"] = nbt::NbtValue(nbt::NbtBytes(
                                std::vector<std::uint8_t>(poi.claimed_by.begin(),
                                    poi.claimed_by.end())));
                        }
                        beds.push_back(nbt::NbtValue(std::move(bed)));
                        break;
                    }
                    case PoiKind::Bell:
                        bells.push_back(nbt::NbtValue(pos_list(poi.pos)));
                        break;
                    case PoiKind::JobSite: {
                        nbt::NbtCompound site;
                        site["Pos"] = pos_list(poi.pos);
                        site["Profession"] = nbt::NbtValue(poi.profession);
                        if (std::any_of(poi.claimed_by.begin(), poi.claimed_by.end(),
                            [](std::uint8_t byte) { return byte != 0; })) {
                            site["ClaimedBy"] = nbt::NbtValue(nbt::NbtBytes(
                                std::vector<std::uint8_t>(poi.claimed_by.begin(),
                                    poi.claimed_by.end())));
                        }
                        sites.push_back(nbt::NbtValue(std::move(site)));
                        break;
                    }
                    }
                }
                entry["Beds"] = nbt::NbtValue(std::move(beds));
                entry["Bells"] = nbt::NbtValue(std::move(bells));
                entry["JobSites"] = nbt::NbtValue(std::move(sites));

                nbt::NbtList reputations;
                for (const auto& [player, value] : record.reputations) {
                    nbt::NbtCompound standing;
                    standing["Player"] = nbt::NbtValue(player);
                    standing["Value"] = nbt::NbtValue(value);
                    reputations.push_back(nbt::NbtValue(std::move(standing)));
                }
                entry["Reputations"] = nbt::NbtValue(std::move(reputations));
                list.push_back(nbt::NbtValue(std::move(entry)));
            }
        }
        root["Villages"] = nbt::NbtValue(std::move(list));

        const auto bytes = nbt::encode_nbt(nbt::NbtValue(std::move(root)));
        if (bytes.empty()) {
            return false;
        }

        std::error_code directory_ec;
        std::filesystem::create_directories(file.parent_path(), directory_ec);

        std::filesystem::path temporary = file;
        temporary += ".tmp";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) {
                LOG_WARN(Entity, "cannot write the village file '{}'", temporary.string());
                return false;
            }
            output.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
            if (!output) {
                LOG_WARN(Entity, "writing the village file '{}' failed", temporary.string());
                return false;
            }
        }

        std::error_code remove_ec;
        std::filesystem::remove(file, remove_ec);
        std::error_code rename_ec;
        std::filesystem::rename(temporary, file, rename_ec);
        if (rename_ec) {
            LOG_WARN(Entity, "cannot replace the village file '{}': {}", file.string(),
                rename_ec.message());
            return false;
        }
        return true;
    }

    void VillageBook::load(const std::filesystem::path& file) {
        std::error_code size_ec;
        if (!std::filesystem::exists(file, size_ec) || size_ec) {
            return;
        }
        std::ifstream input(file, std::ios::binary);
        if (!input) {
            LOG_WARN(Entity, "cannot read the village file '{}'", file.string());
            return;
        }
        const std::vector<std::uint8_t> bytes{
            std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>() };
        if (bytes.empty()) {
            return;
        }

        nbt::NbtReader reader(bytes, nbt::Layout::Unnamed, nbt::ReadBudget::from_disk());
        const auto root = reader.root_map();
        if (!root.has_value() || players::detail::integer_of(
                players::detail::member(*root, "Version"), 0) != 1) {
            LOG_WARN(Entity, "village file '{}' is not a version this build reads",
                file.string());
            return;
        }

        clear();
        std::lock_guard lock(mutex_);
        const auto* list = players::detail::member(*root, "Villages");
        if (list == nullptr || list->get_if<nbt::NbtList>() == nullptr) {
            return;
        }

        for (const auto& entry : *list->get_if<nbt::NbtList>()) {
            const auto* map = entry.get_if<nbt::NbtCompound>();
            if (map == nullptr) {
                continue;
            }
            Village record;
            record.id = static_cast<std::int32_t>(players::detail::integer_of(
                players::detail::member(*map, "Id"), next_village_id_));
            next_village_id_ = std::max(next_village_id_, record.id + 1);
            record.spawned = static_cast<std::size_t>(std::max<std::int64_t>(0,
                players::detail::integer_of(
                    players::detail::member(*map, "Spawned"), 0)));

            const std::int32_t village_index = static_cast<std::int32_t>(villages_.size());
            villages_.push_back(record);

            // Beds carry claims, so they are compounds; bells are plain positions.
            const auto read_claimed = [](const nbt::NbtCompound& entry, Poi& poi) {
                const auto claimed_by = players::detail::bytes_of(
                    players::detail::member(entry, "ClaimedBy"));
                if (claimed_by.size() == poi.claimed_by.size()) {
                    std::copy(claimed_by.begin(), claimed_by.end(),
                        poi.claimed_by.begin());
                }
            };

            const auto* beds = players::detail::member(*map, "Beds");
            if (beds != nullptr && beds->get_if<nbt::NbtList>() != nullptr) {
                for (const auto& item : *beds->get_if<nbt::NbtList>()) {
                    const auto* bed = item.get_if<nbt::NbtCompound>();
                    if (bed == nullptr) {
                        continue;
                    }
                    const BlockPos pos = read_pos(players::detail::member(*bed, "Pos"));
                    const auto key = pos_key(pos);
                    if (!poi_keys_.insert(key).second) {
                        continue;
                    }
                    Poi poi{ pos, PoiKind::Bed, {}, village_index };
                    read_claimed(*bed, poi);
                    pois_.push_back(std::move(poi));
                    villages_[village_index].pois.push_back(pois_.size() - 1);
                }
            }

            const auto* bells = players::detail::member(*map, "Bells");
            if (bells != nullptr && bells->get_if<nbt::NbtList>() != nullptr) {
                for (const auto& item : *bells->get_if<nbt::NbtList>()) {
                    const BlockPos pos = read_pos(&item);
                    const auto key = pos_key(pos);
                    if (!poi_keys_.insert(key).second) {
                        continue;
                    }
                    pois_.push_back(Poi{ pos, PoiKind::Bell, {}, village_index });
                    villages_[village_index].pois.push_back(pois_.size() - 1);
                }
            }

            const auto* sites = players::detail::member(*map, "JobSites");
            if (sites != nullptr && sites->get_if<nbt::NbtList>() != nullptr) {
                for (const auto& item : *sites->get_if<nbt::NbtList>()) {
                    const auto* site = item.get_if<nbt::NbtCompound>();
                    if (site == nullptr) {
                        continue;
                    }
                    const BlockPos pos = read_pos(players::detail::member(*site, "Pos"));
                    const auto key = pos_key(pos);
                    if (!poi_keys_.insert(key).second) {
                        continue;
                    }
                    Poi poi{ pos, PoiKind::JobSite,
                        players::detail::text_of(
                            players::detail::member(*site, "Profession")),
                        village_index };
                    read_claimed(*site, poi);
                    pois_.push_back(std::move(poi));
                    villages_[village_index].pois.push_back(pois_.size() - 1);
                }
            }

            const auto* reputations = players::detail::member(*map, "Reputations");
            if (reputations != nullptr &&
                reputations->get_if<nbt::NbtList>() != nullptr) {
                for (const auto& item : *reputations->get_if<nbt::NbtList>()) {
                    const auto* standing = item.get_if<nbt::NbtCompound>();
                    if (standing == nullptr) {
                        continue;
                    }
                    const std::string player = players::detail::text_of(
                        players::detail::member(*standing, "Player"));
                    if (player.empty()) {
                        continue;
                    }
                    villages_[village_index].reputations[player] =
                        static_cast<int>(players::detail::integer_of(
                            players::detail::member(*standing, "Value"), 0));
                }
            }

            refresh_center(village_index);
        }
        LOG_INFO(Entity, "loaded {} villages with {} points of interest",
            villages_.size(), pois_.size());
    }

} // namespace terila::world
