#!/usr/bin/env python3
"""Unit tests for CI path routing (ci-route.py) and Tizen JS ES2018 guard."""
import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parent.parent
ROUTE_SCRIPT = HERE / "ci-route.py"
ES2018_SCRIPT = HERE / "check-tizen-js-es2018.py"


def _load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


ci_route = _load_module("ci_route", ROUTE_SCRIPT)
es2018 = _load_module("check_tizen_js_es2018", ES2018_SCRIPT)


class TestCiRouting(unittest.TestCase):
    def assert_route(self, paths, expected, **kwargs):
        actual = ci_route.route_changes(paths, **kwargs)
        self.assertEqual(actual, expected, f"paths={paths!r} kwargs={kwargs!r}")

    def test_docs_only_skips_everything(self):
        docs = [
            "README.md",
            "CHANGELOG.md",
            "docs/HEXAGONAL.md",
            "docs/nested/guide.txt",
            "LICENSE",
            ".github/PULL_REQUEST_TEMPLATE.md",
            ".github/ISSUE_TEMPLATE/bug_report.yml",
            "brand/README.md",
            "docs/NATIVE_APP.md",
        ]
        self.assert_route(
            docs,
            {"app": False, "host": False, "webos": False, "tizen": False, "android": False, "desktop": False, "preview": False},
            event="pull_request",
            ref="refs/pull/1/merge",
        )
        self.assert_route(
            docs,
            {"app": False, "host": False, "webos": False, "tizen": False, "android": False, "desktop": False, "preview": False},
            event="push",
            ref="refs/heads/main",
        )

    def test_webos_only(self):
        for p in (
            "platforms/webos/main_webos.cpp",
            "homebrew/apps.json",
            "release/scripts/build-webos.sh",
            "release/scripts/make-ipk.sh",
            "release/scripts/make-homebrew.sh",
            "release/scripts/render-homebrew-description.py",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": False},
                event="pull_request",
            )

    def test_tizen_only(self):
        for p in (
            "platforms/tizen/app/platform.js",
            "release/scripts/build-tizen.sh",
            "e2e/tizen/e2e_tizen.py",
            "e2e/tizen/e2e-tizen.sh",
            "ci/scripts/check-tizen-js-es2018.py",
            "ci/containers/tizen-build.Containerfile",
            "ci/containers/tizen-e2e.Containerfile",
            "platforms/tizen/tests/test_tizen.cpp",
            "e2e/tizen/test_tizen_packaging.py",
            "e2e/tizen/test_e2e_tizen.py",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": True, "android": False, "desktop": False, "preview": False},
                event="pull_request",
            )
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": True, "android": False, "desktop": False, "preview": False},
                event="push",
                ref="refs/heads/main",
            )

    def test_android_only(self):
        for p in (
            "platforms/android/main_android.cpp",
            "release/scripts/build-android.sh",
            "e2e/android/e2e_android.py",
            "e2e/android/e2e-android.sh",
            "ci/containers/android-build.Containerfile",
            "ci/containers/android-e2e.Containerfile",
            "platforms/android/tests/test_android_platform.cpp",
            "e2e/android/test_android_packaging.py",
            "e2e/android/test_e2e_android.py",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": True, "desktop": False, "preview": False},
                event="pull_request",
            )
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": True, "desktop": False, "preview": False},
                event="push",
                ref="refs/heads/main",
            )

    def test_desktop_only(self):
        for p in (
            "platforms/desktop/main_desktop.cpp",
            "platforms/desktop/adapters/ffmpeg_video_decoder.cpp",
            "platforms/desktop/tests/test_desktop_platform.cpp",
            "e2e/desktop/test_desktop_packaging.py",
            "release/scripts/build-desktop-linux.sh",
            "release/scripts/build-desktop-macos.sh",
            "release/scripts/build-desktop-windows.ps1",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": False, "desktop": True, "preview": False},
                event="pull_request",
            )
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": False, "desktop": True, "preview": False},
                event="push",
                ref="refs/heads/main",
            )

    def test_shared_native_code_runs_all(self):
        for p in (
            "packages/core/src/domain/title.hpp",
            "packages/xbox/src/auth.cpp",
            "packages/shell/src/tv_app.cpp",
            "licenses/opus.txt",
            "ci/patches/libdatachannel-openxcloud-transport.patch",
            "ci/patches/libjuice-openxcloud-stun-rtt-buffers.patch",
            "THIRD_PARTY_NOTICES.md",
            "brand/openxcloud-app-icon-512.png",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": True, "tizen": True, "android": True, "desktop": True, "preview": False},
                event="pull_request",
            )

    def test_host_only_tests_and_preview_tools(self):
        for p in (
            "packages/shell/tests/test_application.cpp",
            "ci/scripts/test_ci_routing.py",
            "platforms/host/main_host.cpp",
            "platforms/host/ui_preview.cpp",
            "e2e/preview/render-ui-preview.sh",
            "ci/scripts/check-core-boundaries.sh",
            "ci/scripts/check-hygiene.sh",
        ):
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": False, "desktop": False, "preview": False},
                event="pull_request",
            )
            # Host-only push to main must not republish the webOS preview IPK.
            self.assert_route(
                [p],
                {"app": True, "host": True, "webos": False, "tizen": False, "android": False, "desktop": False, "preview": False},
                event="push",
                ref="refs/heads/main",
            )

    def test_mixed_platform_paths_union(self):
        self.assert_route(
            ["platforms/tizen/app/platform.js", "platforms/android/main_android.cpp", "README.md"],
            {"app": True, "host": True, "webos": False, "tizen": True, "android": True, "desktop": False, "preview": False},
            event="pull_request",
        )
        self.assert_route(
            ["platforms/webos/main_webos.cpp", "platforms/tizen/app/platform.js"],
            {"app": True, "host": True, "webos": True, "tizen": True, "android": False, "desktop": False, "preview": True},
            event="push",
            ref="refs/heads/main",
        )

    def test_fail_closed_cases(self):
        all_on = {"app": True, "host": True, "webos": True, "tizen": True, "android": True, "desktop": True, "preview": False}
        self.assert_route([], all_on, event="pull_request")
        self.assert_route(["", "   "], all_on, event="pull_request")
        self.assert_route(["README.md"], all_on, event="pull_request", fail_closed=True)
        self.assert_route(["README.md"], all_on, event="workflow_dispatch", ref="refs/heads/main")
        self.assert_route(
            ["README.md"],
            {**all_on, "preview": True},
            event="workflow_dispatch",
            ref="refs/heads/main",
            publish_preview=True,
        )
        for p in (
            ".github/workflows/ci.yml",
            ".github/actions/setup-webos-sdk/action.yml",
            "CMakeLists.txt",
            "Makefile",
            "ci/scripts/fetch-deps.sh",
            "ci/scripts/build-deps.sh",
            "ci/scripts/ci-route.py",
            "some-new-top-level/foo.py",
            "ci/scripts/new-shared-tool.sh",
        ):
            self.assert_route([p], all_on, event="pull_request")
            self.assert_route(["README.md", p], {**all_on, "preview": True}, event="push", ref="refs/heads/main")

    def test_release_metadata_push_skips_preview(self):
        all_on = {"app": True, "host": True, "webos": True, "tizen": True, "android": True, "desktop": True, "preview": False}
        webos_no_preview = {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": False}
        # VERSION still runs all platform builds on PR and main push, but skips rolling preview publish.
        self.assert_route(["VERSION"], all_on, event="pull_request")
        self.assert_route(["VERSION"], all_on, event="push", ref="refs/heads/main")
        self.assert_route(["VERSION", "CHANGELOG.md"], all_on, event="push", ref="refs/heads/main")
        self.assert_route(
            ["VERSION", "CHANGELOG.md", "homebrew/apps.json", "homebrew/full_description.html"],
            all_on,
            event="push",
            ref="refs/heads/main",
        )
        # Homebrew-only metadata sync runs webOS validation but skips rolling preview publish.
        self.assert_route(["homebrew/apps.json"], webos_no_preview, event="push", ref="refs/heads/main")
        self.assert_route(["homebrew/apps.json", "CHANGELOG.md"], webos_no_preview, event="push", ref="refs/heads/main")
        # Any real webOS code or manifest change alongside metadata still publishes preview.
        self.assert_route(
            ["VERSION", "platforms/webos/main_webos.cpp"],
            {**all_on, "preview": True},
            event="push",
            ref="refs/heads/main",
        )
        self.assert_route(
            ["platforms/webos/app/appinfo.json"],
            {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": True},
            event="push",
            ref="refs/heads/main",
        )

    def test_deleted_code_moved_to_docs_runs_platform(self):
        self.assert_route(
            ["platforms/tizen/old.cpp", "docs/old.md"],
            {"app": True, "host": True, "webos": False, "tizen": True, "android": False, "desktop": False, "preview": False},
            event="pull_request",
        )

    def test_draft_pr_skips_builds(self):
        self.assert_route(
            ["packages/core/src/domain/title.hpp", ".github/workflows/ci.yml"],
            {"app": False, "host": False, "webos": False, "tizen": False, "android": False, "desktop": False, "preview": False},
            event="pull_request",
            draft=True,
        )
        self.assert_route(
            ["platforms/webos/main_webos.cpp"],
            {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": True},
            event="push",
            ref="refs/heads/main",
            draft=True,
        )

    def test_preview_gating_on_main_only(self):
        self.assert_route(
            ["platforms/webos/main_webos.cpp"],
            {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": True},
            event="push",
            ref="refs/heads/main",
        )
        self.assert_route(
            ["platforms/webos/main_webos.cpp"],
            {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": False},
            event="push",
            ref="refs/heads/feature",
        )
        self.assert_route(
            ["platforms/webos/main_webos.cpp"],
            {"app": True, "host": True, "webos": True, "tizen": False, "android": False, "desktop": False, "preview": False},
            event="pull_request",
            ref="refs/heads/main",
        )

    def test_cli_stdin_and_files_from(self):
        res = subprocess.run(
            [sys.executable, str(ROUTE_SCRIPT), "--event", "push", "--ref", "refs/heads/main", "--format", "github"],
            input="platforms/tizen/app/platform.js\n",
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("tizen=true", res.stdout.splitlines())
        self.assertIn("webos=false", res.stdout.splitlines())
        self.assertIn("preview=false", res.stdout.splitlines())

        with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=True) as tmp:
            tmp.write("platforms/android/main_android.cpp\n")
            tmp.flush()
            res2 = subprocess.run(
                [sys.executable, str(ROUTE_SCRIPT), "--files-from", tmp.name, "--format", "json"],
                capture_output=True,
                text=True,
                check=True,
            )
            data = json.loads(res2.stdout)
            self.assertTrue(data["android"])
            self.assertFalse(data["tizen"])
            self.assertFalse(data["webos"])


class TestTizenJsEs2018(unittest.TestCase):
    def test_catches_forbidden_syntax_and_apis(self):
        samples = [
            ("optional chaining (?.)", "var x = a?.b;"),
            ("nullish coalescing (??)", "var x = a ?? b;"),
            ("logical assignment", "a &&= b; c ||= d; e ??= f;"),
            ("numeric separator", "var n = 1_000_000;"),
            ("BigInt literal", "var b = 123n;"),
            ("private class field", "class Foo { #bar = 1; }"),
            ("Object.fromEntries", "var o = Object.fromEntries(pairs);"),
            ("Object.hasOwn", "var ok = Object.hasOwn(obj, 'k');"),
            ("Array/String.prototype.at", "var last = arr.at(-1);"),
            ("String.prototype.replaceAll", "var s = txt.replaceAll('a', 'b');"),
            ("structuredClone", "var c = structuredClone(obj);"),
            ("Promise.allSettled", "Promise.allSettled([p]);"),
            ("globalThis", "var g = globalThis;"),
            ("top-level await", "await fetch('/x');"),
        ]
        for expected_tag, code in samples:
            hits = es2018.check_js_source(code, "sample.js")
            self.assertTrue(
                any(expected_tag in h for h in hits),
                f"expected {expected_tag!r} for {code!r}, got {hits}",
            )

    def test_ignores_comments_strings_and_regex_literals(self):
        code = (
            "// globalThis a?.b c ?? d Object.hasOwn(x, 'y')\n"
            "/* replaceAll structuredClone 1_000 123n #priv */\n"
            "var url = 'https://example.com/?a=1';\n"
            "var s = \"a?.b ?? c globalThis Object.hasOwn\";\n"
            "var r = /((?:https?|wss?):\\/\\/)[^\\s\"'<>)]+/gi;\n"
            "var t = `template ${1 + 2} ?? not_code`;\n"
            "var frac = ok ? .5 : 1;\n"
            "var div = 10 / 2 / 5;\n"
        )
        hits = es2018.check_js_source(code, "clean.js")
        self.assertEqual(hits, [], f"unexpected false positives: {hits}")

    def test_catches_violation_inside_template_expression(self):
        hits = es2018.check_js_source("var s = `hi ${a?.b}`;", "tmpl.js")
        self.assertTrue(any("optional chaining" in h for h in hits), f"expected hit, got {hits}")

    def test_real_tizen_app_files_pass(self):
        tizen_app = REPO_ROOT / "platforms" / "tizen" / "app"
        violations, count = es2018.check_target_with_count(tizen_app, run_node=True)
        self.assertEqual(violations, [], f"real tizen/app violations: {violations}")
        self.assertGreaterEqual(count, 2)

        runtime_js = REPO_ROOT / "platforms" / "tizen" / "tizen_runtime.js"
        rt_violations = es2018.check_target(runtime_js, run_node=True)
        self.assertEqual(rt_violations, [], f"tizen_runtime.js violations: {rt_violations}")

        res = subprocess.run(
            [sys.executable, str(ES2018_SCRIPT)],
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("3 file(s)", res.stdout)

    def test_guarded_globalthis_allowed_and_bare_flagged(self):
        self.assertEqual(
            es2018.check_js_source(
                "var root = (typeof self !== 'undefined') ? self : ((typeof globalThis !== 'undefined') ? globalThis : null);",
                "guard.js",
            ),
            [],
        )
        self.assertEqual(
            es2018.check_js_source(
                'var g = typeof globalThis != "undefined" ? globalThis : window;',
                "guard2.js",
            ),
            [],
        )
        bare_hits = es2018.check_js_source("var g = globalThis;", "bare.js")
        self.assertTrue(any("globalThis" in h for h in bare_hits), bare_hits)
        wrong_branch = es2018.check_js_source(
            "var g = typeof globalThis === 'undefined' ? null : globalThis;",
            "wrong.js",
        )
        self.assertTrue(any("globalThis" in h for h in wrong_branch), wrong_branch)

    def test_nullish_assign_no_duplicate_and_await_edge_cases(self):
        hits = es2018.check_js_source("a ??= b;", "assign.js")
        self.assertEqual(len(hits), 1, f"expected single logical assignment hit, got {hits}")
        self.assertIn("logical assignment", hits[0])
        self.assertEqual(es2018.check_js_source("var x = obj.await;", "prop.js"), [])
        self.assertEqual(es2018.check_js_source("var fn = async () => await g();", "arrow.js"), [])

    def test_build_tizen_forbidden_wasm_opcode_regex(self):
        import re
        script = (REPO_ROOT / "release" / "scripts" / "build-tizen.sh").read_text(encoding="utf-8")
        m = re.search(r"forbidden_wasm_re='([^']+)'", script)
        self.assertIsNotNone(m, "forbidden_wasm_re not found in build-tizen.sh")
        pattern = m.group(1)

        forbidden_lines = [
            "  (i64.atomic.load (i32.const 0))",
            "  i64.atomic.store offset=0 align=8",
            "  (memory.copy (i32.const 0) (i32.const 4) (i32.const 8))",
            "  memory.fill",
            "  (memory.init $seg (i32.const 0) (i32.const 0) (i32.const 4))",
            "  (data.drop $seg)",
            "  (v128.const i32x4 0 0 0 0)",
            "  (i32.extend8_s (local.get $0))",
            "  (i32.extend16_s (local.get $0))",
            "  (i64.extend8_s (local.get $0))",
            "  (i64.extend16_s (local.get $0))",
            "  (i64.extend32_s (local.get $0))",
            "  (i32.trunc_sat_f32_s (local.get $0))",
            "  (i64.trunc_sat_f64_u (local.get $0))",
            "  (ref.null func)",
            "  (ref.is_null (local.get $0))",
            "  (ref.func $f)",
        ]
        allowed_lines = [
            "  (i32.atomic.store offset=0 align=4 (local.get $0) (i32.wrap_i64 (local.get $1)))",
            "  (i32.trunc_f32_s (local.get $0))",
            "  (i32.add (local.get $0) (i32.const 1))",
            "  (memory.grow (i32.const 1))",
            '  (data (i32.const 0) "memory.copy v128.const i32.trunc_sat_f32_s")',
        ]
        combined = "\n".join(forbidden_lines + allowed_lines) + "\n"
        cmd = f"grep -nE {json.dumps(pattern)} | grep -vE '^[0-9]+:[[:space:]]*\\(data([[:space:]]|$)' || true"
        res = subprocess.run(["bash", "-c", cmd], input=combined, capture_output=True, text=True, check=True)
        matched_nums = {int(line.split(":", 1)[0]) for line in res.stdout.splitlines() if line.strip()}
        expected_nums = set(range(1, len(forbidden_lines) + 1))
        self.assertEqual(matched_nums, expected_nums, f"grep output:\n{res.stdout}")

    def test_ci_skip_steps_override_working_directory(self):
        workflow_path = REPO_ROOT / ".github" / "workflows" / "ci.yml"
        lines = workflow_path.read_text(encoding="utf-8").splitlines()
        in_jobs = False
        job_name = None
        job_has_workdir = False
        in_steps = False
        current_step = None
        checked_skip_steps = 0

        def finish_step():
            nonlocal checked_skip_steps
            if not current_step:
                return
            name = current_step.get("name", "")
            if name.startswith("Skip ") and "run" in current_step:
                checked_skip_steps += 1
                if job_has_workdir:
                    self.assertEqual(
                        current_step.get("working-directory"),
                        ".",
                        f"job {job_name!r} step {name!r} runs without checkout under "
                        "non-root job working-directory and must set working-directory: .",
                    )

        for raw in lines:
            stripped = raw.strip()
            if not stripped or stripped.startswith("#"):
                continue
            indent = len(raw) - len(raw.lstrip(" "))
            if indent == 0:
                finish_step()
                current_step = None
                in_jobs = stripped == "jobs:"
                job_name = None
                job_has_workdir = False
                in_steps = False
                continue
            if not in_jobs:
                continue
            if indent == 2 and stripped.endswith(":"):
                finish_step()
                current_step = None
                job_name = stripped[:-1]
                job_has_workdir = False
                in_steps = False
            elif indent == 4 and stripped == "steps:":
                in_steps = True
            elif indent == 8 and stripped.startswith("working-directory:") and not in_steps:
                val = stripped.split(":", 1)[1].strip()
                job_has_workdir = val not in ("", ".")
            elif in_steps and indent == 6 and stripped.startswith("- "):
                finish_step()
                current_step = {}
                rest = stripped[2:].strip()
                if ":" in rest:
                    k, v = rest.split(":", 1)
                    current_step[k.strip()] = v.strip()
            elif in_steps and indent == 8 and current_step is not None and ":" in stripped:
                k, v = stripped.split(":", 1)
                current_step[k.strip()] = v.strip()

        finish_step()
        self.assertGreaterEqual(checked_skip_steps, 2, "expected at least 2 skip steps in ci.yml")

    def test_workflow_cache_keys_include_common_patches(self):
        expected_prefixes = ("host-deps-", "webos-deps-", "tizen-deps-", "android-deps-", "desktop-deps-")
        action_for_prefix = {
            "host-deps-": "./.github/actions/setup-host-deps",
            "webos-deps-": "./.github/actions/setup-webos-sdk",
            "android-deps-": "./.github/actions/setup-android-sdk",
        }
        all_files = [
            REPO_ROOT / ".github" / "workflows" / "ci.yml",
            REPO_ROOT / ".github" / "workflows" / "release.yml",
            *sorted((REPO_ROOT / ".github" / "actions").glob("*/action.yml")),
        ]
        seen_global = set()
        for path in all_files:
            for line in path.read_text(encoding="utf-8").splitlines():
                stripped = line.strip()
                if not stripped.startswith("key:"):
                    continue
                for prefix in expected_prefixes:
                    if prefix in stripped:
                        seen_global.add(prefix)
                        self.assertIn(
                            "'ci/patches/*'",
                            stripped,
                            f"{path.relative_to(REPO_ROOT)} cache key {stripped!r} must hash ci/patches/*",
                        )
        self.assertEqual(seen_global, set(expected_prefixes), "missing expected dependency cache keys")

        for wf_name in ("ci.yml", "release.yml"):
            text = (REPO_ROOT / ".github" / "workflows" / wf_name).read_text(encoding="utf-8")
            self.assertIn("tizen-deps-", text, f"{wf_name} missing tizen-deps- cache key")
            self.assertIn("desktop-deps-", text, f"{wf_name} missing desktop-deps- cache key")
            for prefix, action_ref in action_for_prefix.items():
                self.assertIn(
                    action_ref,
                    text,
                    f"{wf_name} must wire {action_ref} for {prefix} cache",
                )


if __name__ == "__main__":
    unittest.main()
