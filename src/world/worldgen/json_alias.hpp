#pragma once

// The worldgen loaders read their files with the shared simdjson readers; one alias keeps the
// bodies short.

#include "data/json_dom.hpp"

namespace terila::world::worldgen {

    namespace json = terila::data::json;

} // namespace terila::world::worldgen
