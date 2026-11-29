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

    // A bottle o' enchanting in flight. It falls under its own light gravity and breaks on
    // the first surface or player it reaches.
    struct ThrownBottle {
        std::int32_t id = 0;
        std::array<std::uint8_t, 16> uuid{};
        // The thrower is never hit by his own bottle: it leaves from inside his own body.
        std::int32_t owner = 0;
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double vx = 0.0;
        double vy = 0.0;
        double vz = 0.0;
        float yaw = 0.0f;
        float pitch = 0.0f;
        bool broken = false;
    };

    // A loose experience orb. It drifts down, then accelerates into the nearest player and
    // is taken once it reaches him.
    struct ExperienceOrb {
        std::int32_t id = 0;
        std::array<std::uint8_t, 16> uuid{};
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
        double vx = 0.0;
        double vy = 0.0;
        double vz = 0.0;
        std::int32_t value = 0;
        int age_ticks = 0;
        // 0 while the orb waits, the collector's entity id once it was taken, -1 when it
        // simply timed out.
        std::int32_t collected_by = 0;
    };

    // Where a bottle broke. Every client near the spot draws the splash and hears the
    // glass, so the break is kept for the tick it happened and each connection replays it.
    struct BottleSplash {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    // Bottles and the orbs they leave behind. The ground is the same answer the mobs walk
    // on and a player is a point at his feet, so both are handed in from the server.
    class ExperienceBottleManager {
    public:
        using GroundResolver = std::function<double(double x, double z)>;

        void set_ground_resolver(GroundResolver resolver) { ground_ = std::move(resolver); }

        // Throws a bottle from a point with an already aimed velocity.
        std::int32_t throw_bottle(std::int32_t owner, double x, double y, double z,
            double vx, double vy, double vz, float yaw, float pitch) {
            ThrownBottle bottle;
            bottle.id = next_id_++;
            bottle.owner = owner;
            bottle.x = x;
            bottle.y = y;
            bottle.z = z;
            bottle.vx = vx;
            bottle.vy = vy;
            bottle.vz = vz;
            bottle.yaw = yaw;
            bottle.pitch = pitch;
            random_uuid(bottle.uuid);

            bottles_.push_back(bottle);
            return bottle.id;
        }

        // A bottle of enchanting holds three points plus two rolls of zero to four.
        static std::int32_t bottle_value(std::uint32_t first_roll, std::uint32_t second_roll) {
            return 3 + static_cast<std::int32_t>(first_roll % 5u) +
                static_cast<std::int32_t>(second_roll % 5u);
        }

        // Places one orb holding the whole value. A bottle never carries enough to need the
        // split the game makes for larger awards, so one orb is the whole hand-out.
        std::int32_t drop_orbs(double x, double y, double z, std::int32_t value) {
            ExperienceOrb orb;
            orb.id = next_id_++;
            orb.x = x;
            orb.y = y;
            orb.z = z;
            orb.value = value;
            // The drift starts small and points a random way, which is what makes a splash
            // of orbs scatter instead of stacking in one spot.
            orb.vx = (random_unit() * 0.2 - 0.1) * 2.0;
            orb.vy = random_unit() * 0.2 * 2.0;
            orb.vz = (random_unit() * 0.2 - 0.1) * 2.0;
            random_uuid(orb.uuid);

            orbs_.push_back(orb);
            return orb.id;
        }

        void tick(const std::vector<PlayerPos>& players) {
            splashes_.clear();
            // A taken orb was reported to its client on the tick it was taken.
            orbs_.erase(std::remove_if(orbs_.begin(), orbs_.end(),
                [](const ExperienceOrb& orb) { return orb.collected_by != 0; }),
                orbs_.end());

            move_bottles(players);
            move_orbs(players);
        }

        const std::vector<ThrownBottle>& bottles() const { return bottles_; }
        const std::vector<ExperienceOrb>& orbs() const { return orbs_; }
        const std::vector<BottleSplash>& splashes() const { return splashes_; }

    private:
        static constexpr double kBottleGravity = 0.07;
        static constexpr double kBottleDrag = 0.99;
        static constexpr double kOrbGravity = 0.03;
        static constexpr double kOrbDrag = 0.98;
        static constexpr double kFollowRange = 8.0;
        static constexpr double kPickupRange = 1.0;
        static constexpr double kPlayerRadius = 0.4;
        static constexpr double kPlayerHeight = 1.8;
        // A bottle is checked every quarter block, so a fast throw cannot pass through the
        // ground between two ticks.
        static constexpr double kMaxStep = 0.25;
        static constexpr int kOrbLifetimeTicks = 6000;

        void move_bottles(const std::vector<PlayerPos>& players) {
            for (auto& bottle : bottles_) {
                const double speed = std::sqrt(bottle.vx * bottle.vx + bottle.vy * bottle.vy +
                    bottle.vz * bottle.vz);
                const int steps = std::max(1, static_cast<int>(std::ceil(speed / kMaxStep)));

                for (int step = 0; step < steps; ++step) {
                    bottle.x += bottle.vx / steps;
                    bottle.y += bottle.vy / steps;
                    bottle.z += bottle.vz / steps;

                    if (hits_player(bottle, players)) {
                        shatter(bottle);
                        break;
                    }
                    const double ground = ground_at(bottle.x, bottle.z);
                    if (bottle.y <= ground) {
                        bottle.y = ground;
                        shatter(bottle);
                        break;
                    }
                }

                if (!bottle.broken) {
                    bottle.vx *= kBottleDrag;
                    bottle.vz *= kBottleDrag;
                    bottle.vy = bottle.vy * kBottleDrag - kBottleGravity;
                }
            }

            bottles_.erase(std::remove_if(bottles_.begin(), bottles_.end(),
                [](const ThrownBottle& bottle) { return bottle.broken; }),
                bottles_.end());
        }

        void shatter(ThrownBottle& bottle) {
            bottle.broken = true;

            BottleSplash splash;
            splash.x = bottle.x;
            splash.y = bottle.y;
            splash.z = bottle.z;
            splashes_.push_back(splash);

            drop_orbs(bottle.x, bottle.y, bottle.z, bottle_value(next_random(), next_random()));
        }

        static bool hits_player(const ThrownBottle& bottle,
            const std::vector<PlayerPos>& players) {
            for (const auto& player : players) {
                if (player.id == 0 || player.id == bottle.owner) {
                    continue;
                }
                const double dx = player.x - bottle.x;
                const double dz = player.z - bottle.z;
                if (dx * dx + dz * dz > kPlayerRadius * kPlayerRadius) {
                    continue;
                }
                if (bottle.y < player.y || bottle.y > player.y + kPlayerHeight) {
                    continue;
                }
                return true;
            }
            return false;
        }

        void move_orbs(const std::vector<PlayerPos>& players) {
            for (auto& orb : orbs_) {
                if (++orb.age_ticks > kOrbLifetimeTicks) {
                    orb.collected_by = -1;
                    continue;
                }

                if (const PlayerPos* target = nearest_player(orb, players); target != nullptr) {
                    const double dx = target->x - orb.x;
                    const double dy = target->y + kPlayerHeight / 2.0 - orb.y;
                    const double dz = target->z - orb.z;
                    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);

                    if (distance <= kPickupRange) {
                        orb.collected_by = target->id;
                        continue;
                    }
                    if (distance > 1e-6) {
                        // The pull grows as the orb closes in, which is the curve the game
                        // uses to make the last block feel magnetic.
                        const double power = std::max(0.0, 1.0 - distance / kFollowRange);
                        const double pull = power * power * 0.1;
                        orb.vx += dx / distance * pull;
                        orb.vy += dy / distance * pull;
                        orb.vz += dz / distance * pull;
                    }
                }

                orb.vy -= kOrbGravity;
                orb.x += orb.vx;
                orb.y += orb.vy;
                orb.z += orb.vz;
                orb.vx *= kOrbDrag;
                orb.vy *= kOrbDrag;
                orb.vz *= kOrbDrag;

                const double ground = ground_at(orb.x, orb.z);
                if (orb.y <= ground) {
                    // The ground stops the fall and rubs off most of the slide, but an orb
                    // that is being pulled still keeps moving towards the player.
                    orb.y = ground;
                    if (orb.vy < 0.0) {
                        orb.vy = 0.0;
                    }
                    orb.vx *= 0.6;
                    orb.vz *= 0.6;
                }
            }
        }

        const PlayerPos* nearest_player(const ExperienceOrb& orb,
            const std::vector<PlayerPos>& players) const {
            const PlayerPos* best = nullptr;
            double best_distance = kFollowRange * kFollowRange;
            for (const auto& player : players) {
                if (player.id == 0) {
                    continue;
                }
                const double dx = player.x - orb.x;
                const double dy = player.y + kPlayerHeight / 2.0 - orb.y;
                const double dz = player.z - orb.z;
                const double distance = dx * dx + dy * dy + dz * dz;
                if (distance <= best_distance) {
                    best_distance = distance;
                    best = &player;
                }
            }
            return best;
        }

        double ground_at(double x, double z) const {
            return ground_ ? ground_(x, z) : 0.0;
        }

        double random_unit() {
            return static_cast<double>(next_random() % 10000u) / 10000.0;
        }

        std::uint32_t next_random() {
            rng_state_ = rng_state_ * 1664525u + 1013904223u;
            return rng_state_ >> 8;
        }

        void random_uuid(std::array<std::uint8_t, 16>& uuid) {
            for (auto& byte : uuid) {
                byte = static_cast<std::uint8_t>(next_random() & 0xFF);
            }
            uuid[6] = static_cast<std::uint8_t>((uuid[6] & 0x0F) | 0x40);
            uuid[8] = static_cast<std::uint8_t>((uuid[8] & 0x3F) | 0x80);
        }

        std::vector<ThrownBottle> bottles_;
        std::vector<ExperienceOrb> orbs_;
        std::vector<BottleSplash> splashes_;
        GroundResolver ground_;
        std::uint32_t rng_state_ = 0xC0FFEE11u;
        std::int32_t next_id_ = 6000;
    };

} // namespace terila::entity
