#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Check the links between the files of this repository, including headings.

Links to other web sites are not checked.
"""
import os
import re
import subprocess
import sys

os.chdir(os.path.dirname(os.path.abspath(__file__)) + "/..")


def anchors(text):
    """Names that GitHub gives to the headings."""
    seen, names = {}, set()
    text = re.sub(r"```.*?```", "", text, flags=re.S)
    for head in re.findall(r"^#+ (.*)$", text, flags=re.M):
        head = re.sub(r"[`*]|\[([^\]]*)\]\([^)]*\)", lambda m: m[1] or "", head)
        name = re.sub(r"[^\w\- ]", "", head.strip().lower()).replace(" ", "-")
        count = seen.get(name, 0)
        seen[name] = count + 1
        names.add(f"{name}-{count}" if count else name)
    return names


def read(name):
    with open(name, encoding="utf-8") as f:
        return f.read()


names = subprocess.run(["git", "ls-files", "-z", "*.md"], check=True,
                       capture_output=True).stdout.decode().split("\0")
total = bad = 0
for name in filter(None, names):
    text = re.sub(r"```.*?```", "", read(name), flags=re.S)
    links = re.findall(r"\]\(([^)\s]+)\)", text)
    links += re.findall(r'(?:src|href)="([^"]+)"', text)
    for link in links:
        if re.match(r"[a-z]+:", link):
            continue
        total += 1
        path, _, anchor = link.partition("#")
        target = name
        if path:
            target = os.path.normpath(os.path.join(os.path.dirname(name), path))
        if not os.path.exists(target):
            print(f"{name}: {link} does not exist")
            bad += 1
        elif anchor and target.endswith(".md") and \
                anchor not in anchors(read(target)):
            print(f"{name}: {link}: no such heading")
            bad += 1
print(f"{total} links, {bad} wrong")
sys.exit(bad > 0)
