#pragma once

// Small readers over simdjson's DOM, for the data files the server reads at startup. simdjson
// only reads, so nothing here builds JSON text. A document and the parser that owns its buffer
// travel together: the element tree points into that buffer and must not outlive it.

#include <simdjson.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace terila::data::json {

    class Document {
    public:
        Document() = default;
        Document(const Document&) = delete;
        Document& operator=(const Document&) = delete;

        bool load_text(std::string_view text, std::string& error) {
            const simdjson::padded_string padded{ text };
            const auto code = parser_.parse(padded).get(root_);
            if (code != simdjson::SUCCESS) {
                error = simdjson::error_message(code);
                return false;
            }
            return true;
        }

        bool load_file(const std::filesystem::path& path, std::string& error) {
            const auto code = parser_.load(path.string().c_str()).get(root_);
            if (code != simdjson::SUCCESS) {
                error = simdjson::error_message(code);
                return false;
            }
            return true;
        }

        simdjson::dom::element root() const noexcept { return root_; }

    private:
        simdjson::dom::parser parser_;
        simdjson::dom::element root_{};
    };

    inline bool has(simdjson::dom::element object, std::string_view key) {
        return object[key].error() == simdjson::SUCCESS;
    }

    // The member itself, or a null element when it is absent, so nested lookups can chain.
    inline simdjson::dom::element member(simdjson::dom::element object, std::string_view key) {
        simdjson::dom::element value{};
        if (object[key].get(value) != simdjson::SUCCESS) {
            return simdjson::dom::element{};
        }
        return value;
    }

    // A missing member, a null and a value of another type all leave the fallback in place.
    inline std::string string_or(simdjson::dom::element object, std::string_view key,
        std::string fallback = {}) {

        std::string_view value;
        if (object[key].get_string().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return std::string(value);
    }

    inline double number_or(simdjson::dom::element object, std::string_view key, double fallback) {
        double value = 0.0;
        if (object[key].get_double().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline std::int64_t integer_or(simdjson::dom::element object, std::string_view key,
        std::int64_t fallback) {

        std::int64_t value = 0;
        if (object[key].get_int64().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline bool bool_or(simdjson::dom::element object, std::string_view key, bool fallback) {
        bool value = false;
        if (object[key].get_bool().get(value) != simdjson::SUCCESS) {
            return fallback;
        }
        return value;
    }

    inline simdjson::dom::array array_or_empty(simdjson::dom::element object,
        std::string_view key, bool& found) {

        simdjson::dom::array value;
        found = object[key].get_array().get(value) == simdjson::SUCCESS;
        return value;
    }

} // namespace terila::data::json
