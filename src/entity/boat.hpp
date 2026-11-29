#pragma once

#include "entity/mob.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace terila::entity {

    // A placed boat. An empty hull is simulated here; a ridden one is simulated by the
    // client that steers it and only reported back, which is how the game splits the work.
    struct Boat {
        std::int32_t id = 0;
        std::array<std::uint8_t, 16> uuid{};
        // The hull is its own entity type: an oak boat and a bamboo raft are not the same.
        std::int32_t type_id = 0;
        // What the hull turns back into when it is broken.
        std::int32_t item_id = 0;

        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double vx = 0.0;
        double vy = 0.0;
        double vz = 0.0;
        float yaw = 0.0f;

        // The game tells a boat apart by where it sits: floating, pushed under, resting on
        // the ground, or falling.
        enum class Status {
            InWater,
            UnderWater,
            OnLand,
            InAir
        };
        Status status = Status::InAir;
        // Last tick's state: a hull that just dropped into the water is lifted to the
        // surface instead of ploughing on to the bottom.
        Status old_status = Status::InAir;

        bool on_ground = false;
        // Hits add ten times their damage and the hull gives way above forty, so how many
        // blows it takes depends on what the player swings.
        float damage = 0.0f;
        int hurt_ticks = 0;
        // Ticks spent under the water: the game throws the rider out after three seconds.
        int under_water_ticks = 0;

        // The player riding it, 0 while it is empty.
        std::int32_t rider = 0;

        // A broken hull is still in the list for the tick it broke, so every client that
        // streams it sees the removal before it disappears.
        bool broken = false;
    };

    // Boats float, drift and are broken by blows. The ground and the water are handed in
    // from the server, because the terrain lives there.
    class BoatManager {
    public:
        using GroundResolver = std::function<double(double x, double z)>;
        using WaterResolver = std::function<bool(double x, double y, double z)>;

        // The hull's own size, straight from the entity registry data.
        static constexpr double kWidth = 1.375;
        static constexpr double kHeight = 0.5625;

        // A hull gives way once the blows it has taken add up past this, in tenths of a
        // point of damage.
        static constexpr float kBreakDamage = 40.0f;
        // Three seconds under the water empties the seat.
        static constexpr int kEjectTicks = 60;

        void set_ground_resolver(GroundResolver resolver) { ground_ = std::move(resolver); }
        void set_water_resolver(WaterResolver resolver) { water_ = std::move(resolver); }

        // True when the point lies in water, which decides where a hull can be placed.
        bool water_at(double x, double y, double z) const {
            return water_ && water_(x, y, z);
        }

        std::int32_t spawn(std::int32_t type_id, std::int32_t item_id, double x, double y,
            double z, float yaw, bool on_ground) {
            Boat boat;
            boat.id = next_id_++;
            boat.type_id = type_id;
            boat.item_id = item_id;
            boat.x = x;
            boat.y = y;
            boat.z = z;
            boat.yaw = wrap_yaw(yaw);
            boat.on_ground = on_ground;
            boat.status = status_of(boat);
            for (auto& byte : boat.uuid) {
                byte = static_cast<std::uint8_t>(next_random() & 0xFF);
            }
            boat.uuid[6] = static_cast<std::uint8_t>((boat.uuid[6] & 0x0F) | 0x40);
            boat.uuid[8] = static_cast<std::uint8_t>((boat.uuid[8] & 0x3F) | 0x80);

            boats_.push_back(boat);
            return boat.id;
        }

        const std::vector<Boat>& boats() const { return boats_; }

        Boat* find(std::int32_t id) {
            for (auto& boat : boats_) {
                if (boat.id == id) {
                    return &boat;
                }
            }
            return nullptr;
        }

        const Boat* find(std::int32_t id) const {
            for (const auto& boat : boats_) {
                if (boat.id == id) {
                    return &boat;
                }
            }
            return nullptr;
        }

        // The boat a player is sitting in, 0 when he is on his own feet.
        std::int32_t boat_of(std::int32_t player_id) const {
            if (player_id == 0) {
                return 0;
            }
            for (const auto& boat : boats_) {
                if (boat.rider == player_id) {
                    return boat.id;
                }
            }
            return 0;
        }

        // A boat takes one rider. False when the seat is taken or the hull is gone.
        bool mount(std::int32_t id, std::int32_t rider) {
            Boat* boat = find(id);
            if (boat == nullptr || boat->broken || boat->rider != 0 || rider == 0) {
                return false;
            }
            // One seat each: a player already in a boat climbs out of it first.
            dismount_boat_of(rider);
            boat = find(id);
            if (boat == nullptr) {
                return false;
            }
            boat->rider = rider;
            boat->under_water_ticks = 0;
            return true;
        }

        bool dismount(std::int32_t id) {
            Boat* boat = find(id);
            if (boat == nullptr || boat->rider == 0) {
                return false;
            }
            boat->rider = 0;
            return true;
        }

        bool dismount_boat_of(std::int32_t rider) {
            bool any = false;
            for (auto& boat : boats_) {
                if (boat.rider == rider) {
                    boat.rider = 0;
                    any = true;
                }
            }
            return any;
        }

        // The client steers its own hull and reports where it got to. A step no single tick
        // could explain is refused, so a boat cannot be teleported across the world.
        bool move_to(std::int32_t id, double x, double y, double z, float yaw) {
            Boat* boat = find(id);
            if (boat == nullptr || boat->broken) {
                return false;
            }
            const double dx = x - boat->x;
            const double dy = y - boat->y;
            const double dz = z - boat->z;
            if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) {
                return false;
            }
            if (dx * dx + dy * dy + dz * dz > kMaxClientStep * kMaxClientStep) {
                return false;
            }
            boat->x = x;
            boat->y = y;
            boat->z = z;
            boat->yaw = wrap_yaw(yaw);
            boat->status = status_of(*boat);
            return true;
        }

        // One blow on the hull. The item the boat turns back into is returned only when the
        // blow was the one that broke it.
        std::int32_t hit(std::int32_t id, float amount) {
            Boat* boat = find(id);
            if (boat == nullptr || boat->broken || amount <= 0.0f) {
                return 0;
            }
            boat->hurt_ticks = 10;
            boat->damage += amount * 10.0f;
            if (boat->damage <= kBreakDamage) {
                return 0;
            }
            boat->broken = true;
            boat->rider = 0;
            return boat->item_id;
        }

        void tick(const std::vector<PlayerPos>& players) {
            for (auto& boat : boats_) {
                // A rider whose connection is gone does not keep the seat.
                if (boat.rider != 0 && !has_player(players, boat.rider)) {
                    boat.rider = 0;
                }
                if (boat.hurt_ticks > 0) {
                    --boat.hurt_ticks;
                }
                if (boat.damage > 0.0f) {
                    boat.damage = std::max(0.0f, boat.damage - 1.0f);
                }

                boat.old_status = boat.status;
                boat.status = status_of(boat);
                // A seated hull is the client's to move, so the server only keeps the seat
                // honest: it counts the time spent under the water and empties it after
                // three seconds, which is the only thing it still decides.
                if (boat.rider != 0) {
                    boat.vx = 0.0;
                    boat.vy = 0.0;
                    boat.vz = 0.0;
                    boat.under_water_ticks = boat.status == Boat::Status::UnderWater
                        ? boat.under_water_ticks + 1
                        : 0;
                    if (boat.under_water_ticks >= kEjectTicks) {
                        boat.rider = 0;
                        boat.under_water_ticks = 0;
                    }
                    continue;
                }

                float_boat(boat);
            }

            boats_.erase(std::remove_if(boats_.begin(), boats_.end(),
                [](const Boat& boat) { return boat.broken; }),
                boats_.end());
        }

    private:
        static constexpr double kGravity = 0.04;
        // The ground a hull slides on: the game reads it from the blocks under it, which is
        // a full stop next to the 0.9 of air.
        static constexpr double kLandFriction = 0.6;
        // The client reports a hull twenty times a second; eight blocks in one report is
        // already far beyond what a boat can do.
        static constexpr double kMaxClientStep = 8.0;

        static float wrap_yaw(float yaw) {
            if (!std::isfinite(yaw)) {
                return 0.0f;
            }
            while (yaw >= 180.0f) yaw -= 360.0f;
            while (yaw < -180.0f) yaw += 360.0f;
            return yaw;
        }

        static bool has_player(const std::vector<PlayerPos>& players, std::int32_t id) {
            for (const auto& player : players) {
                if (player.id == id) {
                    return true;
                }
            }
            return false;
        }

        double ground_at(double x, double z) const {
            return ground_ ? ground_(x, z) : 0.0;
        }

        // Water above the deck pushes the hull under; water at the keel floats it.
        Boat::Status status_of(const Boat& boat) const {
            if (water_) {
                if (water_(boat.x, boat.y + kHeight + 0.01, boat.z)) {
                    return Boat::Status::UnderWater;
                }
                if (water_(boat.x, boat.y + 0.05, boat.z)) {
                    return Boat::Status::InWater;
                }
            }
            return boat.y <= ground_at(boat.x, boat.z) + 1e-6 ? Boat::Status::OnLand
                                                             : Boat::Status::InAir;
        }

        // The top of the water the hull is floating in. The resolver only answers whether a
        // point is wet, so the surface is taken as the top of the block the keel is in.
        double water_line(const Boat& boat) const {
            return std::floor(boat.y + 0.05) + 1.0;
        }

        void float_boat(Boat& boat) {
            // A hull that drops into the water is put down on the surface, the same way the
            // game lifts a boat that just crossed from the air into the water.
            if (boat.old_status == Boat::Status::InAir &&
                boat.status != Boat::Status::InAir &&
                boat.status != Boat::Status::OnLand) {
                boat.y = water_line(boat) - kHeight + 0.101;
                boat.vy = 0.0;
                boat.status = Boat::Status::InWater;
            }

            double buoyancy = 0.0;
            double friction = 0.9;
            if (boat.status == Boat::Status::InWater) {
                buoyancy = (water_line(boat) - boat.y) / kHeight;
                friction = 0.9;
            }
            else if (boat.status == Boat::Status::UnderWater) {
                buoyancy = 0.01;
                friction = 0.45;
            }
            else if (boat.status == Boat::Status::OnLand) {
                friction = kLandFriction;
            }

            boat.vx *= friction;
            boat.vz *= friction;
            boat.vy -= kGravity;
            if (buoyancy > 0.0) {
                // Floating is a lift of its own on top of the gravity, and the sum is
                // damped, which is what makes a hull bob up to the surface and stay there.
                boat.vy = (boat.vy + buoyancy * (kGravity / 0.65)) * 0.75;
            }

            boat.x += boat.vx;
            boat.y += boat.vy;
            boat.z += boat.vz;

            const double ground = ground_at(boat.x, boat.z);
            if (boat.y <= ground) {
                boat.y = ground;
                boat.vy = 0.0;
                boat.on_ground = true;
                boat.vx *= kLandFriction;
                boat.vz *= kLandFriction;
            }
            else {
                boat.on_ground = false;
            }
        }

        std::uint32_t next_random() {
            rng_state_ = rng_state_ * 1664525u + 1013904223u;
            return rng_state_ >> 8;
        }

        std::vector<Boat> boats_;
        GroundResolver ground_;
        WaterResolver water_;
        std::uint32_t rng_state_ = 0xB0A7B0A7u;
        std::int32_t next_id_ = 7000;
    };

} // namespace terila::entity
