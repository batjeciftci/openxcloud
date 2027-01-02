#!/bin/bash
# Mechanical repository hygiene gate (fast, deterministic, <1s):
#   1. Zero U+2014 em dashes in tracked text files (code, headers, docs, scripts, workflows).
#   2. Zero nlohmann::json::value() / two-arg .value(key, default) in packages/cast/src/ and packages/companion/src/.
#   3. Zero 64-bit std::atomic or thread_local in packages/*/src/ and platforms/tizen/ (Tizen 5.5 WASM safety).
#   4. Zero dlclose() in platforms/android/ (Android M+ system library unloading trap).
#   5. Zero AI Co-Authored-By trailers on commits since origin/main.
#   6. Zero std::move( inside defer_ui_worker_transition/queue_ui_worker_transition lambda captures.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
exec python3 - "$repo" <<'PY'
import pathlib
import re
import subprocess
import sys

repo = pathlib.Path(sys.argv[1])
errors = []

BINARY_EXTS = {
    ".png", ".jpg", ".jpeg", ".gif", ".ico", ".webp", ".bmp",
    ".ttf", ".otf", ".woff", ".woff2",
    ".wasm", ".apk", ".ipk", ".wgt", ".pdf", ".zip", ".gz", ".jar", ".so", ".a", ".o",
}
CXX_EXTS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx"}

COMMENT_OR_STRING_RE = re.compile(
    r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
    re.DOTALL,
)


def strip_comments_and_strings(text: str) -> str:
    def repl(match: re.Match) -> str:
        s = match.group(0)
        return "\n" * s.count("\n")

    return COMMENT_OR_STRING_RE.sub(repl, text)


def line_no_at(text: str, pos: int) -> int:
    return text.count("\n", 0, pos) + 1


tracked = subprocess.check_output(
    ["git", "-C", str(repo), "ls-files", "-z"],
).split(b"\x00")
tracked_paths = [p.decode("utf-8", "surrogateescape") for p in tracked if p]

# 1. Zero U+2014 em dashes across tracked text files.
em_dash_bytes = "\u2014".encode("utf-8")
for rel in tracked_paths:
    full = repo / rel
    if not full.is_file() or full.suffix.lower() in BINARY_EXTS:
        continue
    raw = full.read_bytes()
    if b"\x00" in raw:
        continue
    if em_dash_bytes in raw:
        text = raw.decode("utf-8", "replace")
        for idx, line in enumerate(text.splitlines(), 1):
            if "\u2014" in line:
                errors.append(f"{rel}:{idx}: forbidden U+2014 em dash")

# 2. Zero nlohmann::json::value() in packages/cast/src/ and packages/companion/src/.
json_value_re = re.compile(
    r"\bnlohmann::json::value\s*\(|(?:\.|->)value\s*\([^()\n]*,",
)
for rel in tracked_paths:
    if not (
        rel.startswith("packages/cast/src/")
        or rel.startswith("packages/companion/src/")
    ):
        continue
    full = repo / rel
    if not full.is_file() or full.suffix.lower() not in CXX_EXTS:
        continue
    stripped = strip_comments_and_strings(full.read_text(encoding="utf-8", errors="replace"))
    for m in json_value_re.finditer(stripped):
        errors.append(
            f"{rel}:{line_no_at(stripped, m.start())}: forbidden nlohmann::json::value() "
            "(use explicit type-checked JSON helper)"
        )

# 3. Zero 64-bit std::atomic or thread_local in Tizen-linked/shared C++ layers (excluding tests/).
# Allowlist:
#   - packages/storage/src/platform/atomic64.hpp: the Tizen-safe wrapper itself (#if !__EMSCRIPTEN__)
#   - packages/xbox/src/http.cpp: POSIX/libcurl HTTP client (excluded on Tizen, which builds tizen_http.cpp)
ATOMIC64_ALLOW = {"packages/storage/src/platform/atomic64.hpp"}
THREAD_LOCAL_ALLOW = {"packages/xbox/src/http.cpp"}

atomic64_re = re.compile(
    r"\bstd::atomic\s*<\s*(?:std::)?(?:u?int64_t|u?int_(?:fast|least)64_t|long\s+long|unsigned\s+long\s+long)\s*>"
)
thread_local_re = re.compile(r"\bthread_local\b")

for rel in tracked_paths:
    in_pkg_src = rel.startswith("packages/") and "/src/" in rel
    in_tizen_prod = rel.startswith("platforms/tizen/") and not rel.startswith("platforms/tizen/tests/")
    if not (in_pkg_src or in_tizen_prod):
        continue
    full = repo / rel
    if not full.is_file() or full.suffix.lower() not in CXX_EXTS:
        continue
    stripped = strip_comments_and_strings(full.read_text(encoding="utf-8", errors="replace"))
    if rel not in ATOMIC64_ALLOW:
        for m in atomic64_re.finditer(stripped):
            errors.append(
                f"{rel}:{line_no_at(stripped, m.start())}: forbidden 64-bit std::atomic "
                "(use packages/storage/src/platform/atomic64.hpp for Tizen 5.5 WASM safety)"
            )
    if rel not in THREAD_LOCAL_ALLOW:
        for m in thread_local_re.finditer(stripped):
            errors.append(
                f"{rel}:{line_no_at(stripped, m.start())}: forbidden thread_local "
                "(Emscripten 1.39 fastcomp collapses thread_local into process-global storage)"
            )

# 4. Zero dlclose() in platforms/android/.
dlclose_re = re.compile(r"\bdlclose\s*\(")
for rel in tracked_paths:
    if not rel.startswith("platforms/android/"):
        continue
    full = repo / rel
    if not full.is_file() or full.suffix.lower() not in CXX_EXTS:
        continue
    stripped = strip_comments_and_strings(full.read_text(encoding="utf-8", errors="replace"))
    for m in dlclose_re.finditer(stripped):
        errors.append(
            f"{rel}:{line_no_at(stripped, m.start())}: forbidden dlclose() on Android "
            "(process-lifetime dlopen/dlsym only)"
        )

# 5. Zero AI Co-Authored-By trailers in commits on this branch since origin/main.
has_origin_main = (
    subprocess.run(
        ["git", "-C", str(repo), "rev-parse", "--verify", "-q", "origin/main"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    ).returncode
    == 0
)
if has_origin_main:
    log_out = subprocess.check_output(
        ["git", "-C", str(repo), "log", "--format=%H%x1f%B%x1e", "origin/main..HEAD"],
        text=True,
        errors="replace",
    )
    ai_coauthor_re = re.compile(
        r"^\s*Co-Authored-By:.*(?:"
        r"claude|anthropic|openai|codex|chatgpt|gpt|gemini|copilot|antigravity|"
        r"cursor|aider|devin|windsurf|cody|noreply@anthropic|noreply@openai|\bbot\b|\bai\b"
        r")",
        re.IGNORECASE,
    )
    for rec in log_out.split("\x1e"):
        rec = rec.strip()
        if not rec or "\x1f" not in rec:
            continue
        sha, body = rec.split("\x1f", 1)
        for line in body.splitlines():
            if ai_coauthor_re.search(line):
                errors.append(f"commit {sha[:10]}: forbidden AI trailer: {line.strip()}")

# 6. Zero std::move( inside defer_ui_worker_transition / queue_ui_worker_transition lambda captures.
# Deferral is conditional: when it returns false, moved-from locals stay live in the caller scope.
defer_call_re = re.compile(r"\b(?:defer|queue)_ui_worker_transition\s*\(")
std_move_re = re.compile(r"\bstd::move\s*\(")


def find_conditional_defer_capture_moves(text: str) -> list[int]:
    hits = []
    n = len(text)
    for m in defer_call_re.finditer(text):
        i = m.end()
        paren_depth = 1
        brace_depth = 0
        while i < n and paren_depth > 0:
            ch = text[i]
            if ch == "(":
                paren_depth += 1
            elif ch == ")":
                paren_depth -= 1
            elif ch == "{":
                brace_depth += 1
            elif ch == "}":
                if brace_depth > 0:
                    brace_depth -= 1
            elif ch == "[" and brace_depth == 0:
                cap_start = i + 1
                bracket_depth = 1
                i += 1
                while i < n and bracket_depth > 0:
                    c2 = text[i]
                    if c2 == "[":
                        bracket_depth += 1
                    elif c2 == "]":
                        bracket_depth -= 1
                    i += 1
                cap_text = text[cap_start : i - 1]
                mv = std_move_re.search(cap_text)
                if mv:
                    hits.append(cap_start + mv.start())
                continue
            i += 1
    return hits


for rel in tracked_paths:
    if not (rel.startswith("packages/") or rel.startswith("platforms/")):
        continue
    full = repo / rel
    if not full.is_file() or full.suffix.lower() not in CXX_EXTS:
        continue
    stripped = strip_comments_and_strings(full.read_text(encoding="utf-8", errors="replace"))
    for pos in find_conditional_defer_capture_moves(stripped):
        errors.append(
            f"{rel}:{line_no_at(stripped, pos)}: forbidden std::move() inside "
            "defer_ui_worker_transition/queue_ui_worker_transition lambda capture "
            "(capture by value copy so locals survive when deferral returns false)"
        )

if errors:
    for err in errors:
        print(f"ERROR: {err}", file=sys.stderr)
    print(f"Hygiene gate failed with {len(errors)} violation(s).", file=sys.stderr)
    sys.exit(1)

print(f"Hygiene gate passed ({len(tracked_paths)} tracked files checked).")
PY
