#!/usr/bin/env python3
"""Count decision points on both sides of the parity comparison.

    branch_count.py --jar <server.jar> --root <repo> [--output branches.json]

The vanilla number comes from the server jar's bytecode: every conditional
branch and every switch inside the world generation packages counts as one
decision point. `javap -c` only disassembles; nothing is decompiled.

The Terila number counts the same idea in the C++ sources under
`src/world/worldgen/`: `if`, `else`, `case`, ternary `?`, `&&` and `||`.
Both numbers are crude on purpose — they track how much of the vanilla
decision tree has been implemented, not whether any single branch agrees.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import zipfile

VANILLA_PREFIX = "net/minecraft/world/level/levelgen/"
TERILA_DIR = os.path.join("src", "world", "worldgen")

# Mnemonics javap prints for a decision: every conditional jump and both
# switch forms. Plain goto/jsr/ret are jumps, not decisions, so they stay out.
BRANCH_PATTERN = re.compile(
    r"^\s*\d+:\s+(if\w+|tableswitch|lookupswitch)\b")

# One decision point per token in the C++ sources. `?` covers the ternary;
# `?.` and `??` do not exist in this codebase, so a bare question mark is
# always the ternary's.
TERILA_PATTERNS = [
    re.compile(r"\bif\s*\("),
    re.compile(r"\belse\b"),
    re.compile(r"\bcase\b"),
    re.compile(r"\?"),
    re.compile(r"&&"),
    re.compile(r"\|\|"),
]


def count_terila(root):
    total = 0
    base = os.path.join(root, *TERILA_DIR.split("/"))
    for dirpath, _dirs, files in os.walk(base):
        for name in files:
            if not name.endswith((".hpp", ".cpp", ".h", ".cc")):
                continue
            with open(os.path.join(dirpath, name), encoding="utf-8",
                      errors="replace") as file:
                text = file.read()
            for pattern in TERILA_PATTERNS:
                total += len(pattern.findall(text))
    return total


def _javap_batch(jar, class_names):
    """Disassemble a batch of classes and count decision instructions."""
    if not class_names:
        return 0
    command = ["javap", "-c", "-p", "-cp", jar] + class_names
    result = subprocess.run(command, capture_output=True, text=True,
                            timeout=600)
    if result.returncode != 0:
        raise RuntimeError("javap failed: %s" % result.stderr.strip()[:400])
    return sum(1 for line in result.stdout.splitlines()
               if BRANCH_PATTERN.match(line))


def count_vanilla(jar):
    with zipfile.ZipFile(jar) as archive:
        classes = sorted(
            name[:-6].replace("/", ".")
            for name in archive.namelist()
            if name.startswith(VANILLA_PREFIX) and name.endswith(".class"))
    # javap takes many classes per call; batching keeps the process count low.
    total = 0
    batch_size = 200
    for start in range(0, len(classes), batch_size):
        total += _javap_batch(jar, classes[start:start + batch_size])
    return total, len(classes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--jar", help="vanilla server jar; omit to count Terila only")
    parser.add_argument("--root", default=".", help="repository root")
    parser.add_argument("--output", help="write the counts as JSON")
    args = parser.parse_args()

    counts = {"terila": count_terila(args.root)}
    if args.jar:
        vanilla, classes = count_vanilla(args.jar)
        counts["vanilla"] = vanilla
        counts["vanilla_classes"] = classes
        counts["vanilla_scope"] = VANILLA_PREFIX.rstrip("/")
    counts["terila_scope"] = "/".join(TERILA_DIR.split("/"))

    text = json.dumps(counts, indent=2, sort_keys=True)
    if args.output:
        with open(args.output, "w", encoding="utf-8", newline="\n") as file:
            file.write(text + "\n")
    print(text)


if __name__ == "__main__":
    sys.exit(main())
