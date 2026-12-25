#!/usr/bin/env python3
"""Builds the villager tables from the game data.

Three checked-in sources:
  * input/registries/dump/minecraft/villager_profession.json -- the careers a villager may have
  * input/registries/dump/minecraft/trade_set.json           -- the offers each career level rolls
  * input/registries/dump/minecraft/villager_trade.json      -- one row per trade
  * input/tags/villager_trades.json                          -- which trades a level may pick from

A trade that only some villagers may offer (`merchant_predicate`) or whose result carries more
than its item (`given_item_modifier`, the explorer maps and the random enchantments) needs
systems this server does not have yet, so those rows are left out; the run prints how many.

That omission is deliberate (#82):
  * the 27 biome-conditional trades need the biome under the villager at offer time, which
    the trade executor does not sample;
  * the 34 decorated trades need item modifiers — explorer maps point at a structure, the
    enchanted results need the enchantment component plumbing — neither of which the trade
    stock interface can express.
Covering them means extending `villager_data.hpp` with predicate/modifier fields and the
`TradeStock` executor with component-aware gives; until then the plain 330 trades are the
complete offer set.

    python tools/extract_villager_data.py
"""

import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# A checkout may hold one directory per release; point TERILA_INPUT_DIR at the one to read.
INPUT = os.environ.get("TERILA_INPUT_DIR", os.path.join(ROOT, "input"))
DUMPS = os.path.join(INPUT, "registries/dump/minecraft")
TAGS = os.path.join(INPUT, "tags/villager_trades.json")


def load(name):
    path = os.path.join(DUMPS, name + ".json")
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)["registries"]["entries"]


def load_tags():
    with open(TAGS, encoding="utf-8") as handle:
        return {entry["id"]: entry["values"] for entry in json.load(handle)["data"]}


def item_count(spec):
    count = spec.get("count", 1)
    if isinstance(count, dict):
        # A range is rolled per offer; the table stores its lower bound.
        return int(count.get("min", 1))
    return int(count)


def trade_rows():
    """Rows ready for the C++ table, plus a map from trade id to its index."""
    tags = load_tags()
    skipped_predicate = 0
    skipped_modifier = 0
    rows = []
    for entry in load("villager_trade"):
        data = entry["data"]
        if "merchant_predicate" in data:
            skipped_predicate += 1
            continue
        if "given_item_modifier" in data:
            skipped_modifier += 1
            continue

        wants = data["wants"]
        extra = data.get("additional_wants")
        gives = data["gives"]
        rows.append({
            "id": entry["id"],
            "wants": wants["id"],
            "wants_count": item_count(wants),
            "extra": extra["id"] if extra else "",
            "extra_count": item_count(extra) if extra else 0,
            "gives": gives["id"],
            "gives_count": item_count(gives),
            "max_uses": max(int(data.get("max_uses", 4)), 1),
            "xp": max(int(data.get("xp", 1)), 0),
            "discount": float(data.get("reputation_discount", 0.0)),
        })

    rows.sort(key=lambda row: row["id"])
    index = {row["id"]: position for position, row in enumerate(rows)}
    unused_tags = [tag for tag in tags if tag not in index and not tag.startswith("minecraft:")]
    if unused_tags:
        print("warning: %d trade tags resolve to nothing" % len(unused_tags))
    print("trades: %d kept, %d biome-only, %d decorated"
          % (len(rows), skipped_predicate, skipped_modifier))
    return rows, index


def set_rows(trade_index):
    """One row per career level, with the trade indices it rolls an offer from."""
    tags = load_tags()
    sets = []
    for entry in load("trade_set"):
        ident = entry["id"]
        match = re.fullmatch(r"(minecraft:[a-z_]+)/level_([1-5])", ident)
        if match is None:
            # The wandering trader's sets (buying, common, uncommon) are not a career level.
            if not ident.startswith("minecraft:wandering_trader/"):
                print("warning: trade set %s has an unexpected name" % ident)
            continue
        profession, level = match.groups()
        # A trade set names its members through a tag, written with the tag's own '#'.
        # A level is kept even when every one of its trades was left out, so the career
        # ladder stays whole and an empty level simply offers nothing.
        members = [trade_index[trade]
                   for trade in tags.get(entry["data"]["trades"].lstrip("#"), [])
                   if trade in trade_index]
        sets.append({
            "profession": profession,
            "level": int(level),
            "amount": max(int(entry["data"].get("amount", 1)), 1),
            "trades": members,
        })
    sets.sort(key=lambda row: (row["profession"], row["level"]))
    return sets


def write(out, trades, sets):
    with_trades = {row["profession"] for row in sets}
    professions = [entry["id"] for entry in load("villager_profession")]
    professions.sort(key=lambda ident: 0 if ident == "minecraft:none" else 1)

    lines = [
        "#pragma once",
        "",
        "// Generated by tools/extract_villager_data.py - do not edit by hand.",
        "//",
        "// The villagers' careers and the offers each career level rolls: what a trade takes,",
        "// what it hands back, how many times it may be sold and what it pays the villager.",
        "//",
        "// Deliberately absent (#82): the biome-conditional trades, which need the biome",
        "// under the villager, and the decorated ones, whose results carry item modifiers",
        "// (explorer maps, enchantments) the trade executor cannot express yet.",
        "",
        "#include <cstdint>",
        "#include <string_view>",
        "",
        "namespace terila::entity::data {",
        "",
        "    struct VillagerProfessionSpec {",
        "        std::string_view id;",
        "        bool sells;   // a career with trades; none and nitwit have none",
        "    };",
        "",
        "    struct VillagerTradeSpec {",
        "        std::string_view wants;      // the item the first cost is paid in",
        "        int wants_count = 1;",
        "        std::string_view extra;      // the second cost, empty when there is one item",
        "        int extra_count = 0;",
        "        std::string_view gives;",
        "        int gives_count = 1;",
        "        int max_uses = 4;",
        "        int xp = 1;",
        "        float price_multiplier = 0.0f;   // reputation_discount, the price's own scale",
        "    };",
        "",
        "    struct VillagerTradeSetSpec {",
        "        std::string_view profession;",
        "        std::uint8_t level = 1;",
        "        std::uint8_t amount = 1;    // how many of the rows below an offer picks",
        "        std::uint16_t begin = 0;",
        "        std::uint16_t count = 0;",
        "    };",
        "",
        "    inline constexpr VillagerProfessionSpec kVillagerProfessions[] = {",
    ]
    for ident in professions:
        lines.append('        { "%s", %s },'
                     % (ident, "true" if ident in with_trades else "false"))
    lines.extend([
        "    };",
        "",
        "    inline constexpr VillagerTradeSpec kVillagerTrades[] = {",
    ])
    for row in trades:
        lines.append(
            '        { "%s", %d, "%s", %d, "%s", %d, %d, %d, %.3ff },'
            % (row["wants"], row["wants_count"], row["extra"], row["extra_count"],
               row["gives"], row["gives_count"], row["max_uses"], row["xp"],
               row["discount"]))
    lines.extend([
        "    };",
        "",
        "    inline constexpr VillagerTradeSetSpec kVillagerTradeSets[] = {",
    ])
    begin = 0
    for row in sets:
        lines.append('        { "%s", %d, %d, %d, %d },'
                     % (row["profession"], row["level"], row["amount"], begin,
                        len(row["trades"])))
        begin += len(row["trades"])
    pool = ", ".join(str(trade) for row in sets for trade in row["trades"])
    lines.extend([
        "    };",
        "",
        "    // The trades a level rolls its offers from, laid out in the order the sets name",
        "    // them.",
        "    inline constexpr std::uint16_t kVillagerTradePool[] = {",
        "        " + pool + ("," if pool else "0,"),
        "    };",
        "",
        "    inline const VillagerTradeSetSpec* find_trade_set(std::string_view profession,",
        "        int level) {",
        "        for (const auto& set : kVillagerTradeSets) {",
        "            if (set.profession == profession && set.level == level) {",
        "                return &set;",
        "            }",
        "        }",
        "        return nullptr;",
        "    }",
        "",
        "} // namespace terila::entity::data",
        "",
    ])

    with open(out, "w", encoding="utf-8") as handle:
        handle.write("\n".join(lines))
    print("wrote %s: %d professions, %d trades, %d trade sets"
          % (out, len(professions), len(trades), len(sets)))


def main():
    out = os.path.join(ROOT, "src/entity/villager_data.hpp")
    if len(sys.argv) > 1:
        out = sys.argv[1]
    trades, index = trade_rows()
    sets = set_rows(index)
    write(out, trades, sets)


if __name__ == "__main__":
    main()
