#pragma once

// Small readers over simdjson's DOM, for the data files the server reads at startup. simdjson
// only reads, so nothing here builds JSON text. A document and the parser that owns its buffer
// travel together: the element tree points into that buffer and must not outlive it.

#include <simdjson.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace terila::data::json {

    class Value;

    // The JSON text of one value, for the few callers that hand a subtree on as text.
    inline std::string dump(const Value& value);

    class Document {
    public:
        Document() = default;
        Document(const Document&) = delete;
        Document& operator=(const Document&) = delete;
        Document(Document&&) = default;
        Document& operator=(Document&&) = default;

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

    // One JSON string literal, quotes included. simdjson reads only, so the few files the
    // server writes build their text from this and plain concatenation.
    inline std::string quote(std::string_view text) {
        std::string out;
        out.reserve(text.size() + 2);
        out.push_back('"');
        for (const char c : text) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    constexpr char digits[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(digits[(c >> 4) & 0xF]);
                    out.push_back(digits[c & 0xF]);
                }
                else {
                    out.push_back(c);
                }
            }
        }
        out.push_back('"');
        return out;
    }

    // A missing member reads as an empty value: every accessor then answers its fallback, so
    // a loader can walk an optional part of the file without a check at each step.
    class Value {
    public:
        Value() = default;

        Value(simdjson::dom::element element, bool valid) noexcept
            : element_(element), valid_(valid) {
            if (valid) {
                has_array_ = element.get_array().get(array_) == simdjson::SUCCESS;
            }
        }

        // Range-for over an array: a loader that walked the old DOM with `for (auto& x : v)`
        // keeps its shape, and a value that is not an array yields an empty loop.
        class Iterator {
        public:
            explicit Iterator(simdjson::dom::array::iterator it) noexcept : it_(it) {}
            Value operator*() const { return Value{ *it_, true }; }
            Iterator& operator++() {
                ++it_;
                return *this;
            }
            bool operator!=(const Iterator& other) const { return it_ != other.it_; }

        private:
            simdjson::dom::array::iterator it_;
        };

        Iterator begin() const { return Iterator{ array_.begin() }; }
        Iterator end() const { return Iterator{ array_.end() }; }

        bool valid() const noexcept { return valid_; }
        explicit operator bool() const noexcept { return valid_; }

        bool is_object() const noexcept { return valid_ && element_.is_object(); }
        bool is_array() const noexcept { return valid_ && element_.is_array(); }
        bool is_null() const noexcept {
            return !valid_ || element_.is_null();
        }
        bool is_string() const noexcept {
            return valid_ && element_.type() == simdjson::dom::element_type::STRING;
        }

        bool is_boolean() const noexcept {
            return valid_ && element_.type() == simdjson::dom::element_type::BOOL;
        }

        bool is_integer() const noexcept {
            if (!valid_) return false;
            const auto type = element_.type();
            return type == simdjson::dom::element_type::INT64 ||
                type == simdjson::dom::element_type::UINT64;
        }

        bool is_number_float() const noexcept {
            return valid_ && element_.type() == simdjson::dom::element_type::DOUBLE;
        }

        std::string dump() const { return terila::data::json::dump(*this); }

        bool is_number() const noexcept {
            if (!valid_) return false;
            const auto type = element_.type();
            return type == simdjson::dom::element_type::INT64 ||
                type == simdjson::dom::element_type::UINT64 ||
                type == simdjson::dom::element_type::DOUBLE;
        }

        bool contains(std::string_view key) const noexcept {
            return valid_ && has(element_, key);
        }

        // A typo in a data file reads as the fallback, never as an error the loader has to
        // handle, which is how the game's own readers behave.
        template <class T>
        T value(std::string_view key, T fallback) const {
            const Value child = (*this)[key];
            if constexpr (std::is_same_v<T, std::string>) {
                return child.text(std::move(fallback));
            }
            else if constexpr (std::is_same_v<T, bool>) {
                return child.boolean(fallback);
            }
            else if constexpr (std::is_floating_point_v<T>) {
                return static_cast<T>(child.number(static_cast<double>(fallback)));
            }
            else if constexpr (std::is_integral_v<T>) {
                return static_cast<T>(child.integer(static_cast<std::int64_t>(fallback)));
            }
            else if constexpr (std::is_same_v<T, Value>) {
                return child.valid() ? child : fallback;
            }
            else {
                return fallback;
            }
        }

        template <class T>
        T get() const {
            if constexpr (std::is_same_v<T, std::string>) {
                return text();
            }
            else if constexpr (std::is_same_v<T, bool>) {
                return boolean();
            }
            else if constexpr (std::is_floating_point_v<T>) {
                return static_cast<T>(number());
            }
            else if constexpr (std::is_integral_v<T>) {
                return static_cast<T>(integer());
            }
            else {
                return T{};
            }
        }

        Value operator[](std::string_view key) const noexcept {
            if (!valid_) return Value{};
            return Value{ member(element_, key), has(element_, key) };
        }

        std::size_t size() const noexcept {
            if (!valid_) return 0;
            simdjson::dom::array array;
            if (element_.get_array().get(array) == simdjson::SUCCESS) return array.size();
            simdjson::dom::object object;
            if (element_.get_object().get(object) == simdjson::SUCCESS) return object.size();
            return 0;
        }

        Value at(std::string_view key) const { return (*this)[key]; }

        Value operator[](std::size_t index) const { return at(index); }

        Value at(std::size_t index) const {
            simdjson::dom::array array;
            if (!valid_ || element_.get_array().get(array) != simdjson::SUCCESS) return Value{};
            std::size_t seen = 0;
            for (simdjson::dom::element child : array) {
                if (seen++ == index) return Value{ child, true };
            }
            return Value{};
        }

        std::vector<Value> items() const {
            std::vector<Value> out;
            simdjson::dom::array array;
            if (!valid_ || element_.get_array().get(array) != simdjson::SUCCESS) return out;
            for (simdjson::dom::element child : array) {
                out.emplace_back(child, true);
            }
            return out;
        }

        // Every member as {key, value}, for the objects whose keys are data.
        std::vector<std::pair<std::string, Value>> members() const {
            std::vector<std::pair<std::string, Value>> out;
            simdjson::dom::object object;
            if (!valid_ || element_.get_object().get(object) != simdjson::SUCCESS) return out;
            for (const auto& field : object) {
                out.emplace_back(std::string(field.key), Value{ field.value, true });
            }
            return out;
        }

        std::string text(std::string fallback = {}) const {
            std::string_view out;
            if (!valid_ || element_.get_string().get(out) != simdjson::SUCCESS) {
                return fallback;
            }
            return std::string(out);
        }

        double number(double fallback = 0.0) const {
            double out = 0.0;
            if (!valid_) return fallback;
            if (element_.get_double().get(out) == simdjson::SUCCESS) return out;
            // A whole number is legal wherever the game writes a decimal, so both spellings
            // of a number read the same.
            std::int64_t whole = 0;
            if (element_.get_int64().get(whole) == simdjson::SUCCESS) {
                return static_cast<double>(whole);
            }
            std::uint64_t count = 0;
            if (element_.get_uint64().get(count) == simdjson::SUCCESS) {
                return static_cast<double>(count);
            }
            return fallback;
        }

        std::int64_t integer(std::int64_t fallback = 0) const {
            std::int64_t out = 0;
            if (!valid_) return fallback;
            if (element_.get_int64().get(out) == simdjson::SUCCESS) return out;
            std::uint64_t count = 0;
            if (element_.get_uint64().get(count) == simdjson::SUCCESS) {
                return static_cast<std::int64_t>(count);
            }
            double decimal = 0.0;
            if (element_.get_double().get(decimal) == simdjson::SUCCESS) {
                return static_cast<std::int64_t>(decimal);
            }
            return fallback;
        }

        bool boolean(bool fallback = false) const {
            bool out = false;
            if (!valid_ || element_.get_bool().get(out) != simdjson::SUCCESS) return fallback;
            return out;
        }

        simdjson::dom::element element() const noexcept { return element_; }

    private:
        simdjson::dom::element element_{};
        simdjson::dom::array array_{};
        bool valid_ = false;
        bool has_array_ = false;
    };

    inline std::string dump(const Value& value) {
        if (!value.valid() || value.is_null()) {
            return "null";
        }
        if (value.is_string()) {
            return quote(value.text());
        }
        if (value.is_boolean()) {
            return value.boolean() ? "true" : "false";
        }
        if (value.is_integer()) {
            return std::to_string(value.integer());
        }
        if (value.is_number()) {
            char text[32];
            std::snprintf(text, sizeof(text), "%.17g", value.number());
            return text;
        }
        if (value.is_array()) {
            std::string out = "[";
            bool first = true;
            for (const Value child : value) {
                if (!first) {
                    out.push_back(',');
                }
                first = false;
                out += dump(child);
            }
            out.push_back(']');
            return out;
        }
        if (value.is_object()) {
            std::string out = "{";
            bool first = true;
            for (const auto& [key, child] : value.members()) {
                if (!first) {
                    out.push_back(',');
                }
                first = false;
                out += quote(key);
                out.push_back(':');
                out += dump(child);
            }
            out.push_back('}');
            return out;
        }
        return "null";
    }

    // An array with no members, for the defaults a loader used to spell as Json::array().
    inline Value empty_array() {
        static const std::unique_ptr<Document> document = [] {
            auto fresh = std::make_unique<Document>();
            std::string error;
            if (!fresh->load_text("[]", error)) {
                return std::unique_ptr<Document>{};
            }
            return fresh;
        }();
        return document ? Value{ document->root(), true } : Value{};
    }

} // namespace terila::data::json
