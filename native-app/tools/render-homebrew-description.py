#!/usr/bin/env python3
"""Render LG Homebrew Channel descriptions from CHANGELOG.md.

Release mode renders the exact version section first; preview mode renders [Unreleased]
since the base version, falling back to the latest release when [Unreleased] is empty.
"""
import argparse
import html
import re
import sys
from pathlib import Path

ABOUT_PARAGRAPHS = (
    "OpenXCloud is an open-source, non-commercial native cloud gaming and Remote Play client "
    "for LG webOS TVs, written in C++17 with no Chromium or browser runtime. It uses hardware "
    "video and audio, raw gamepad input, configurable bitrate caps and a floating "
    "picture-in-picture window.",
    "The app supports Xbox Cloud Gaming and Remote Play on webOS 3.5 ARMv7 through webOS 11.x. "
    "Its TV-first shell includes Home, Library search and multi-select filters, Consoles, "
    "Guide, Profile, Settings, controller support for up to four pads and localization in ten "
    "languages.",
)
CORE_BULLETS = (
    "Native C++17 client with NDL/SS4S hardware decoding and Opus audio",
    "Open source under the MIT licence with a self-hostable Homebrew manifest",
    "0% telemetry, no first-party backend and no external account service",
)
DISCLAIMER = (
    "OpenXCloud is an independent hobby and community project. It is not affiliated with, "
    "endorsed by or sponsored by Microsoft, Xbox, LG, webOS, Samsung or Tizen. All trademarks "
    "belong to their respective owners."
)
PREVIEW_ICON = (
    '<p><img src="https://raw.githubusercontent.com/batjeciftci/openxcloud/main/'
    'native-app/tools/preview/icon_large.png" alt="OpenXCloud Preview" width="65" '
    'height="65"></p>'
)
PREVIEW_NOTICE = (
    "<p><strong>Automated test channel.</strong> Preview builds come from the latest app "
    "changes on the main branch and install side by side with the stable OpenXCloud app "
    "under the separate app id <code>io.github.batjeciftci.openxcloud.preview</code>, with "
    "separate tokens and settings. They carry the PREVIEW ribbon and watermark, may be less "
    "stable than releases, and never require a new release version.</p>"
)


def fail(message):
    raise SystemExit(f"render-homebrew-description.py: {message}")


def inline(text):
    escaped = html.escape(text, quote=True)
    return re.sub(r"`([^`]+)`", r"<code>\1</code>", escaped)


def extract_section(changelog_text, version):
    lines = changelog_text.splitlines()
    heading = re.compile(rf"^## \[{re.escape(version)}\](?:\s|$)")
    start = None
    for index, line in enumerate(lines):
        if heading.match(line):
            start = index
            break
    if start is None:
        return None
    body = []
    for line in lines[start + 1 :]:
        if line.startswith("## ") or re.match(r"^\[[^\]]+\]:", line):
            break
        body.append(line)
    while body and not body[0].strip():
        body.pop(0)
    while body and not body[-1].strip():
        body.pop()
    if not body:
        return []
    return body


def latest_release_version(changelog_text):
    for line in changelog_text.splitlines():
        match = re.match(r"^## \[([0-9]+\.[0-9]+\.[0-9]+)\]", line)
        if match:
            return match.group(1)
    return None


def render_blocks(lines):
    parts = []
    index = 0
    while index < len(lines):
        line = lines[index].rstrip()
        if not line.strip():
            index += 1
            continue
        if line.startswith("### "):
            parts.append(f"  <h3>{inline(line[4:].strip())}</h3>")
            index += 1
            continue
        if line.lstrip().startswith("- "):
            items = []
            while index < len(lines):
                current = lines[index]
                if current.lstrip().startswith("- "):
                    items.append(current.lstrip()[2:].strip())
                    index += 1
                elif (
                    items
                    and current.strip()
                    and current[:1].isspace()
                    and not current.lstrip().startswith("- ")
                    and not current.lstrip().startswith("#")
                ):
                    items[-1] += " " + current.strip()
                    index += 1
                else:
                    break
            parts.append("  <ul>")
            for item in items:
                parts.append(f"    <li>{inline(item)}</li>")
            parts.append("  </ul>")
            continue
        paragraph = []
        while index < len(lines):
            current = lines[index]
            if (
                not current.strip()
                or current.startswith("### ")
                or current.lstrip().startswith("- ")
            ):
                break
            paragraph.append(current.strip())
            index += 1
        if paragraph:
            parts.append(f"  <p>{inline(' '.join(paragraph))}</p>")
    return parts


def about_section():
    parts = ["  <h2>About OpenXCloud</h2>"]
    for paragraph in ABOUT_PARAGRAPHS:
        parts.append(f"  <p>{inline(paragraph)}</p>")
    parts.append("  <ul>")
    for item in CORE_BULLETS:
        parts.append(f"    <li>{inline(item)}</li>")
    parts.append("  </ul>")
    parts.append(f"  <p>{inline(DISCLAIMER)}</p>")
    return parts


def page(title, body_parts):
    lines = [
        "<!doctype html>",
        '<html lang="en">',
        "<head>",
        '  <meta charset="utf-8">',
        '  <meta name="viewport" content="width=device-width, initial-scale=1">',
        f"  <title>{html.escape(title)}</title>",
        "</head>",
        "<body>",
        *body_parts,
        "</body>",
        "</html>",
    ]
    output = "\n".join(lines) + "\n"
    if "\u2014" in output:
        fail("rendered description contains a U+2014 em dash")
    return output


def render_release(changelog_text, version):
    section = extract_section(changelog_text, version)
    if section is None:
        fail(f"CHANGELOG.md has no ## [{version}] section")
    if not section:
        fail(f"CHANGELOG.md ## [{version}] section is empty")
    body = [
        "  <h1>OpenXCloud</h1>",
        f"  <h2>What is new in {inline(version)}</h2>",
        *render_blocks(section),
        *about_section(),
    ]
    return page("OpenXCloud", body)


def render_preview(changelog_text, base_version):
    body = [
        f"  {PREVIEW_ICON}",
        "  <h1>OpenXCloud Preview</h1>",
        f"  {PREVIEW_NOTICE}",
    ]
    unreleased = extract_section(changelog_text, "Unreleased")
    if unreleased:
        body.append(f"  <h2>What is new since {inline(base_version)}</h2>")
        body.extend(render_blocks(unreleased))
    else:
        version = base_version
        section = extract_section(changelog_text, version)
        if section is None:
            latest = latest_release_version(changelog_text)
            if latest is None:
                fail("CHANGELOG.md has no released section to fall back to")
            version = latest
            section = extract_section(changelog_text, version)
        if not section:
            fail(f"CHANGELOG.md ## [{version}] section is missing or empty")
        body.append(f"  <h2>What is new in {inline(version)}</h2>")
        body.extend(render_blocks(section))
    body.extend(about_section())
    return page("OpenXCloud Preview", body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--release", metavar="VERSION", help="Render the section for VERSION")
    mode.add_argument("--preview", action="store_true", help="Render the Preview channel description")
    parser.add_argument("--changelog", required=True, help="Path to CHANGELOG.md")
    parser.add_argument("--out", required=True, help="Output HTML path")
    parser.add_argument("--base-version", help="Base release version for preview mode")
    args = parser.parse_args()

    if args.preview and not args.base_version:
        parser.error("--preview requires --base-version")
    if args.release and args.base_version:
        parser.error("--base-version is only valid with --preview")
    version_pattern = re.compile(r"^[0-9A-Za-z._+-]+$")
    if args.release and not version_pattern.fullmatch(args.release):
        parser.error(f"invalid version {args.release!r}")
    if args.base_version and not version_pattern.fullmatch(args.base_version):
        parser.error(f"invalid base version {args.base_version!r}")

    changelog_path = Path(args.changelog)
    try:
        changelog_text = changelog_path.read_text(encoding="utf-8")
    except OSError as exc:
        fail(f"cannot read changelog {changelog_path}: {exc}")

    if args.release:
        output = render_release(changelog_text, args.release)
    else:
        output = render_preview(changelog_text, args.base_version)

    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(output, encoding="utf-8")


if __name__ == "__main__":
    main()
