#pragma once

// The lighting and collision answers of every block state, read from the game's own block
// data. It lives apart from the rest of the registry loader because it needs nothing but the
// JSON reader, so the light engine's tests can check it without the whole data layer.

#include "data/input_store.hpp"
#include "data/json_dom.hpp"
#include "data/registry_data.hpp"
#include "log/logger.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

namespace terila::data {

    inline void load_block_light(RegistryData& out, const std::string& path) {
        std::string text;
        if (!input::read_text(path, text)) {
            LOG_WARN(Data, "cannot open {}", path);
            return;
        }

        json::Document document;
        if (std::string error; !document.load_text(text, error)) {
            LOG_WARN(Data, "parse failed: {} ({})", path, error);
            return;
        }

        const json::Value root{ document.root(), true };
        if (!root["data"].is_array()) {
            LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
            return;
        }

        for (const json::Value entry : root["data"]) {
            if (!entry.contains("id")) continue;

            BlockLightInfo info;
            info.emission = static_cast<std::uint8_t>(std::clamp<std::int64_t>(
                entry.value("light_emission", std::int64_t{ 0 }), 0, 15));
            const bool solid_render = entry.value("is_solid_render", false);
            const bool permeable = entry.value("is_light_permeable", false);
            // A full render shape takes away all fifteen levels. Anything else that is
            // not an occluding shape lets the sky straight down and takes nothing away;
            // everything else costs the one level every cell costs a light entering it.
            const bool sky_down = permeable && !entry.value("can_occlude", true);
            info.dampening = static_cast<std::uint8_t>(
                solid_render ? 15 : (sky_down ? 0 : 1));
            info.sky_down = sky_down;
            info.collides = entry.value("has_collision", true);

            const auto store = [&out, &info](std::int64_t id) {
                if (id >= 0) {
                    out.block_light[static_cast<std::int32_t>(id)] = info;
                }
            };
            const json::Value states = entry["states"];
            if (states.is_array()) {
                for (const json::Value state : states) {
                    if (state.contains("id")) {
                        store(state.at("id").integer());
                    }
                }
            }
            else {
                store(entry["default_state"]["id"].integer(-1));
            }
        }

        LOG_DEBUG(Data, "block light: {} states", out.block_light.size());
    }

} // namespace terila::data
