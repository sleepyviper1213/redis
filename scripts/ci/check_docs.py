#!/usr/bin/env python3
"""Checks on docs/ that need no network (run by .github/workflows/docs.yml).

    python scripts/ci/check_docs.py

1. Every relative Markdown link points at a file or folder that exists.
2. Every TC, DX and LI ID is defined once: a table row that starts with the ID
   in a feature's test_plan.md (TC, LI) or design.md (DX). IDs are never
   reused (docs/features/README.md, "ID ranges").
3. Every TC ID cited under test/ is defined in a test plan.
4. Every folder in docs/features/ is listed in its README.md.
"""
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
DOCS = ROOT / "docs"
errors = []


def md_files():
    files = [p for p in DOCS.rglob("*.md")]
    files += [ROOT / n for n in ("README.md", "CHANGELOG.md", "CONTRIBUTING.md")]
    return [p for p in files if p.exists()]


def check_links():
    link = re.compile(r"\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
    for path in md_files():
        in_fence = False
        for no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if line.lstrip().startswith("```"):
                in_fence = not in_fence
                continue
            if in_fence:
                continue
            line = re.sub(r"`[^`]*`", "", line)  # inline code is not a link
            for target in link.findall(line):
                if re.match(r"^([a-z]+:|#|<)", target):
                    continue
                file_part = target.split("#", 1)[0]
                if file_part and not (path.parent / file_part).resolve().exists():
                    errors.append(f"{path.relative_to(ROOT).as_posix()}:{no}: broken link {target}")


def check_ids():
    kinds = {"TC": "test_plan.md", "LI": "test_plan.md", "DX": "design.md"}
    row = re.compile(r"^\|\s*(TC|DX|LI)-(\d+[a-z]?)\s*\|")
    defined = defaultdict(list)
    for path in (DOCS / "features").rglob("*.md"):
        for no, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            m = row.match(line)
            if m and path.name == kinds[m.group(1)]:
                defined[f"{m.group(1)}-{m.group(2)}"].append(f"{path.relative_to(ROOT).as_posix()}:{no}")
    for ident, places in sorted(defined.items()):
        if len(places) > 1:
            errors.append(f"{ident} defined {len(places)} times: {', '.join(places)}")

    known = {re.sub(r"[a-z]$", "", i) for i in defined}
    # Legacy IDs keep their numbers (docs/features/README.md): TC-001 to TC-027
    # live in docs/test/test_plan_and_report.md, TC-1001 and up in feature plans
    # or the master plan.
    known |= {f"TC-{n:03d}" for n in range(1, 28)}
    known |= {f"TC-{n}" for n in range(1000, 3000)}
    cited = re.compile(r"\bTC-(\d+)")
    for path in (ROOT / "test").rglob("*"):
        if not path.is_file() or path.suffix not in {".cpp", ".hpp", ".tpp", ".sh", ".py", ".txt"}:
            continue
        for no, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            for num in cited.findall(line):
                if f"TC-{num}" not in known:
                    errors.append(f"{path.relative_to(ROOT).as_posix()}:{no}: TC-{num} is in no test plan")


def check_index():
    readme = (DOCS / "features" / "README.md").read_text(encoding="utf-8")
    for folder in sorted((DOCS / "features").iterdir()):
        if folder.is_dir() and not folder.name.startswith("_") and f"({folder.name}/)" not in readme:
            errors.append(f"docs/features/README.md does not list {folder.name}/")


check_links()
check_ids()
check_index()
# Problems that predate this check, one substring per line. Fix the doc, then
# delete its line; a line that matches nothing is itself an error.
known_file = ROOT / "scripts" / "ci" / "docs_known_problems.txt"
known_lines = []
if known_file.exists():
    known_lines = [l.strip() for l in known_file.read_text(encoding="utf-8").splitlines()
                   if l.strip() and not l.startswith("#")]
used = set()
remaining = []
for e in errors:
    hit = next((k for k in known_lines if k in e.replace("\\", "/")), None)
    if hit:
        used.add(hit)
    else:
        remaining.append(e)
remaining += [f"scripts/ci/docs_known_problems.txt: stale entry '{k}'" for k in known_lines if k not in used]
errors = remaining

for e in errors:
    print(e, file=sys.stderr)
if errors:
    print(f"{len(errors)} problem(s)", file=sys.stderr)
    sys.exit(1)
print("docs: links, IDs and feature index are consistent")
