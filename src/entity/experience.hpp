#pragma once

#include <algorithm>
#include <cstdint>

namespace terila::entity {

    // The deepest level the curve is defined for. Past it the cumulative count no longer
    // fits the integer the packet carries.
    inline constexpr std::int32_t kMaxExperienceLevel = 21863;

    // Points gathered from zero up to the start of a level. The curve is flat for the first
    // levels and then steepens twice, which is what makes the early bar fill so quickly.
    inline std::int64_t experience_for_level(std::int32_t level) {
        if (level <= 0) {
            return 0;
        }
        const std::int64_t step = level;
        if (level <= 16) {
            return step * step + 6 * step;
        }
        if (level <= 31) {
            return (5 * step * step - 81 * step + 720) / 2;
        }
        return (9 * step * step - 325 * step + 4440) / 2;
    }

    // The level a total number of points has reached.
    inline std::int32_t level_for_experience(std::int64_t points) {
        std::int32_t low = 0;
        std::int32_t high = kMaxExperienceLevel;
        while (low < high) {
            const std::int32_t middle = low + (high - low + 1) / 2;
            if (experience_for_level(middle) <= points) {
                low = middle;
            }
            else {
                high = middle - 1;
            }
        }
        return low;
    }

    // How much of the bar is filled: the points past the level's floor over the width of
    // the level. The last level has no width left, so its bar stays empty.
    inline float experience_progress(std::int64_t points, std::int32_t level) {
        const std::int64_t floor = experience_for_level(level);
        const std::int64_t ceiling = experience_for_level(level + 1);
        if (ceiling <= floor) {
            return 0.0f;
        }
        const double filled = static_cast<double>(points - floor);
        const double width = static_cast<double>(ceiling - floor);
        return static_cast<float>(std::clamp(filled / width, 0.0, 1.0));
    }

} // namespace terila::entity
