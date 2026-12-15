#!/usr/bin/env python3
"""Generate libFuzzer dictionaries for the Terila fuzz targets.

Tokens come from three places:

  1. String literals in the C++ sources of the surface being fuzzed
     (protocol field names, SNBT keywords, command names, plugin keys).
  2. Registry ids from input/**/*.json (minecraft:stone, enchantment names,
     component names, biome names, ...) — the words a real client sends.
  3. A small hand-written list per format (SNBT type keywords, TRF magic).

Output: <out>/<target>.dict in libFuzzer format, one "token" per line.
Regenerate with:  python tools/fuzz_dict_gen.py [outdir]
The default outdir is tests/fuzz/dicts (gitignored — CI generates into a
scratch dir instead of committing the files).
"""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "tests" / "fuzz" / "dicts"

STRING_LITERAL = re.compile(r'"((?:[^"\\]|\\.){2,64})"')

# directories scanned per target; every quoted literal becomes a token
TARGET_SOURCES = {
    "fuzz_protocol": ["src/protocol", "src/network", "src/commands"],
    "fuzz_nbt": ["src/nbt", "src/item"],
    "fuzz_plugin": ["src/plugin", "src/data"],
    "fuzz_trf_decode": ["src/world/trf"],
    "fuzz_chunk": ["src/world/chunk_decoder.hpp", "src/world/chunk_encoder.hpp"],
    "all_fuzz": ["src/protocol", "src/nbt", "src/item", "src/plugin",
                 "src/world/trf", "src/commands"],
}

# registry jsons whose "id"/"name" strings are real client tokens
REGISTRY_GLOBS = {
    "blocks": "input/blocks/*.json",
    "items": "input/items/*.json",
    "enchantments": "input/enchantments/*.json",
    "entities": "input/entities/*.json",
    "damage_types": "input/damage_types/*.json",
    "biomes": "input/worldgen/biomes*.json",
    "registries": "input/registries/*.json",
}

SNBT_KEYWORDS = [
    "byte", "short", "int", "long", "float", "double", "string", "byte[]",
    "int[]", "long[]", "list", "compound", "{}", "[]", "0b", "0x",
    "true", "false", "minecraft:",
]

# SNBT / text-component keys that appear inside parsed values
TEXT_KEYS = [
    "text", "translate", "score", "selector", "keybind", "nbt", "json",
    "extra", "with", "insertion", "color", "bold", "italic", "underlined",
    "strikethrough", "obfuscated", "font", "hover_event", "click_event",
    "suggestion", "change_page", "run_command", "open_url", "open_file",
    "show_text", "show_item", "show_entity", "value", "score",
]

# TRF format constants worth mutating around
TRF_TOKENS = [
    "TERF", "TRF1", "\\x00\\x00", "\\xff\\xff",
]

BAD_TOKENS = {
    "", " ", "  ", "null", "true", "false", "return", "if", "for",
    "while", "sizeof", "static", "const", "void", "auto", "int", "char",
    "unsigned", "std::", "http", "https",
}

# Punctuation-only tokens that are real SNBT syntax, exempt from the
# expression-character filter below.
PUNCT_OK = {"{}", "[]", "byte[]", "int[]", "long[]"}

# Characters that mark a literal as code (log formats, expressions) rather
# than a token a client would send.
EXPR_CHARS = set("+-*/%<>=(){}\\'\"")


def sane(token: str) -> bool:
    if not (2 <= len(token) <= 64):
        return False
    if token in BAD_TOKENS:
        return False
    # keep tokens printable and free of format-hostile characters
    if any(ord(c) < 0x20 or ord(c) > 0x7E for c in token):
        return False
    if token.startswith(("LOG_", "State::", "Level::", "ErrorCode::")):
        return False
    # log-message fragments carry padding spaces; real tokens do not
    if token != token.strip():
        return False
    if token not in PUNCT_OK and any(c in EXPR_CHARS for c in token):
        return False
    return True


def cpp_literals(dirs) -> set:
    tokens = set()
    for entry in dirs:
        p = ROOT / entry
        files = [p] if p.is_file() else sorted(p.rglob("*"))
        for f in files:
            if f.suffix not in (".hpp", ".cpp", ".h"):
                continue
            try:
                text = f.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            for m in STRING_LITERAL.finditer(text):
                tok = m.group(1)
                if sane(tok):
                    tokens.add(tok)
    return tokens


def registry_ids() -> set:
    tokens = set()
    for key, pattern in REGISTRY_GLOBS.items():
        for f in sorted(ROOT.glob(pattern)):
            try:
                data = json.loads(f.read_text(encoding="utf-8", errors="replace"))
            except (OSError, json.JSONDecodeError):
                continue
            walk(data, tokens)
    return tokens


def walk(node, tokens: set, depth=0):
    if depth > 6:
        return
    if isinstance(node, dict):
        for k, v in node.items():
            if k in ("id", "name", "key", "identifier") and isinstance(v, str):
                if sane(v):
                    tokens.add(v)
            walk(v, tokens, depth + 1)
    elif isinstance(node, list):
        for v in node[:20000]:
            walk(v, tokens, depth + 1)
    elif isinstance(node, str):
        if node.startswith("minecraft:") and sane(node):
            tokens.add(node)


def escape(tok: str) -> str:
    return tok.replace("\\", "\\\\").replace('"', '\\"')


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    all_tokens = registry_ids()
    per_target = {}
    for target, sources in TARGET_SOURCES.items():
        toks = set(cpp_literals(sources))
        if target in ("fuzz_nbt", "fuzz_protocol", "all_fuzz"):
            toks.update(SNBT_KEYWORDS + TEXT_KEYS)
        if target in ("fuzz_trf_decode", "fuzz_chunk", "all_fuzz"):
            toks.update(TRF_TOKENS)
        if target == "all_fuzz":
            toks.update(all_tokens)
        per_target[target] = toks

    # registry ids go to every parser target: they are the words clients send
    for target in per_target:
        if target != "fuzz_trf_decode":
            per_target[target].update(all_tokens)

    for target, toks in sorted(per_target.items()):
        path = OUT / f"{target}.dict"
        lines = sorted(f'"{escape(t)}"' for t in toks if sane(t))
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"{path}: {len(lines)} tokens")
    return 0


if __name__ == "__main__":
    sys.exit(main())
