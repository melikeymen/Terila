#pragma once

#include <cstdint>

namespace terila::sdk {

    // Every host function answers this one shape: zero is success, a positive value is
    // success with a note, and a negative value is a failure whose magnitude indexes that
    // function's own error table.
    //
    // A call the SDK does not make because the plugin was not granted the service is not a
    // host failure, so it is carried as "skipped" instead of an invented code: the plugin
    // can tell "no permission" from "the host said no".
    class Status {
    public:
        constexpr Status() noexcept = default;
        constexpr Status(std::int32_t code) noexcept : code_{ code } {}

        static constexpr Status skipped() noexcept {
            Status status;
            status.skipped_ = true;
            return status;
        }

        // True when the host accepted the call. A skipped call is never ok.
        [[nodiscard]] constexpr bool is_ok() const noexcept { return !skipped_ && code_ >= 0; }

        // False when the service handle was zero, so the plugin can tell an empty answer from
        // a missing grant.
        [[nodiscard]] constexpr bool service_present() const noexcept { return !skipped_; }

        [[nodiscard]] constexpr std::int32_t code() const noexcept { return code_; }

        explicit constexpr operator bool() const noexcept { return is_ok(); }

    private:
        std::int32_t code_ = 0;
        bool skipped_ = false;
    };

} // namespace terila::sdk
