#pragma once

// One column costs several separable things on the thread that builds it: the region read,
// decoding what the region holds, generating the baseline the overlay is diffed against,
// writing that overlay, relighting and encoding. Reporting only the total of the call hides
// which of them the io thread is actually paying for, and the next round of work is chosen
// from those numbers rather than from a guess.

#include <chrono>

namespace terila::world {

    struct ColumnStages {
        std::chrono::microseconds store{};
        std::chrono::microseconds decode{};
        std::chrono::microseconds generate{};
        std::chrono::microseconds overlay{};
        std::chrono::microseconds relight{};
        std::chrono::microseconds encode{};

        void add(const ColumnStages& other) noexcept {
            store += other.store;
            decode += other.decode;
            generate += other.generate;
            overlay += other.overlay;
            relight += other.relight;
            encode += other.encode;
        }

        void reset() noexcept { *this = ColumnStages{}; }

        // Every stage above belongs in the sum: one left out would make the total disagree
        // with the batch report and hide the very thing these numbers exist to show.
        std::chrono::microseconds total() const noexcept {
            return store + decode + generate + overlay + relight + encode;
        }
    };

} // namespace terila::world
