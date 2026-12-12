#pragma once

#include "data/input_store.hpp"
#include "data/registry_data.hpp"
#include "protocol/varint.hpp"
#include "protocol/string.hpp"
#include "log/logger.hpp"

#include <cstdint>
#include <algorithm>
#include <string>
#include <vector>
#include <fstream>
#include <iterator>
#include <unordered_map>
#include <exception>
#include <simdjson.h>

#include "data/json_dom.hpp"

namespace terila::data {

	// Paths here are relative to the input root: the store decides whether that is a directory
	// or the table compiled into the binary.
	inline bool load_binary(std::vector<std::uint8_t>& out, const std::string& path) {
		if (!input::read(path, out)) {
			LOG_WARN(Data, "cannot open file: {}", path);
			return false;
		}

		if (out.empty()) {
			LOG_WARN(Data, "empty file: {}", path);
			return false;
		}

		LOG_TRACE(Data, "loaded {} bytes from {}", out.size(), path);
		return true;
	}

	inline bool load_command_tree(std::vector<std::uint8_t>& out, const std::string& path) {

		if (!load_binary(out, path)) {
			return false;
		}

		std::size_t i = 0;

		while (i < out.size() && (out[i] & 0x80)) ++i;

		if (i < out.size()) ++i;

		LOG_TRACE(Data, "stripping {} byte varint prefix from {}", i, path);
		out.erase(out.begin(), out.begin() + i);

		if (out.empty()) {
			LOG_WARN(Data, "empty after prefix strip: {}", path);
			return false;
		}

		LOG_DEBUG(Data, "command tree ready: {} bytes", out.size());
		return true;
	}

	// registries/dump/minecraft/data_component_type.json format:
	//   { registries: { entries: [ { id: "minecraft:enchantments", protocol_id: N } ] } }
	inline void load_data_component_ids(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		const json::Value entries = j.at("registries").at("entries");
		if (!j.contains("registries") || !entries.is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no registries.entries)", path);
			return;
		}

		for (const json::Value e : entries) {
			if (!e.contains("id") || !e.contains("protocol_id")) continue;
			out[e.at("id").text()] = static_cast<std::int32_t>(e.at("protocol_id").integer());
		}

		LOG_DEBUG(Data, "data component ids: {} entries", out.size());
	}

	// The command tree has to name its arguments with the parser ids of this exact
	// version, so they are read from the registry dump instead of being hardcoded.
	inline void load_command_argument_types(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
		load_data_component_ids(out, path);
	}

	inline void load_enchantment_ids(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		const json::Value entries = j.at("registries").at("entries");
		if (!j.contains("registries") || !entries.is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no registries.entries)", path);
			return;
		}

		for (const json::Value e : entries) {
			if (!e.contains("id") || !e.at("id").is_string()) continue;
			if (!e.contains("protocol_id")) continue;
			out[e.at("id").text()] = static_cast<std::int32_t>(e.at("protocol_id").integer());
		}

		LOG_DEBUG(Data, "enchantment_ids: {} entries", out.size());
	}

	// blocks/state_ids.json, one pass over the dump: the default state id and every
	// variant of the block sit in the same array entry.
	//   { data: [ { id, default_state_id, min_state_id, max_state_id, states: [...] } ] }
	inline void load_blocks(RegistryData& out, const std::string& path) {
		std::string text;
		if (!input::read_text(path, text)) {
			LOG_WARN(Data, "cannot open {}", path);
			return;
		}
		simdjson::padded_string json{ std::string_view(text) };

		simdjson::dom::parser parser;
		simdjson::dom::element doc;
		if (parser.parse(json).get(doc) != simdjson::SUCCESS) {
			LOG_WARN(Data, "parse failed: {}", path);
			return;
		}

		simdjson::dom::array data;
		if (doc["data"].get_array().get(data) != simdjson::SUCCESS) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (simdjson::dom::element entry : data) {
			std::string_view name;
			if (entry["id"].get_string().get(name) != simdjson::SUCCESS) continue;
			const std::string block{ name };

			std::int64_t state_id = -1;
			entry["default_state_id"].get_int64().get(state_id);
			if (state_id < 0) entry["min_state_id"].get_int64().get(state_id);
			if (state_id >= 0) {
				out.block_state_ids.try_emplace(block, static_cast<std::int32_t>(state_id));
			}

			simdjson::dom::array states;
			if (entry["states"].get_array().get(states) != simdjson::SUCCESS) continue;

			auto& variants = out.block_states[block];
			variants.reserve(states.size());
			for (simdjson::dom::element variant : states) {
				std::int64_t id = -1;
				if (variant["id"].get_int64().get(id) != simdjson::SUCCESS) continue;

				BlockStateInfo info;
				info.id = static_cast<std::int32_t>(id);
				simdjson::dom::object properties;
				if (variant["properties"].get_object().get(properties) == simdjson::SUCCESS) {
					for (auto property : properties) {
						std::string_view value;
						if (property.value.get_string().get(value) != simdjson::SUCCESS) continue;
						info.properties.emplace(std::string(property.key), std::string(value));
					}
				}
				variants.push_back(std::move(info));
			}
		}

		LOG_DEBUG(Data, "blocks: {} ids, {} variant tables",
			out.block_state_ids.size(), out.block_states.size());
	}

	// blocks/minecraft.json: every block kind with its hardness, joined to the state ids the
	// dig packets actually carry. Breaking asks for a state, so the join happens once here
	// instead of a name lookup per breaker tick.
	inline void load_block_break_info(RegistryData& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value entry : j.at("data")) {
			if (!entry.contains("id") || !entry.at("id").is_string()) continue;

			const std::string name = entry.at("id").text();
			BlockBreakInfo info;
			info.block = name;
			if (entry.contains("hardness")) {
				info.hardness = static_cast<float>(entry.at("hardness").number());
			}
			info.requires_correct_tool = entry.value("requires_correct_tool", false);

			if (const auto variants = out.block_states.find(name);
				variants != out.block_states.end()) {
				for (const auto& variant : variants->second) {
					out.block_break_info[variant.id] = info;
				}
				continue;
			}

			// Blocks without variants live at their single state id.
			if (const auto single = out.block_state_ids.find(name);
				single != out.block_state_ids.end()) {
				out.block_break_info[single->second] = info;
			}
		}

		LOG_DEBUG(Data, "block break info: {} states", out.block_break_info.size());
	}

	inline void add_block_tag(RegistryData& out,
		const std::unordered_map<std::string, std::vector<std::string>>& tags,
		const std::string& id, std::unordered_set<std::string>& visiting) {
		if (!visiting.insert(id).second) {
			return;   // a tag that reaches itself, which the data does not do but should not hang
		}
		const auto tag = tags.find(id);
		if (tag == tags.end()) {
			visiting.erase(id);
			return;
		}

		for (const auto& value : tag->second) {
			if (value.size() > 1 && value.front() == '#') {
				add_block_tag(out, tags, value.substr(1), visiting);
			}
			else {
				out.block_tags[value].insert(id);
			}
		}
		visiting.erase(id);
	}

	// tags/blocks.json: tool rules name tags, so breaking has to know which tags a block answers
	// to. The data is flat, but nested tags are expanded if they ever appear.
	inline void load_block_tags(RegistryData& out, const std::string& path) {
		std::string text;
		if (!input::read_text(path, text)) {
			LOG_WARN(Data, "cannot open {}", path);
			return;
		}

		std::unordered_map<std::string, std::vector<std::string>> tags;
		json::Document document;
		if (std::string error; !document.load_text(text, error)) {
			LOG_WARN(Data, "parse failed: {} ({})", path, error);
			return;
		}
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value entry : j.at("data")) {
			if (!entry.contains("id") || !entry.at("id").is_string() || !entry.contains("values"))
				continue;
			std::vector<std::string> values;
			for (const json::Value value : entry.at("values")) {
				if (value.is_string()) values.push_back(value.text());
			}
			tags[entry.at("id").text()] = std::move(values);
		}

		std::unordered_set<std::string> visiting;
		out.block_tags.reserve(tags.size() * 4);
		for (const auto& tag : tags) {
			visiting.clear();
			add_block_tag(out, tags, tag.first, visiting);
		}

		LOG_DEBUG(Data, "block tags: {} tags, {} blocks", tags.size(), out.block_tags.size());
	}

	// items/minecraft.json: an item's `minecraft:tool` component says which blocks it speeds up
	// and by how much, so breaking never has to guess a tool's worth from its name.
	inline void load_tool_rules(RegistryData& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value entry : j.at("data")) {
			if (!entry.contains("protocol_id") || !entry.contains("components")) continue;

			const json::Value components = entry.at("components");
			if (!components.contains("minecraft:tool")) {
				continue;
			}
			const json::Value tool = components.at("minecraft:tool");
			if (!tool.contains("rules") || !tool.at("rules").is_array()) {
				continue;
			}

			std::vector<world::ToolRule> rules;
			for (const json::Value rule : tool.at("rules")) {
				if (!rule.contains("blocks") || !rule.at("blocks").is_string()) continue;
				world::ToolRule parsed;
				parsed.blocks = rule.at("blocks").text();
				parsed.correct_for_drops = rule.value("correct_for_drops", false);
				parsed.speed = static_cast<float>(rule.value("speed", 1.0));
				rules.push_back(std::move(parsed));
			}

			if (!rules.empty()) {
				out.tool_rules[static_cast<std::int32_t>(
					entry.at("protocol_id").integer())] = std::move(rules);
			}
		}

		LOG_DEBUG(Data, "tool rules: {} items", out.tool_rules.size());
	}

	// worldgen/biomes.json format:
	//   { data: [ { id: "minecraft:badlands", protocol_id: N, data: {...} } ] }
	inline void load_biome_ids(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value e : j.at("data")) {
			if (!e.contains("id") || !e.at("id").is_string()) continue;
			if (!e.contains("protocol_id")) continue;

			out[e.at("id").text()] = static_cast<std::int32_t>(e.at("protocol_id").integer());
		}

		LOG_DEBUG(Data, "biome_ids: {} entries", out.size());
	}

	// entities/minecraft.json format:
	//   { data: [ { id: "minecraft:allay", protocol_id: N, ... } ] }
	inline void load_entity_type_ids(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value e : j.at("data")) {
			if (!e.contains("id") || !e.at("id").is_string()) continue;
			if (!e.contains("protocol_id")) continue;

			out[e.at("id").text()] = static_cast<std::int32_t>(e.at("protocol_id").integer());
		}

		LOG_DEBUG(Data, "entity_type_ids: {} entries", out.size());
	}

	// items/minecraft.json format:
	//   { data: [ { id: "minecraft:stone", protocol_id: N, ... } ] }
	inline void load_item_ids(std::unordered_map<std::string, std::int32_t>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value e : j.at("data")) {
			if (!e.contains("id") || !e.at("id").is_string()) continue;
			if (!e.contains("protocol_id")) continue;

			out[e.at("id").text()] = static_cast<std::int32_t>(e.at("protocol_id").integer());
		}

		LOG_DEBUG(Data, "item_ids: {} entries", out.size());
	}

	// Same file as the entity ids: category tells hostile mobs from passive ones.
	inline void load_entity_categories(std::unordered_map<std::string, std::string>& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		if (!j.contains("data") || !j.at("data").is_array()) {
			LOG_WARN(Data, "unexpected format in {} (no 'data' array)", path);
			return;
		}

		for (const json::Value e : j.at("data")) {
			if (!e.contains("id") || !e.at("id").is_string()) continue;
			if (!e.contains("category") || !e.at("category").is_string()) continue;

			out[e.at("id").text()] = e.at("category").text();
		}

		LOG_DEBUG(Data, "entity_categories: {} entries", out.size());
	}

	// worldgen/dimensions.json format (best-effort):
	//   - Array of { id: "minecraft:overworld", min_y, height, logical_height }
	//   - OR object keyed by "minecraft:overworld" / "overworld"
	inline void load_dimensions(DimensionInfo& out, const std::string& path) {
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
		const json::Value j{ document.root(), true };
		json::Value ow;

		if (j.contains("data") && j.at("data").is_array()) {
			for (const json::Value e : j.at("data")) {
				if (e.contains("id") && e.at("id").is_string() &&
					e.at("id").text() == "minecraft:overworld") {
					ow = e;
					break;
				}
			}
		}
		else if (j.is_array()) {
			for (const json::Value e : j) {
				if (e.contains("id") && e.at("id").is_string() &&
					e.at("id").text() == "minecraft:overworld") {
					ow = e;
					break;
				}
			}
		}
		else if (j.is_object()) {
			if (j.contains("minecraft:overworld"))      ow = j.at("minecraft:overworld");
			else if (j.contains("overworld"))           ow = j.at("overworld");
		}

		if (!ow.is_null()) {
			const json::Value body = ow.contains("data") && ow.at("data").is_object()
				? ow.at("data") : ow;
			if (body.contains("min_y"))
				out.min_y = static_cast<std::int32_t>(body.at("min_y").integer());
			if (body.contains("height"))
				out.height = static_cast<std::int32_t>(body.at("height").integer());
			if (body.contains("logical_height"))
				out.logical_height = static_cast<std::int32_t>(
					body.at("logical_height").integer());

			// The darkness window a monster needs: a uniform range, or one fixed value.
			if (body.contains("monster_spawn_light_level")) {
				const json::Value level = body.at("monster_spawn_light_level");
				if (level.is_number()) {
					out.monster_spawn_light_min = static_cast<int>(level.integer());
					out.monster_spawn_light_max = out.monster_spawn_light_min;
				}
				else if (level.is_object()) {
					out.monster_spawn_light_min =
						static_cast<int>(level.value("min_inclusive", 0));
					out.monster_spawn_light_max =
						static_cast<int>(level.value("max_inclusive", 7));
				}
			}
			out.monster_spawn_block_light_limit =
				static_cast<int>(body.value("monster_spawn_block_light_limit", 0));
		}
		else {
			LOG_WARN(Data, "overworld entry not found in {}", path);
		}

		LOG_DEBUG(Data, "overworld: min_y={} height={}", out.min_y, out.height);
	}

}
