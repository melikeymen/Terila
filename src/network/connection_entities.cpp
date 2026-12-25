#include "network/connection.hpp"

#include "protocol/entity.hpp"
#include "protocol/item.hpp"
#include "protocol/merchant.hpp"
#include "protocol/play.hpp"

#include "entity/experience.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace terila::network {

    namespace {

        std::int16_t delta_to_short(double delta) {
            const double scaled = delta * 4096.0;
            if (scaled > 32767.0) return static_cast<std::int16_t>(32767);
            if (scaled < -32768.0) return static_cast<std::int16_t>(-32768);
            return static_cast<std::int16_t>(std::lround(scaled));
        }

    }

    void Connection::send_entity_updates(const std::vector<terila::entity::Mob>& mobs) {
        if (state_ != State::Play || closed_) {
            return;
        }
        // The mobs and the drops belong to the overworld simulation: a player standing in
        // another dimension must not see an overworld mob next to him at the same x/z.
        if (dimension_ != terila::world::DimensionKind::Overworld) {
            return;
        }

        const double range = static_cast<double>(view_distance_) * 16.0;
        const double range_sq = range * range;

        auto& alive = alive_scratch_;
        alive.clear();
        alive.reserve(mobs.size());

        std::vector<std::uint8_t> out;

        for (const auto& mob : mobs) {
            alive.insert(mob.id);

            const double dx = mob.x - player_x_;
            const double dz = mob.z - player_z_;
            const bool in_range = (dx * dx + dz * dz) <= range_sq;

            const auto known = known_entities_.find(mob.id);

            if (!in_range) {
                if (known != known_entities_.end()) {
                    std::vector<std::uint8_t> remove;
                    if (terila::protocol::write_remove_entity(remove, mob.id)) {
                        send(remove);
                    }
                    known_entities_.erase(known);
                }
                continue;
            }

            if (known == known_entities_.end()) {
                if (terila::protocol::write_add_entity(out, mob.id, mob.uuid, mob.type_id,
                    mob.x, mob.y, mob.z, mob.yaw, mob.pitch, mob.head_yaw)) {
                    if (!logged_first_entity_) {
                        logged_first_entity_ = true;
                        std::string hex;
                        for (const auto byte : out) {
                            char buf[4];
                            std::snprintf(buf, sizeof(buf), "%02X ", byte);
                            hex += buf;
                        }
                        LOG_DEBUG(Entity, "add_entity type={} bytes={} [{}]",
                            mob.type_id, out.size(), hex);
                    }
                    send(out);
                }
                out.clear();
                if (mob.is_villager) {
                    send_villager_data(mob);
                }
                known_entities_[mob.id] = KnownEntity{ mob.x, mob.y, mob.z, mob.yaw, mob.head_yaw };
                continue;
            }

            // Hurt feedback is per viewer: one animation per hit serial.
            if (mob.hurt_serial != known->second.hurt_serial) {
                known->second.hurt_serial = mob.hurt_serial;
                const float yaw = terila::entity::yaw_between(
                    player_x_, player_z_, mob.x, mob.z);
                if (terila::protocol::write_hurt_animation(out, mob.id, yaw)) {
                    send(out);
                }
                out.clear();
                if (terila::protocol::write_entity_event(out, mob.id, 2)) {
                    send(out);
                }
                out.clear();
            }

            if (mob.dead) {
                if (!known->second.death_sent) {
                    known->second.death_sent = true;
                    if (terila::protocol::write_entity_event(out, mob.id, 3)) {
                        send(out);
                    }
                    out.clear();
                }
                continue;
            }

            const auto to_short = [](double delta) {
                const double scaled = delta * 4096.0;
                if (scaled > 32767.0) return static_cast<std::int16_t>(32767);
                if (scaled < -32768.0) return static_cast<std::int16_t>(-32768);
                return static_cast<std::int16_t>(std::lround(scaled));
                };

            const auto dxs = to_short(mob.x - known->second.x);
            const auto dys = to_short(mob.y - known->second.y);
            const auto dzs = to_short(mob.z - known->second.z);

            const bool moved = dxs != 0 || dys != 0 || dzs != 0;
            const bool turned = mob.yaw != known->second.yaw;
            const bool head_turned = mob.head_yaw != known->second.head_yaw;

            if (!moved && !turned && !head_turned) {
                continue;
            }

            if (moved) {
                if (terila::protocol::write_move_entity_pos_rot(out, mob.id, dxs, dys, dzs,
                    mob.yaw, mob.pitch, mob.on_ground)) {
                    send(out);
                }
                out.clear();
            }
            else if (turned) {
                // The body has to turn, not only the head: a mob that turns in place and only
                // sends its head yaw keeps walking with its old body direction on the client.
                if (terila::protocol::write_move_entity_rot(out, mob.id, mob.yaw, mob.pitch,
                    mob.on_ground)) {
                    send(out);
                }
                out.clear();
            }
            if (head_turned) {
                if (terila::protocol::write_rotate_head(out, mob.id, mob.head_yaw)) {
                    send(out);
                }
                out.clear();
            }

            known->second.x = mob.x;
            known->second.y = mob.y;
            known->second.z = mob.z;
            known->second.yaw = mob.yaw;
            known->second.head_yaw = mob.head_yaw;
        }

        for (auto it = known_entities_.begin(); it != known_entities_.end();) {
            if (alive.find(it->first) != alive.end()) {
                ++it;
                continue;
            }

            std::vector<std::uint8_t> remove;
            if (terila::protocol::write_remove_entity(remove, it->first)) {
                send(remove);
            }
            it = known_entities_.erase(it);
        }
    }

    void Connection::send_villager_data(const terila::entity::Mob& mob) {
        // The biome picks the villager's look; until villages exist every villager is a
        // plains one, which is also what the spawn code assumes.
        std::int32_t type_id = 0;
        if (const auto found = data_.villager_type_ids.find("minecraft:plains");
            found != data_.villager_type_ids.end()) {
            type_id = found->second;
        }

        std::int32_t profession_id = 0;
        if (const auto found = data_.villager_profession_ids.find(mob.villager.profession);
            found != data_.villager_profession_ids.end()) {
            profession_id = found->second;
        }

        std::vector<std::uint8_t> out;
        if (terila::protocol::write_villager_entity_data(out, mob.id, type_id, profession_id,
                mob.villager.level)) {
            send(out);
        }
    }

    // Drops are streamed like mobs: spawn with the stack metadata, then relative moves
    // until the drop is collected, despawns or leaves the view distance.
    void Connection::send_drop_updates() {
        if (drops_ == nullptr || state_ != State::Play || closed_) {
            return;
        }

        const double range = static_cast<double>(view_distance_) * 16.0;
        const double range_sq = range * range;

        auto& alive = alive_scratch_;
        alive.clear();
        std::vector<std::uint8_t> out;

        for (const auto& drop : drops_->drops()) {
            alive.insert(drop.id);

            const double dx = drop.x - player_x_;
            const double dz = drop.z - player_z_;
            if (dx * dx + dz * dz > range_sq) {
                if (const auto known = known_drops_.find(drop.id); known != known_drops_.end()) {
                    std::vector<std::uint8_t> remove;
                    if (terila::protocol::write_remove_entity(remove, drop.id)) {
                        send(remove);
                    }
                    known_drops_.erase(known);
                }
                continue;
            }

            const auto known = known_drops_.find(drop.id);
            if (known == known_drops_.end()) {
                if (terila::protocol::write_add_entity(out, drop.id, drop.uuid, item_entity_type_,
                        drop.x, drop.y, drop.z, 0.0f, 0.0f, 0.0f)) {
                    send(out);
                }
                out.clear();
                if (terila::protocol::write_item_entity_data(out, drop.id, drop.item_id,
                        drop.count)) {
                    send(out);
                }
                out.clear();
                known_drops_[drop.id] = KnownDrop{ drop.x, drop.y, drop.z };
            }
            else {
                const auto dxs = delta_to_short(drop.x - known->second.x);
                const auto dys = delta_to_short(drop.y - known->second.y);
                const auto dzs = delta_to_short(drop.z - known->second.z);
                if (dxs != 0 || dys != 0 || dzs != 0) {
                    if (terila::protocol::write_move_entity_pos(out, drop.id, dxs, dys, dzs, false)) {
                        send(out);
                    }
                    out.clear();
                    known->second.x = drop.x;
                    known->second.y = drop.y;
                    known->second.z = drop.z;
                }
            }

            if (drop.collected_by != 0) {
                if (drop.collected_by == entity_id_) {
                    add_to_inventory(drop.item_id, drop.count);
                }
                if (drop.collected_by > 0 &&
                    terila::protocol::write_take_item_entity(out, drop.id, drop.collected_by,
                        drop.count)) {
                    send(std::move(out));
                    out.clear();
                }
                std::vector<std::uint8_t> remove;
                if (terila::protocol::write_remove_entity(remove, drop.id)) {
                    send(remove);
                }
                known_drops_.erase(drop.id);
            }
        }

        for (auto it = known_drops_.begin(); it != known_drops_.end();) {
            if (alive.find(it->first) != alive.end()) {
                ++it;
                continue;
            }

            std::vector<std::uint8_t> remove;
            if (terila::protocol::write_remove_entity(remove, it->first)) {
                send(remove);
            }
            it = known_drops_.erase(it);
        }
    }

    // A bottle is streamed like a drop: spawned with its facing, moved relatively, and
    // removed on the tick it breaks. Its splash is per client, so every viewer replays the
    // particles and the glass for itself.
    void Connection::send_experience_updates() {
        if (bottles_ == nullptr || state_ != State::Play || closed_) {
            return;
        }
        // Orbs, bottles and their splash belong to the overworld simulation.
        if (dimension_ != terila::world::DimensionKind::Overworld) {
            return;
        }
        resolve_experience_ids();

        const double range = static_cast<double>(view_distance_) * 16.0;
        const double range_sq = range * range;

        std::vector<std::uint8_t> out;

        for (const auto& splash : bottles_->splashes()) {
            const double dx = splash.x - player_x_;
            const double dz = splash.z - player_z_;
            if (dx * dx + dz * dz > range_sq) {
                continue;
            }

            // 2002 is the potion splash and 1053 the glass breaking with it; the data of
            // 2002 carries the colour and the spread of the particles.
            const std::int32_t bx = static_cast<std::int32_t>(std::floor(splash.x));
            const std::int32_t by = static_cast<std::int32_t>(std::floor(splash.y));
            const std::int32_t bz = static_cast<std::int32_t>(std::floor(splash.z));
            if (terila::protocol::write_level_event(out, 2002, bx, by, bz, -13083194, false)) {
                send(out);
            }
            out.clear();
            if (terila::protocol::write_level_event(out, 1053, bx, by, bz, 0, false)) {
                send(out);
            }
            out.clear();
        }

        auto& alive = alive_scratch_;
        alive.clear();

        if (bottle_entity_type_ != 0) {
            for (const auto& bottle : bottles_->bottles()) {
                alive.insert(bottle.id);

                const double dx = bottle.x - player_x_;
                const double dz = bottle.z - player_z_;
                if (dx * dx + dz * dz > range_sq) {
                    if (const auto known = known_bottles_.find(bottle.id);
                        known != known_bottles_.end()) {
                        std::vector<std::uint8_t> remove;
                        if (terila::protocol::write_remove_entity(remove, bottle.id)) {
                            send(remove);
                        }
                        known_bottles_.erase(known);
                    }
                    continue;
                }

                const auto known = known_bottles_.find(bottle.id);
                if (known == known_bottles_.end()) {
                    if (terila::protocol::write_add_entity(out, bottle.id, bottle.uuid,
                            bottle_entity_type_, bottle.x, bottle.y, bottle.z, bottle.yaw,
                            bottle.pitch, bottle.yaw)) {
                        send(out);
                    }
                    out.clear();
                    known_bottles_[bottle.id] = KnownBottle{ bottle.x, bottle.y, bottle.z };
                    continue;
                }

                const auto dxs = delta_to_short(bottle.x - known->second.x);
                const auto dys = delta_to_short(bottle.y - known->second.y);
                const auto dzs = delta_to_short(bottle.z - known->second.z);
                if (dxs != 0 || dys != 0 || dzs != 0) {
                    if (terila::protocol::write_move_entity_pos(out, bottle.id, dxs, dys, dzs,
                            false)) {
                        send(out);
                    }
                    out.clear();
                    known->second.x = bottle.x;
                    known->second.y = bottle.y;
                    known->second.z = bottle.z;
                }
            }
        }

        for (auto it = known_bottles_.begin(); it != known_bottles_.end();) {
            if (alive.find(it->first) != alive.end()) {
                ++it;
                continue;
            }

            std::vector<std::uint8_t> remove;
            if (terila::protocol::write_remove_entity(remove, it->first)) {
                send(remove);
            }
            it = known_bottles_.erase(it);
        }

        alive.clear();

        if (orb_entity_type_ != 0) {
            for (const auto& orb : bottles_->orbs()) {
                alive.insert(orb.id);

                const double dx = orb.x - player_x_;
                const double dz = orb.z - player_z_;
                if (dx * dx + dz * dz > range_sq) {
                    if (const auto known = known_orbs_.find(orb.id);
                        known != known_orbs_.end()) {
                        std::vector<std::uint8_t> remove;
                        if (terila::protocol::write_remove_entity(remove, orb.id)) {
                            send(remove);
                        }
                        known_orbs_.erase(known);
                    }
                    continue;
                }

                const auto known = known_orbs_.find(orb.id);
                if (known == known_orbs_.end()) {
                    if (terila::protocol::write_add_entity(out, orb.id, orb.uuid,
                            orb_entity_type_, orb.x, orb.y, orb.z, 0.0f, 0.0f, 0.0f)) {
                        send(out);
                    }
                    out.clear();
                    if (terila::protocol::write_experience_orb_data(out, orb.id, orb.value)) {
                        send(out);
                    }
                    out.clear();
                    known_orbs_[orb.id] = KnownOrb{ orb.x, orb.y, orb.z };
                }
                else {
                    const auto dxs = delta_to_short(orb.x - known->second.x);
                    const auto dys = delta_to_short(orb.y - known->second.y);
                    const auto dzs = delta_to_short(orb.z - known->second.z);
                    if (dxs != 0 || dys != 0 || dzs != 0) {
                        if (terila::protocol::write_move_entity_pos(out, orb.id, dxs, dys, dzs,
                                false)) {
                            send(out);
                        }
                        out.clear();
                        known->second.x = orb.x;
                        known->second.y = orb.y;
                        known->second.z = orb.z;
                    }
                }

                if (orb.collected_by == 0) {
                    continue;
                }

                if (orb.collected_by == entity_id_) {
                    add_experience(orb.value);
                    std::vector<std::uint8_t> pickup;
                    // 7 is the players source: the pickup is heard by the collector.
                    if (terila::protocol::write_named_sound(pickup,
                            "minecraft:entity.experience_orb.pickup", 7, player_x_, player_y_,
                            player_z_, 0.1f, 1.0f, 0)) {
                        send(pickup);
                    }
                }

                std::vector<std::uint8_t> remove;
                if (terila::protocol::write_remove_entity(remove, orb.id)) {
                    send(remove);
                }
                known_orbs_.erase(orb.id);
            }
        }

        for (auto it = known_orbs_.begin(); it != known_orbs_.end();) {
            if (alive.find(it->first) != alive.end()) {
                ++it;
                continue;
            }

            std::vector<std::uint8_t> remove;
            if (terila::protocol::write_remove_entity(remove, it->first)) {
                send(remove);
            }
            it = known_orbs_.erase(it);
        }
    }

    // Boats are streamed like the rest: spawned with their own hull type, moved relatively
    // afterwards, and one passenger packet whenever the seat changes.
    void Connection::send_boat_updates() {
        if (boats_ == nullptr || state_ != State::Play || closed_) {
            return;
        }
        // Hulls belong to the overworld simulation, like the drops and the orbs.
        if (dimension_ != terila::world::DimensionKind::Overworld) {
            return;
        }

        const double range = static_cast<double>(view_distance_) * 16.0;
        const double range_sq = range * range;

        auto& alive = alive_scratch_;
        alive.clear();
        std::vector<std::uint8_t> out;

        for (const auto& boat : boats_->boats()) {
            alive.insert(boat.id);

            const double dx = boat.x - player_x_;
            const double dz = boat.z - player_z_;
            if (dx * dx + dz * dz > range_sq) {
                if (const auto known = known_boats_.find(boat.id);
                    known != known_boats_.end()) {
                    std::vector<std::uint8_t> remove;
                    if (terila::protocol::write_remove_entity(remove, boat.id)) {
                        send(remove);
                    }
                    known_boats_.erase(known);
                }
                continue;
            }

            const auto known = known_boats_.find(boat.id);
            if (known == known_boats_.end()) {
                if (terila::protocol::write_add_entity(out, boat.id, boat.uuid, boat.type_id,
                        boat.x, boat.y, boat.z, boat.yaw, 0.0f, boat.yaw)) {
                    send(out);
                }
                out.clear();
                if (boat.rider != 0) {
                    if (terila::protocol::write_set_passengers(out, boat.id, { boat.rider })) {
                        send(out);
                    }
                    out.clear();
                }
                known_boats_[boat.id] = KnownBoat{ boat.x, boat.y, boat.z, boat.yaw, boat.rider };
                continue;
            }

            if (known->second.rider != boat.rider) {
                known->second.rider = boat.rider;
                std::vector<std::int32_t> riders;
                if (boat.rider != 0) {
                    riders.push_back(boat.rider);
                }
                if (terila::protocol::write_set_passengers(out, boat.id, riders)) {
                    send(out);
                }
                out.clear();
            }

            const auto dxs = delta_to_short(boat.x - known->second.x);
            const auto dys = delta_to_short(boat.y - known->second.y);
            const auto dzs = delta_to_short(boat.z - known->second.z);
            const bool moved = dxs != 0 || dys != 0 || dzs != 0;
            const bool turned = boat.yaw != known->second.yaw;

            if (moved) {
                // A hull that turns while it moves sends both, or the client keeps the old
                // heading and the boat looks like it slides sideways.
                if (terila::protocol::write_move_entity_pos_rot(out, boat.id, dxs, dys, dzs,
                        boat.yaw, 0.0f, boat.on_ground)) {
                    send(out);
                }
                out.clear();
            }
            else if (turned) {
                if (terila::protocol::write_move_entity_rot(out, boat.id, boat.yaw, 0.0f,
                        boat.on_ground)) {
                    send(out);
                }
                out.clear();
            }

            known->second.x = boat.x;
            known->second.y = boat.y;
            known->second.z = boat.z;
            known->second.yaw = boat.yaw;
        }

        for (auto it = known_boats_.begin(); it != known_boats_.end();) {
            if (alive.find(it->first) != alive.end()) {
                ++it;
                continue;
            }

            std::vector<std::uint8_t> remove;
            if (terila::protocol::write_remove_entity(remove, it->first)) {
                send(remove);
            }
            it = known_boats_.erase(it);
        }
    }

    // The level is the reading of the new total, which is what /xp leaves behind as well.
    void Connection::add_experience(std::int32_t amount) {
        if (amount <= 0) {
            return;
        }
        const std::int64_t sum = static_cast<std::int64_t>(experience_points_) + amount;
        const std::int32_t points = static_cast<std::int32_t>(std::min<std::int64_t>(sum,
            std::numeric_limits<std::int32_t>::max()));
        set_experience(points, terila::entity::level_for_experience(points));
    }

} // namespace terila::network
