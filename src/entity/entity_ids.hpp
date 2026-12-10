#pragma once

#include <atomic>
#include <cstdint>

namespace terila::entity {

    // Every body the world holds draws its id from this one counter. The four kinds used to
    // keep a range each - mobs from one, drops from five thousand, bottles from six, boats
    // from seven - so a session that spawned four thousand mobs reached the ids the drops
    // were handing out and two bodies ended up with one handle. The client knows a body by
    // the id alone, not by its kind, so one source is what keeps them apart. A worker may
    // build a body while the tick thread builds another, so the counter is atomic.
    inline std::int32_t next_entity_id() {
        static std::atomic<std::int32_t> counter{ 1 };
        return counter.fetch_add(1, std::memory_order_relaxed);
    }

} // namespace terila::entity
