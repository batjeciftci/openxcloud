#!/usr/bin/env python3
"""Fail-closed changed-path router for OpenXCloud GitHub Actions CI.

Reads changed repository paths from stdin or --files-from and emits boolean
outputs (host, webos, tizen, android, desktop, preview, app) for $GITHUB_OUTPUT or JSON.
Empty inputs, workflow/shared build edits, workflow_dispatch, and unknown paths
fail closed to all build/test jobs enabled.
"""
import argparse
import fnmatch
import json
import os
import sys
from pathlib import Path

FORCE_ALL_EXACT = frozenset((
    ".github/workflows/ci.yml",
    "CMakeLists.txt",
    "Makefile",
    "ci/scripts/fetch-deps.sh",
    "ci/scripts/build-deps.sh",
    "ci/scripts/ci-route.py",
    "VERSION",
))

SHARED_EXACT = frozenset((
    "THIRD_PARTY_NOTICES.md",
))

SHARED_PREFIXES = (
    "packages/",
    "licenses/",
    "ci/patches/",
    "brand/",
)

DOCS_EXACT = frozenset((
    "LICENSE",
    ".github/PULL_REQUEST_TEMPLATE.md",
    "brand/README.md",
))

DOCS_PREFIXES = (
    "docs/",
    ".github/ISSUE_TEMPLATE/",
)

RELEASE_METADATA_EXACT = frozenset((
    "VERSION",
    "CHANGELOG.md",
))

RELEASE_METADATA_PREFIXES = (
    "homebrew/",
)

WEBOS_EXACT = frozenset((
    "release/scripts/build-webos.sh",
    "release/scripts/make-ipk.sh",
    "release/scripts/make-homebrew.sh",
    "release/scripts/render-homebrew-description.py",
    "release/scripts/stage-app.sh",
    "release/scripts/tv-install.sh",
))

WEBOS_PREFIXES = (
    "platforms/webos/",
    "homebrew/",
)

TIZEN_EXACT = frozenset((
    "release/scripts/build-tizen.sh",
    "ci/scripts/check-tizen-js-es2018.py",
))

TIZEN_PREFIXES = (
    "platforms/tizen/",
    "e2e/tizen/",
)

TIZEN_GLOBS = (
    "ci/containers/tizen-*",
)

ANDROID_EXACT = frozenset((
    "release/scripts/build-android.sh",
))

ANDROID_PREFIXES = (
    "platforms/android/",
    "e2e/android/",
)

ANDROID_GLOBS = (
    "ci/containers/android-*",
)

DESKTOP_EXACT = frozenset((
    "release/scripts/build-desktop-linux.sh",
    "release/scripts/build-desktop-macos.sh",
    "release/scripts/build-desktop-windows.ps1",
))

DESKTOP_PREFIXES = (
    "platforms/desktop/",
    "e2e/desktop/",
)

HOST_EXACT = frozenset((
    "ci/scripts/check-core-boundaries.sh",
    "ci/scripts/check-hygiene.sh",
    "ci/scripts/run-host-tests.sh",
    "ci/scripts/test_ci_routing.py",
    "ci/scripts/tsan.supp",
    "release/scripts/test_release_tools.py",
))

HOST_PREFIXES = (
    "platforms/host/",
    "platforms/cast-receiver/",
    "e2e/cast/",
    "e2e/diagnostics/",
    "e2e/preview/",
)


def _normalize_path(raw):
    path = raw.strip().replace("\\", "/")
    while path.startswith("./"):
        path = path[2:]
    return path


def _parse_bool(value):
    text = str(value).strip().lower()
    if text in ("true", "1", "yes"):
        return True
    if text in ("false", "0", "no", ""):
        return False
    raise ValueError(f"invalid boolean value: {value!r}")


def _matches_any_glob(path, patterns):
    return any(fnmatch.fnmatchcase(path, pat) for pat in patterns)


def classify_path(path):
    """Classify a single normalized path into a set of active targets or None if fail-closed."""
    if path in FORCE_ALL_EXACT:
        return {"host", "webos", "tizen", "android", "desktop"}
    if path in SHARED_EXACT:
        return {"host", "webos", "tizen", "android", "desktop"}
    if path in DOCS_EXACT or path.startswith(DOCS_PREFIXES):
        return set()
    if path.endswith(".md"):
        return set()
    if path.startswith("packages/") and "/tests/" in path:
        return {"host"}
    if path.startswith(SHARED_PREFIXES):
        return {"host", "webos", "tizen", "android", "desktop"}
    if path in WEBOS_EXACT or path.startswith(WEBOS_PREFIXES):
        return {"host", "webos"}
    if path in TIZEN_EXACT or path.startswith(TIZEN_PREFIXES) or _matches_any_glob(path, TIZEN_GLOBS):
        return {"host", "tizen"}
    if path in ANDROID_EXACT or path.startswith(ANDROID_PREFIXES) or _matches_any_glob(path, ANDROID_GLOBS):
        return {"host", "android"}
    if path in DESKTOP_EXACT or path.startswith(DESKTOP_PREFIXES):
        return {"host", "desktop"}
    if path in HOST_EXACT or path.startswith(HOST_PREFIXES):
        return {"host"}
    return None


def _is_release_metadata_only(paths):
    """Return True when every changed path is release/Homebrew metadata or docs."""
    if not paths:
        return False
    for path in paths:
        if path in RELEASE_METADATA_EXACT or path.startswith(RELEASE_METADATA_PREFIXES):
            continue
        if path in DOCS_EXACT or path.startswith(DOCS_PREFIXES) or path.endswith(".md"):
            continue
        return False
    return True


def route_changes(paths, event="pull_request", ref="", draft=False, publish_preview=False, fail_closed=False):
    """Compute CI job routing outputs from changed paths and GitHub event metadata."""
    all_targets = {"host", "webos", "tizen", "android", "desktop"}
    normalized = [_normalize_path(p) for p in paths if _normalize_path(p)]

    if event == "pull_request" and draft:
        active = set()
    elif fail_closed or event == "workflow_dispatch" or not normalized:
        active = set(all_targets)
    else:
        active = set()
        for path in normalized:
            classified = classify_path(path)
            if classified is None:
                active = set(all_targets)
                break
            active.update(classified)

    host = "host" in active
    webos = "webos" in active
    tizen = "tizen" in active
    android = "android" in active
    desktop = "desktop" in active
    app = host or webos or tizen or android or desktop

    is_main = ref == "refs/heads/main"
    skip_preview_for_metadata = (
        event == "push"
        and not fail_closed
        and _is_release_metadata_only(normalized)
    )
    preview = webos and (
        (event == "push" and is_main and not skip_preview_for_metadata)
        or (event == "workflow_dispatch" and is_main and publish_preview)
    )

    return {
        "app": app,
        "host": host,
        "webos": webos,
        "tizen": tizen,
        "android": android,
        "desktop": desktop,
        "preview": preview,
    }


def _bool_str(val):
    return "true" if val else "false"


def build_parser():
    parser = argparse.ArgumentParser(description="Route changed paths to OpenXCloud CI jobs.")
    parser.add_argument("--files-from", help="Read newline-delimited changed paths from file instead of stdin.")
    parser.add_argument("--event", default=os.environ.get("GITHUB_EVENT_NAME", "pull_request"),
                        help="GitHub event name (pull_request, push, workflow_dispatch).")
    parser.add_argument("--ref", default=os.environ.get("GITHUB_REF", ""),
                        help="Git ref (e.g. refs/heads/main).")
    parser.add_argument("--draft", default="false", help="Whether the PR is a draft (true/false).")
    parser.add_argument("--publish-preview", default="false",
                        help="workflow_dispatch publish_preview input (true/false).")
    parser.add_argument("--fail-closed", action="store_true",
                        help="Force all build/test jobs on (used when git diff fails).")
    parser.add_argument("--format", choices=("github", "json"), default="github",
                        help="Output format (default: github key=value lines).")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    draft = _parse_bool(args.draft)
    publish_preview = _parse_bool(args.publish_preview)
    if args.files_from:
        raw_text = Path(args.files_from).read_text(encoding="utf-8")
    else:
        raw_text = sys.stdin.read()
    paths = raw_text.splitlines()
    result = route_changes(
        paths,
        event=args.event,
        ref=args.ref,
        draft=draft,
        publish_preview=publish_preview,
        fail_closed=args.fail_closed,
    )
    if args.format == "json":
        print(json.dumps(result, sort_keys=True))
    else:
        for key in ("app", "host", "webos", "tizen", "android", "desktop", "preview"):
            print(f"{key}={_bool_str(result[key])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
