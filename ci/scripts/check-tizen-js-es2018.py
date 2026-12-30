#!/usr/bin/env python3
"""Check Tizen web app JS for Chromium 69 / V8 6.9 (ES2018) compatibility.

Strips JS comments, string literals, template literal text, and regex literals
before scanning for post-ES2018 syntax and runtime APIs. Runs `node --check`
when node is available on PATH.
"""
import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from html.parser import HTMLParser
from pathlib import Path

REGEX_PREFIX_KEYWORDS = frozenset((
    "return", "throw", "case", "in", "of", "typeof", "void", "delete",
    "new", "else", "do", "yield", "await", "instanceof", "export",
))

REGEX_PREFIX_CHARS = frozenset("=([{,;:?!&|^~+-*%<>")

FORBIDDEN_PATTERNS = (
    ("optional chaining (?.)", re.compile(r"\?\.(?!\d)")),
    ("nullish coalescing (??)", re.compile(r"\?\?(?!=)")),
    ("logical assignment (&&=, ||=, ??=)", re.compile(r"(?:&&|\|\||\?\?)=(?!=)")),
    ("numeric separator", re.compile(r"\b(?:0[xX][0-9a-fA-F_]*_[0-9a-fA-F][0-9a-fA-F_]*|0[bB][01_]*_[01][01_]*|0[oO][0-7_]*_[0-7][0-7_]*|\d[\d_]*_\d[\d_]*)\b")),
    ("BigInt literal", re.compile(r"\b(?:0[xX][0-9a-fA-F]+|0[bB][01]+|0[oO][0-7]+|\d+)n\b")),
    ("private class field (#name)", re.compile(r"#[A-Za-z_$][A-Za-z0-9_$]*")),
    ("Object.fromEntries (ES2019)", re.compile(r"\bObject\.fromEntries\b")),
    ("Object.hasOwn (ES2022)", re.compile(r"\bObject\.hasOwn\b")),
    ("Array/String.prototype.at (ES2022)", re.compile(r"\.at\s*\(")),
    ("String.prototype.replaceAll (ES2021)", re.compile(r"\.replaceAll\s*\(")),
    ("structuredClone", re.compile(r"\bstructuredClone\b")),
    ("Promise.allSettled (ES2020)", re.compile(r"\bPromise\.allSettled\b")),
    ("globalThis (ES2020)", re.compile(r"\bglobalThis\b")),
)

GUARDED_GLOBALTHIS_RE = re.compile(
    r"\(?\s*typeof\s+globalThis\s*!==?\s*(?:'undefined'|\"undefined\")\s*\)?\s*\?\s*globalThis\b"
)


def strip_js_literals_and_comments(source):
    """Replace comments, string/template text, and regex literals with spaces, keeping newlines."""
    n = len(source)
    out = []
    i = 0
    prev_word = ""
    prev_char = ""
    allow_regex = True
    # Track template literal `${ ... }` nesting using brace depth stack.
    template_brace_stack = []
    brace_depth = 0

    def emit_blank(ch):
        out.append("\n" if ch == "\n" else " ")

    def update_ident_end(word):
        nonlocal prev_word, prev_char, allow_regex
        prev_word = word
        prev_char = word[-1] if word else ""
        allow_regex = word in REGEX_PREFIX_KEYWORDS

    while i < n:
        ch = source[i]
        nxt = source[i + 1] if i + 1 < n else ""

        # Line comment
        if ch == "/" and nxt == "/":
            out.append("  ")
            i += 2
            while i < n and source[i] != "\n":
                out.append(" ")
                i += 1
            continue

        # Block comment
        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                c = source[i]
                emit_blank(c)
                if c == "*" and i + 1 < n and source[i + 1] == "/":
                    out.append(" ")
                    i += 2
                    break
                i += 1
            continue

        # Regex literal (only where a regex is syntactically allowed)
        if ch == "/" and allow_regex:
            out.append(" ")
            i += 1
            in_class = False
            while i < n:
                c = source[i]
                if c == "\\":
                    emit_blank(c)
                    i += 1
                    if i < n:
                        emit_blank(source[i])
                        i += 1
                    continue
                if c == "[":
                    in_class = True
                elif c == "]":
                    in_class = False
                elif c == "/" and not in_class:
                    emit_blank(c)
                    i += 1
                    while i < n and source[i].isalpha():
                        emit_blank(source[i])
                        i += 1
                    break
                elif c == "\n":
                    emit_blank(c)
                    i += 1
                    break
                emit_blank(c)
                i += 1
            prev_word = ""
            prev_char = "/"
            allow_regex = False
            continue

        # Single- or double-quoted string literal
        if ch in ("'", '"'):
            quote = ch
            out.append(" ")
            i += 1
            while i < n:
                c = source[i]
                if c == "\\":
                    emit_blank(c)
                    i += 1
                    if i < n:
                        emit_blank(source[i])
                        i += 1
                    continue
                emit_blank(c)
                i += 1
                if c == quote:
                    break
            prev_word = ""
            prev_char = quote
            allow_regex = False
            continue

        # Template literal (keep `${ ... }` expressions visible as code)
        if ch == "`":
            out.append(" ")
            i += 1
            while i < n:
                c = source[i]
                if c == "\\":
                    emit_blank(c)
                    i += 1
                    if i < n:
                        emit_blank(source[i])
                        i += 1
                    continue
                if c == "$" and i + 1 < n and source[i + 1] == "{":
                    out.append("  ")
                    i += 2
                    template_brace_stack.append(brace_depth)
                    brace_depth += 1
                    prev_word = ""
                    prev_char = "{"
                    allow_regex = True
                    break
                emit_blank(c)
                i += 1
                if c == "`":
                    prev_word = ""
                    prev_char = "`"
                    allow_regex = False
                    break
            continue

        # Identifier or keyword
        if ch.isalpha() or ch in ("_", "$"):
            start = i
            while i < n and (source[i].isalnum() or source[i] in ("_", "$")):
                i += 1
            word = source[start:i]
            out.append(word)
            update_ident_end(word)
            continue

        # Track braces for template literal resumption
        if ch == "{":
            brace_depth += 1
            out.append(ch)
            prev_word = ""
            prev_char = ch
            allow_regex = True
            i += 1
            continue

        if ch == "}":
            brace_depth -= 1
            if template_brace_stack and brace_depth == template_brace_stack[-1]:
                template_brace_stack.pop()
                out.append(" ")
                i += 1
                while i < n:
                    c = source[i]
                    if c == "\\":
                        emit_blank(c)
                        i += 1
                        if i < n:
                            emit_blank(source[i])
                            i += 1
                        continue
                    if c == "$" and i + 1 < n and source[i + 1] == "{":
                        out.append("  ")
                        i += 2
                        template_brace_stack.append(brace_depth)
                        brace_depth += 1
                        prev_word = ""
                        prev_char = "{"
                        allow_regex = True
                        break
                    emit_blank(c)
                    i += 1
                    if c == "`":
                        prev_word = ""
                        prev_char = "`"
                        allow_regex = False
                        break
                continue
            out.append(ch)
            prev_word = ""
            prev_char = ch
            allow_regex = False
            i += 1
            continue

        out.append(ch)
        if not ch.isspace():
            # Preserve regex eligibility after opening/operator tokens; disallow after ) ] + + - -
            if ch in REGEX_PREFIX_CHARS:
                if (ch == "+" and prev_char == "+") or (ch == "-" and prev_char == "-"):
                    allow_regex = False
                else:
                    allow_regex = True
            else:
                allow_regex = False
            prev_word = ""
            prev_char = ch
        i += 1

    return "".join(out)


def _find_top_level_awaits(stripped):
    """Return 1-based line numbers for `await` tokens at brace depth 0 outside async expressions."""
    hits = []
    depth = 0
    for m in re.finditer(r"\{|\}|\bawait\b", stripped):
        tok = m.group(0)
        if tok == "{":
            depth += 1
        elif tok == "}":
            depth = max(0, depth - 1)
        elif tok == "await" and depth == 0:
            prefix = stripped[:m.start()]
            # Skip property access like obj.await and expression-bodied async arrow functions.
            if re.search(r"\.\s*$", prefix):
                continue
            if re.search(r"\basync\b[^;\n]*=>[^;\n]*$", prefix):
                continue
            line = stripped.count("\n", 0, m.start()) + 1
            hits.append(line)
    return hits


def _guarded_globalthis_spans(source, stripped):
    """Return (start, end) spans in source for safe typeof globalThis feature-detection guards."""
    spans = []
    for m in GUARDED_GLOBALTHIS_RE.finditer(source):
        # Confirm the matched tokens actually live in code, not inside comments or strings.
        if "globalThis" in stripped[m.start():m.end()]:
            spans.append((m.start(), m.end()))
    return spans


def check_js_source(source, label, line_offset=0):
    """Return list of human-readable compatibility violation strings."""
    stripped = strip_js_literals_and_comments(source)
    guarded_gt = _guarded_globalthis_spans(source, stripped)
    violations = []
    for name, pattern in FORBIDDEN_PATTERNS:
        for m in pattern.finditer(stripped):
            if name == "globalThis (ES2020)" and any(s <= m.start() and m.end() <= e for s, e in guarded_gt):
                continue
            line = stripped.count("\n", 0, m.start()) + 1 + line_offset
            snippet = m.group(0).strip()
            violations.append(f"{label}:{line}: forbidden ES2019+ feature {name}: {snippet!r}")
    for rel_line in _find_top_level_awaits(stripped):
        violations.append(f"{label}:{rel_line + line_offset}: forbidden ES2019+ feature top-level await")
    return violations


class _InlineScriptExtractor(HTMLParser):
    def __init__(self):
        super().__init__()
        self._in_inline = False
        self._buf = []
        self._start_line = 1
        self.scripts = []

    def handle_starttag(self, tag, attrs):
        if tag.lower() != "script":
            return
        attr_map = {k.lower(): v for k, v in attrs}
        if "src" in attr_map:
            return
        self._in_inline = True
        self._buf = []
        self._start_line = self.getpos()[0]

    def handle_data(self, data):
        if self._in_inline:
            self._buf.append(data)

    def handle_endtag(self, tag):
        if tag.lower() == "script" and self._in_inline:
            self.scripts.append((self._start_line, "".join(self._buf)))
            self._in_inline = False
            self._buf = []


def _node_check(js_path, node_bin):
    res = subprocess.run([node_bin, "--check", str(js_path)], capture_output=True, text=True, timeout=15)
    if res.returncode != 0:
        msg = (res.stderr or res.stdout).strip().splitlines()
        detail = msg[0] if msg else f"exit {res.returncode}"
        return f"{js_path}: node --check failed: {detail}"
    return None


def check_target_with_count(path, run_node=True):
    """Check a single .js/.html file or directory; return (violations, scanned_file_count)."""
    target = Path(path)
    violations = []
    files = []
    if target.is_dir():
        files.extend(sorted(target.glob("*.js")))
        index_html = target / "index.html"
        if index_html.is_file():
            files.append(index_html)
    elif target.is_file():
        files.append(target)
    else:
        return [f"{path}: path not found"], 0

    node_bin = shutil.which("node") if run_node else None
    for fpath in files:
        text = fpath.read_text(encoding="utf-8")
        if fpath.suffix.lower() in (".html", ".htm"):
            parser = _InlineScriptExtractor()
            parser.feed(text)
            for idx, (start_line, code) in enumerate(parser.scripts, start=1):
                violations.extend(check_js_source(code, f"{fpath}<script#{idx}>", line_offset=start_line - 1))
                if node_bin and code.strip():
                    with tempfile.NamedTemporaryFile("w", suffix=".js", encoding="utf-8", delete=True) as tmp:
                        tmp.write(code)
                        tmp.flush()
                        err = _node_check(tmp.name, node_bin)
                        if err:
                            violations.append(err.replace(tmp.name, f"{fpath}<script#{idx}>"))
        else:
            violations.extend(check_js_source(text, str(fpath)))
            if node_bin:
                err = _node_check(fpath, node_bin)
                if err:
                    violations.append(err)
    return violations, len(files)


def check_target(path, run_node=True):
    """Check a single .js/.html file or directory of Tizen app files."""
    violations, _ = check_target_with_count(path, run_node=run_node)
    return violations


def build_parser():
    tizen_dir = Path(__file__).resolve().parent.parent.parent / "platforms" / "tizen"
    defaults = [str(tizen_dir / "app"), str(tizen_dir / "tizen_runtime.js")]
    parser = argparse.ArgumentParser(description="Verify Tizen app JS stays Chromium 69 (ES2018) compatible.")
    parser.add_argument("paths", nargs="*", default=defaults,
                        help="Files or directories to check (default: platforms/tizen/app and platforms/tizen/tizen_runtime.js).")
    parser.add_argument("--no-node", action="store_true", help="Skip `node --check` syntax validation.")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    all_violations = []
    total_files = 0
    for p in args.paths:
        v, count = check_target_with_count(p, run_node=not args.no_node)
        all_violations.extend(v)
        total_files += count
    if all_violations:
        for v in all_violations:
            print(f"ERROR: {v}", file=sys.stderr)
        return 1
    print(f"Tizen JS ES2018 check passed ({total_files} file(s))")
    return 0


if __name__ == "__main__":
    sys.exit(main())
