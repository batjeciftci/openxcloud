#!/usr/bin/env python3
"""Deterministic E2E & byte-for-byte C++ oracle parity test for cast-receiver/.

Verifies:
1. ES2018 compatibility (`check-tizen-js-es2018.py`, zero crypto.randomUUID, zero em dashes).
2. Byte-for-byte parity between compiled C++ `xbox_input_codec.cpp` + `google_cast_input_wire.cpp`
   and `cast-receiver/receiver.js` for V2 (v9/v10), Legacy (v1/v2/v7/v8/v9), ack, rumble, and
   20-byte Route B LAN UDP packets.
3. Real Headless Chromium E2E driving `cast-receiver/receiver.js` with real RTCPeerConnections:
   - CAF start({disableIdleTimeout: true, maxInactivity: 3600})
   - Exact 6 Xbox DataChannels in exact order and protocol/reliability options
   - Real H.264 SDP offer and ontrack playoutDelayHint=0 / jitterBufferTarget=0 + overlay hide
   - Local message/control Handshake -> HandshakeAck -> 6 envelopes -> authorizationRequest
   - Real P2P Route B ("oxc-input" 20-byte binary) + Route A JSON fallback + monotonic seq drop
   - 500 ms deadman neutralization emitting neutral Xbox binary report
"""

import glob
import http.server
import importlib.util
import json
import os
import shutil
import socketserver
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = TESTS_DIR.parent.parent
CAST_RECEIVER_DIR = REPO_ROOT / "platforms" / "cast-receiver"
RECEIVER_JS = CAST_RECEIVER_DIR / "receiver.js"
INDEX_HTML = CAST_RECEIVER_DIR / "index.html"


def check_es2018_and_static_guards():
    checker_path = REPO_ROOT / "ci" / "scripts" / "check-tizen-js-es2018.py"
    spec = importlib.util.spec_from_file_location("check_es2018", str(checker_path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)

    violations, count = mod.check_target_with_count(CAST_RECEIVER_DIR, run_node=True)
    if violations:
        raise AssertionError("ES2018 violations:\n" + "\n".join(violations))
    if count < 2:
        raise AssertionError(f"Expected >= 2 files in cast-receiver/, scanned {count}")

    js_text = RECEIVER_JS.read_text(encoding="utf-8")
    stripped = mod.strip_js_literals_and_comments(js_text)
    if "randomUUID" in stripped:
        raise AssertionError("receiver.js must not call crypto.randomUUID (use crypto.getRandomValues)")

    for path in (INDEX_HTML, RECEIVER_JS, CAST_RECEIVER_DIR / "README.md"):
        text = path.read_text(encoding="utf-8")
        if "\u2014" in text:
            raise AssertionError(f"Forbidden U+2014 em dash found in {path}")

    # MEDIUM-4 regression: avoid CSS `inset:` (Chromium 87+); require explicit top/right/bottom/left.
    html_text = INDEX_HTML.read_text(encoding="utf-8")
    if "inset:" in html_text or "inset :" in html_text:
        raise AssertionError("cast-receiver/index.html must not use CSS inset: (use top/right/bottom/left)")
    for prop in ("top: 0;", "right: 0;", "bottom: 0;", "left: 0;"):
        if prop not in html_text:
            raise AssertionError(f"cast-receiver/index.html missing explicit {prop}")
    if '<video id="stream" autoplay playsinline muted></video>' not in html_text:
        raise AssertionError("cast-receiver/index.html must mute #stream video element")
    if '<audio id="audioStream" autoplay></audio>' not in html_text:
        raise AssertionError("cast-receiver/index.html missing decoupled #audioStream audio element")
    print(f"  [ok] ES2018 & static checks passed ({count} files)")


def build_and_run_cpp_oracle():
    """Compile a small C++ oracle linked against real xbox_input_codec.cpp + google_cast_input_wire.cpp."""
    cxx = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        raise RuntimeError("No C++ compiler found for xbox_input_codec oracle")

    json_inc = REPO_ROOT / "third_party" / "libdatachannel" / "deps" / "json" / "include"
    if not (json_inc / "nlohmann" / "json.hpp").is_file():
        raise RuntimeError(f"Missing nlohmann/json.hpp at {json_inc}")

    oracle_src = r"""
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "google_cast_input_wire.hpp"
#include "xbox_protocol.hpp"

namespace {
std::string to_hex(const uint8_t *data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xFu]);
        out.push_back(kHex[data[i] & 0xFu]);
    }
    return out;
}
std::string to_hex(const std::vector<uint8_t> &v) { return to_hex(v.data(), v.size()); }
}  // namespace

int main() {
    using namespace xs;
    using namespace xs::cast;

    const auto meta_v9 = make_modern_input_client_metadata(9, 1, 1234.5);
    const auto meta_v10 = make_modern_input_client_metadata(10, 42, 9876.25);

    ModernGamepadSlot slot;
    slot.attach();
    GamepadState s1;
    s1.buttons = GamepadButton::kA | GamepadButton::kRB | GamepadButton::kUp | GamepadButton::kGuide;
    s1.lt = 40000;
    s1.rt = 65535;
    s1.lx = -32767;
    s1.ly = 16384;
    s1.rx = 1200;
    s1.ry = -900;
    slot.record(s1);
    ModernInputFrame f1;
    f1.frame_id = 7;
    f1.pad_count = 1;
    f1.pads[0] = slot.snapshot(0);
    const auto rep_v9_f1 = make_modern_input_report(9, 2, 1250.25, f1);
    const auto rep_v10_f1 = make_modern_input_report(10, 2, 1250.25, f1);

    // Release A, press Y, settle right stick (hypot < 0.1).
    GamepadState s2 = s1;
    s2.buttons = GamepadButton::kY | GamepadButton::kRB | GamepadButton::kUp | GamepadButton::kGuide;
    slot.record(s2);
    slot.settle_physicality();
    ModernInputFrame f2;
    f2.frame_id = 8;
    f2.pad_count = 1;
    f2.pads[0] = slot.snapshot(0);
    const auto rep_v9_f2 = make_modern_input_report(9, 3, 1266.75, f2);

    const auto leg_meta_v3 = make_legacy_input_client_metadata(3, 5, 100.0, 0);
    const auto leg_meta_v8 = make_legacy_input_client_metadata(8, 6, 200.5, 0);

    LegacyGamepadEntry leg_entry;
    leg_entry.index = 0;
    leg_entry.state = s1;
    const auto leg_v1 = make_legacy_input_report(1, 10, 500.0, &leg_entry, 1);
    const auto leg_v2 = make_legacy_input_report(2, 11, 500.0, &leg_entry, 1);
    const auto leg_v7 = make_legacy_input_report(7, 12, 500.5, &leg_entry, 1);
    const auto leg_v8 = make_legacy_input_report(8, 13, 500.5, &leg_entry, 1);
    const auto leg_empty_v8 = make_legacy_input_report(8, 14, 510.0, nullptr, 0);

    CastInputPacket route_b_pkt;
    route_b_pkt.seq = 101;
    route_b_pkt.state = s1;
    route_b_pkt.flags = kCastInputFlagKeyframe;
    const auto route_b_bin = encode_cast_input_binary(route_b_pkt);

    std::printf("{\n");
    std::printf("  \"meta_v9\": \"%s\",\n", to_hex(meta_v9).c_str());
    std::printf("  \"meta_v10\": \"%s\",\n", to_hex(meta_v10).c_str());
    std::printf("  \"rep_v9_f1\": \"%s\",\n", to_hex(rep_v9_f1).c_str());
    std::printf("  \"rep_v10_f1\": \"%s\",\n", to_hex(rep_v10_f1).c_str());
    std::printf("  \"rep_v9_f2\": \"%s\",\n", to_hex(rep_v9_f2).c_str());
    std::printf("  \"leg_meta_v3\": \"%s\",\n", to_hex(leg_meta_v3).c_str());
    std::printf("  \"leg_meta_v8\": \"%s\",\n", to_hex(leg_meta_v8).c_str());
    std::printf("  \"leg_v1\": \"%s\",\n", to_hex(leg_v1).c_str());
    std::printf("  \"leg_v2\": \"%s\",\n", to_hex(leg_v2).c_str());
    std::printf("  \"leg_v7\": \"%s\",\n", to_hex(leg_v7).c_str());
    std::printf("  \"leg_v8\": \"%s\",\n", to_hex(leg_v8).c_str());
    std::printf("  \"leg_empty_v8\": \"%s\",\n", to_hex(leg_empty_v8).c_str());
    std::printf("  \"route_b_bin\": \"%s\",\n", to_hex(route_b_bin.data(), route_b_bin.size()).c_str());
    std::printf("  \"phys_s1\": %u,\n", gamepad_physicality(s1, 0.0));
    std::printf("  \"phys_s1_settled\": %u\n", gamepad_physicality(s1, 0.1));
    std::printf("}\n");
    return 0;
}
"""
    with tempfile.TemporaryDirectory(prefix="oxc-cast-oracle-") as tmpdir:
        src_path = Path(tmpdir) / "oracle.cpp"
        bin_path = Path(tmpdir) / "oracle"
        src_path.write_text(oracle_src, encoding="utf-8")
        cmd = [
            cxx,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-O1",
            f"-I{REPO_ROOT / 'packages' / 'core' / 'src'}",
            f"-I{REPO_ROOT / 'packages' / 'xbox' / 'src'}",
            f"-I{REPO_ROOT / 'packages' / 'cast' / 'src'}",
            f"-I{json_inc}",
            str(src_path),
            str(REPO_ROOT / "packages" / "xbox" / "src" / "xbox_input_codec.cpp"),
            str(REPO_ROOT / "packages" / "cast" / "src" / "google_cast_input_wire.cpp"),
            "-o",
            str(bin_path),
        ]
        subprocess.run(cmd, check=True)
        res = subprocess.run([str(bin_path)], capture_output=True, text=True, check=True)
        return json.loads(res.stdout)


def run_node_parity_check(oracle):
    node_bin = shutil.which("node")
    if not node_bin:
        print("  [skip] node not found; skipping direct Node.js parity pass")
        return False

    script = r"""
const assert = require('assert');
const rx = require(process.argv[1]);
const oracle = JSON.parse(process.argv[2]);

function toHex(u8) {
    return Buffer.from(u8.buffer, u8.byteOffset, u8.byteLength).toString('hex');
}
function fromHex(h) {
    return new Uint8Array(Buffer.from(h, 'hex'));
}

assert.strictEqual(toHex(rx.encodeModernClientMetadata(9, 1, 1234.5)), oracle.meta_v9, 'meta_v9');
assert.strictEqual(toHex(rx.encodeModernClientMetadata(10, 42, 9876.25)), oracle.meta_v10, 'meta_v10');

const s1 = {
    buttons: rx.BUTTON.A | rx.BUTTON.RB | rx.BUTTON.UP | rx.BUTTON.GUIDE,
    lt: 40000, rt: 65535, lx: -32767, ly: 16384, rx: 1200, ry: -900
};
assert.strictEqual(rx.gamepadPhysicality(s1, 0.0), oracle.phys_s1, 'phys_s1');
assert.strictEqual(rx.gamepadPhysicality(s1, 0.1), oracle.phys_s1_settled, 'phys_s1_settled');

const slot = new rx.ModernGamepadSlot();
slot.attach();
assert.strictEqual(slot.record(s1), true);
const f1 = { frameId: 7, pads: [slot.snapshot(0)] };
assert.strictEqual(toHex(rx.encodeModernInputReport(9, 2, 1250.25, f1)), oracle.rep_v9_f1, 'rep_v9_f1');
assert.strictEqual(toHex(rx.encodeModernInputReport(10, 2, 1250.25, f1)), oracle.rep_v10_f1, 'rep_v10_f1');

const s2 = Object.assign({}, s1, {
    buttons: rx.BUTTON.Y | rx.BUTTON.RB | rx.BUTTON.UP | rx.BUTTON.GUIDE
});
assert.strictEqual(slot.record(s2), true);
assert.strictEqual(slot.settlePhysicality(), true);
const f2 = { frameId: 8, pads: [slot.snapshot(0)] };
assert.strictEqual(toHex(rx.encodeModernInputReport(9, 3, 1266.75, f2)), oracle.rep_v9_f2, 'rep_v9_f2');

assert.strictEqual(toHex(rx.encodeLegacyClientMetadata(3, 5, 100.0, 0)), oracle.leg_meta_v3, 'leg_meta_v3');
assert.strictEqual(toHex(rx.encodeLegacyClientMetadata(8, 6, 200.5, 0)), oracle.leg_meta_v8, 'leg_meta_v8');
assert.strictEqual(toHex(rx.encodeLegacyInputReport(1, 10, 500.0, [{ index: 0, state: s1 }])), oracle.leg_v1, 'leg_v1');
assert.strictEqual(toHex(rx.encodeLegacyInputReport(2, 11, 500.0, [{ index: 0, state: s1 }])), oracle.leg_v2, 'leg_v2');
assert.strictEqual(toHex(rx.encodeLegacyInputReport(7, 12, 500.5, [{ index: 0, state: s1 }])), oracle.leg_v7, 'leg_v7');
assert.strictEqual(toHex(rx.encodeLegacyInputReport(8, 13, 500.5, [{ index: 0, state: s1 }])), oracle.leg_v8, 'leg_v8');
assert.strictEqual(toHex(rx.encodeLegacyInputReport(8, 14, 510.0, [])), oracle.leg_empty_v8, 'leg_empty_v8');

// Route B 20-byte binary packet encoded by C++ decoded by receiver.js.
const decRouteB = rx.decodeRouteBInputPacket(fromHex(oracle.route_b_bin));
assert.ok(decRouteB, 'decodeRouteBInputPacket');
assert.strictEqual(decRouteB.seq, 101);
assert.strictEqual(decRouteB.flags, rx.INPUT_FLAG_KEYFRAME);
assert.deepStrictEqual(decRouteB.state, s1);

// V2 ack + rumble parsing (including 0x10 ServerMetadata prefix).
const ackBuf = new Uint8Array([0x00, 0x04, 0x78, 0x56, 0x34, 0x12]);
assert.deepStrictEqual(rx.parseModernInputAck(ackBuf), { frameId: 0x12345678 });

const rumbleWithMeta = new Uint8Array([
    0x90, 0x00, // flags = 0x80 | 0x10 (wide flags for v9)
    1, 2, 3, 4, 5, 6, 7, 8, // 8-byte ServerMetadata
    0, 0, 80, 45, 20, 120, 0xe8, 0x03, 0x10, 0x00, 2
]);
const r = rx.parseInputRumble(rumbleWithMeta, 9);
assert.ok(r);
assert.strictEqual(r.leftMotor, 80);
assert.strictEqual(r.rightMotor, 45);
assert.strictEqual(r.leftTrigger, 20);
assert.strictEqual(r.rightTrigger, 100); // clamped to 100
assert.strictEqual(r.durationMs, 1000);
assert.strictEqual(r.delayMs, 16);
assert.strictEqual(r.repeat, 2);

// Wrap-safe monotonic sequence checks.
assert.strictEqual(rx.isNewerSeq(1, 0, false), true);
assert.strictEqual(rx.isNewerSeq(2, 1, true), true);
assert.strictEqual(rx.isNewerSeq(1, 1, true), false);
assert.strictEqual(rx.isNewerSeq(0, 0xffffffff, true), true);
assert.strictEqual(rx.isNewerSeq(0xffffffff, 0, true), false);

// Deterministic state-machine regression tests for HIGH-3, MEDIUM-2, MEDIUM-3, and LOW-1.
function makeMockPcFactory(opts) {
    const o = opts || {};
    const instances = [];
    function MockDC(label, dcOpts) {
        this.label = label;
        this.options = dcOpts || {};
        this.readyState = 'open';
        this.sent = [];
        this.onopen = null;
        this.onmessage = null;
        this.onclose = null;
    }
    MockDC.prototype.send = function (d) { this.sent.push(d); };
    MockDC.prototype.close = function () { this.readyState = 'closed'; };

    function MockPC(cfg) {
        this.cfg = cfg;
        this.channels = {};
        this.addedCandidates = [];
        this.closed = false;
        this.iceGatheringState = 'complete';
        this.localDescription = null;
        this.remoteDescription = null;
        instances.push(this);
    }
    MockPC.prototype.addTransceiver = function () { return {}; };
    MockPC.prototype.createDataChannel = function (label, dcOpts) {
        const dc = new MockDC(label, dcOpts);
        this.channels[label] = dc;
        return dc;
    };
    MockPC.prototype.createOffer = function () {
        if (o.rejectOfferOnce) {
            o.rejectOfferOnce = false;
            return new Promise((_, reject) => { o.triggerRejectOffer = () => reject(new Error('stale offer failed')); });
        }
        return Promise.resolve({ type: 'offer', sdp: 'v=0\r\na=ice-ufrag:testufrag\r\n' });
    };
    MockPC.prototype.createAnswer = function () {
        return Promise.resolve({ type: 'answer', sdp: 'v=0\r\na=ice-ufrag:ansufrag\r\n' });
    };
    MockPC.prototype.setLocalDescription = function (d) {
        this.localDescription = d;
        return Promise.resolve();
    };
    MockPC.prototype.setRemoteDescription = function (d) {
        this.remoteDescription = d;
        return Promise.resolve();
    };
    MockPC.prototype.addIceCandidate = function (c) {
        this.addedCandidates.push(c);
        return Promise.resolve();
    };
    MockPC.prototype.close = function () { this.closed = true; };
    MockPC.prototype.getStats = function () {
        if (typeof o.getStats === 'function') {
            return Promise.resolve(o.getStats(this));
        }
        return Promise.resolve(new Map());
    };
    return { MockPC, instances };
}

(async () => {
    // HIGH-3A: Early input received before mediaFlowing and inside 8 ms METADATA_SETTLE_MS is flushed once ready!
    {
        let now = 1000;
        const sentToPhone = [];
        const { MockPC, instances } = makeMockPcFactory();
        const rcv = rx.createReceiver({
            RTCPeerConnection: MockPC,
            now: () => now,
            perfNow: () => now,
            sendCustomMessage: (sid, obj) => sentToPhone.push({ sid, obj })
        });
        rcv.handleCustomMessage('phone-1', { type: 'xbox_session_init', sessionNonce: 'n-h3', width: 1280, height: 720, maxFps: 60 });
        const pc = instances[0];
        pc.channels.message.onopen();
        pc.channels.message.onmessage({ data: JSON.stringify({ type: 'HandshakeAck', id: '1', cv: '0' }) });
        pc.channels.control.onopen();
        pc.channels.reliableinput.onopen(); // sends metadata at t=1000
        pc.channels.unreliableinput.onopen();
        assert.strictEqual(pc.channels.reliableinput.sent.length, 1, 'V2 clientMetadata sent');

        // Send early input at t=1002 (before mediaFlowing AND inside 8 ms settle window!).
        now = 1002;
        rcv.handleCustomMessage('phone-1', { type: 'input', seq: 1, b: rx.BUTTON.A, lt: 0, rt: 0, lx: 30000, ly: 0, rx: 0, ry: 0 });
        assert.strictEqual(pc.channels.unreliableinput.sent.length, 0, 'not sent before mediaFlowing/settle');

        // Video flows at t=1005 (still inside 8 ms settle).
        now = 1005;
        rcv.markMediaFlowing();
        rcv.runInputTick();
        assert.strictEqual(pc.channels.unreliableinput.sent.length, 0, 'waits for 8 ms metadata settle');

        // At t=1020 (> 8 ms settle), runInputTick MUST flush the buffered Button A + lx=30000 input!
        now = 1020;
        rcv.runInputTick();
        assert.strictEqual(pc.channels.unreliableinput.sent.length, 1, 'early input flushed after settle');
        const rep = pc.channels.unreliableinput.sent[0];
        const dv = new DataView(rep.buffer, rep.byteOffset, rep.byteLength);
        assert.strictEqual(rep[20 + 12], 1, 'A button transition counter = 1 (slot 12)');
        assert.strictEqual(dv.getInt16(20 + 16 + 4, true), 30000, 'lx = 30000 preserved');
        const frame1Id = dv.getUint32(14, true);

        // HIGH-3B: Delayed ACK for Frame N MUST NOT cancel retransmission of Frame N+1!
        now = 1025;
        rcv.handleCustomMessage('phone-1', { type: 'input', seq: 2, b: 0, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0 });
        assert.strictEqual(pc.channels.unreliableinput.sent.length, 2, 'Frame N+1 sent');
        const frame2Id = new DataView(pc.channels.unreliableinput.sent[1].buffer).getUint32(14, true);
        assert.strictEqual(frame2Id, frame1Id + 1);

        // Deliver STALE ACK for Frame N.
        const staleAck = new ArrayBuffer(6);
        const adv = new DataView(staleAck);
        adv.setUint16(0, 1 << 10, true);
        adv.setUint32(2, frame1Id, true);
        pc.channels.unreliableinput.onmessage({ data: staleAck });
        assert.strictEqual(rcv.getState().pendingUnacked, true, 'stale ACK did not clear pendingUnacked');

        // Advance +20 ms -> Frame N+1 MUST retransmit!
        now = 1045;
        rcv.runInputTick();
        assert.strictEqual(pc.channels.unreliableinput.sent.length, 3, 'Frame N+1 retransmitted after stale ACK');
        assert.strictEqual(new DataView(pc.channels.unreliableinput.sent[2].buffer).getUint32(14, true), frame2Id);

        // Now deliver matching ACK for Frame N+1 -> clears pendingUnacked!
        adv.setUint32(2, frame2Id, true);
        pc.channels.unreliableinput.onmessage({ data: staleAck });
        assert.strictEqual(rcv.getState().pendingUnacked, false, 'matching ACK cleared pendingUnacked');
        rcv.closeXboxSession('done');
    }

    // LOW-1 #6 + HIGH-3 Legacy mode: legacy clientMetadata gated on handshakeDone & early legacy input flushed!
    {
        let now = 2000;
        const { MockPC, instances } = makeMockPcFactory();
        const rcv = rx.createReceiver({ RTCPeerConnection: MockPC, now: () => now, perfNow: () => now, sendCustomMessage: () => {} });
        rcv.handleCustomMessage('phone-leg', { type: 'xbox_session_init', sessionNonce: 'n-leg' });
        const pc = instances[0];
        rcv.handleCustomMessage('phone-leg', {
            type: 'xbox_sdp_answer', sessionNonce: 'n-leg', sdp: 'v=0\r\n',
            inputMode: { modern: false, version: 8, reliableVersion: 0 }, remoteCandidates: []
        });
        pc.channels.input.onopen();
        assert.strictEqual(pc.channels.input.sent.length, 0, 'legacy metadata gated on handshakeDone');

        // Early input before handshake/mediaFlowing.
        rcv.handleCustomMessage('phone-leg', { type: 'input', seq: 1, b: rx.BUTTON.X, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0 });
        pc.channels.message.onmessage({ data: JSON.stringify({ type: 'HandshakeAck', id: '1', cv: '0' }) });
        assert.strictEqual(pc.channels.input.sent.length, 1, 'legacy metadata sent once HandshakeAck arrives');
        rcv.markMediaFlowing();
        now = 2020;
        rcv.runInputTick();
        assert.strictEqual(pc.channels.input.sent.length, 2, 'early legacy input flushed once media flows');
        rcv.closeXboxSession('done');
    }

    // CAF v3 start-order & ge() enforcement regression test (real Nest Hub launch timeout bug).
    function makeStrictCafMock(opts) {
        const o = opts || {};
        const sysListeners = {};
        const buses = {};
        const cafSent = [];
        let startOptions = null;
        let started = false;
        let readySent = false;

        function getBus(ns, msgType) {
            if (!buses[ns]) {
                if (started) {
                    throw new Error('New namespaces can not be requested after start has been called');
                }
                buses[ns] = { type: msgType || 'JSON', listeners: [] };
            }
            if (msgType && buses[ns].type !== msgType) {
                throw new Error('Invalid messageType for the namespace');
            }
            return buses[ns];
        }

        const context = {
            addCustomMessageListener: (ns, cb) => {
                const resolvedType = (startOptions && startOptions.customNamespaces && startOptions.customNamespaces[ns]) || 'JSON';
                const bus = getBus(ns, resolvedType);
                bus.listeners.push(cb);
            },
            addEventListener: (ev, cb) => { sysListeners[ev] = cb; },
            getSenders: () => (typeof o.getSenders === 'function' ? o.getSenders() : []),
            sendCustomMessage: (ns, sid, data) => cafSent.push({ ns, sid, data: JSON.parse(data) }),
            canDisplayType: o.canDisplayType,
            getDeviceCapabilities: o.getDeviceCapabilities,
            start: (cfg) => {
                if (o.throwOnStart) {
                    throw new Error(o.throwOnStart);
                }
                startOptions = cfg || {};
                if (startOptions.customNamespaces) {
                    for (const ns of Object.keys(startOptions.customNamespaces)) {
                        getBus(ns, startOptions.customNamespaces[ns]);
                    }
                }
                started = true;
                readySent = true;
            }
        };

        const fakeWin = {
            innerWidth: typeof o.innerWidth === 'number' ? o.innerWidth : 1920,
            innerHeight: typeof o.innerHeight === 'number' ? o.innerHeight : 1080,
            cast: {
                framework: {
                    system: {
                        EventType: { SENDER_CONNECTED: 'SC', SENDER_DISCONNECTED: 'SD' },
                        MessageType: { STRING: 'STRING', JSON: 'JSON' },
                        DeviceCapabilities: {
                            TOUCH_INPUT_SUPPORTED: 'touch_input_supported',
                            IS_TOUCH_ENABLED: 'is_touch_enabled'
                        }
                    },
                    CastReceiverContext: { getInstance: () => context }
                }
            }
        };

        return {
            fakeWin,
            context,
            sysListeners,
            buses,
            cafSent,
            isReady: () => readySent,
            getStartOptions: () => startOptions,
            dispatchCustom: (ns, ev) => {
                const bus = buses[ns];
                assert.ok(bus && bus.listeners.length > 0, 'listener registered for ' + ns);
                for (const cb of bus.listeners) cb(ev);
            }
        };
    }

    {
        // Verify mock itself rejects broken CAF v3 call order & post-start undeclared namespaces.
        const broken = makeStrictCafMock();
        broken.context.addCustomMessageListener(rx.NAMESPACE, () => {});
        assert.throws(
            () => broken.context.start({ customNamespaces: { [rx.NAMESPACE]: 'STRING' } }),
            /Invalid messageType for the namespace/
        );
        assert.strictEqual(broken.isReady(), false, 'CAF ready not sent when start() throws');

        const undeclared = makeStrictCafMock();
        undeclared.context.start({});
        assert.throws(
            () => undeclared.context.addCustomMessageListener(rx.NAMESPACE, () => {}),
            /New namespaces can not be requested after start has been called/
        );

        // Verify receiver.start() succeeds under strict CAF v3 rules with STRING bus & ready sent.
        const strictCaf = makeStrictCafMock();
        const statusEl = { textContent: '' };
        const overlayEl = { style: { display: '' }, classList: { add: () => {}, remove: () => {} } };
        const rcv = rx.createReceiver({ window: strictCaf.fakeWin, statusEl, overlayEl });
        rcv.start();
        assert.strictEqual(strictCaf.isReady(), true, 'CAF v3 start() completed and sent ready');
        assert.strictEqual(strictCaf.buses[rx.NAMESPACE].type, 'STRING', 'namespace bus created as STRING');
        assert.strictEqual(strictCaf.buses[rx.NAMESPACE].listeners.length, 1, 'custom message listener attached');
        assert.strictEqual(statusEl.textContent, 'Waiting for OpenXCloud...');

        // Verify CAF startup error is caught and surfaced on #status instead of stalling silently.
        const failingCaf = makeStrictCafMock({ throwOnStart: 'Invalid messageType for the namespace' });
        const errStatusEl = { textContent: '' };
        const origErr = console.error;
        let loggedErr = false;
        console.error = () => { loggedErr = true; };
        try {
            const failRcv = rx.createReceiver({ window: failingCaf.fakeWin, statusEl: errStatusEl, overlayEl });
            failRcv.start();
        } finally {
            console.error = origErr;
        }
        assert.strictEqual(loggedErr, true, 'CAF startup error logged to console.error');
        assert.ok(errStatusEl.textContent.indexOf('Invalid messageType for the namespace') !== -1, 'CAF startup error displayed on #status');
    }

    // MEDIUM-2: Bystander Cast sender cannot hijack activeSenderId or block active sender teardown!
    {
        let now = 3000;
        let sendersList = [{ id: 'phone-A' }, { id: 'bystander-home' }];
        const strictCaf = makeStrictCafMock({ getSenders: () => sendersList });
        const { MockPC, instances } = makeMockPcFactory();
        const rcv = rx.createReceiver({ window: strictCaf.fakeWin, RTCPeerConnection: MockPC, now: () => now, perfNow: () => now });
        rcv.start();
        assert.strictEqual(strictCaf.isReady(), true, 'MEDIUM-2 CAF start reached ready');
        strictCaf.dispatchCustom(rx.NAMESPACE, { senderId: 'phone-A', data: JSON.stringify({ type: 'xbox_session_init', sessionNonce: 'n-m2' }) });
        assert.strictEqual(rcv.getState().activeSenderId, 'phone-A');

        // Bystander connects -> receives receiver_ready directly without hijacking activeSenderId!
        strictCaf.sysListeners.SC({ senderId: 'bystander-home' });
        assert.strictEqual(rcv.getState().activeSenderId, 'phone-A', 'bystander did not hijack activeSenderId');
        const readyMsg = strictCaf.cafSent.find(m => m.sid === 'bystander-home' && m.data.type === 'receiver_ready');
        assert.ok(readyMsg, 'bystander received receiver_ready');
        assert.strictEqual(readyMsg.data.canDisplay1080p, true, 'default canDisplay1080p=true when CAF method absent');
        assert.strictEqual(readyMsg.data.isTouchDisplay, false, 'default isTouchDisplay=false when CAF method absent');

        // Bystander cannot stop session or inject input.
        strictCaf.dispatchCustom(rx.NAMESPACE, { senderId: 'bystander-home', data: JSON.stringify({ type: 'xbox_session_stop' }) });
        assert.ok(rcv.getState().xboxPc !== null, 'bystander stop ignored');
        rcv.markMediaFlowing();
        assert.ok(strictCaf.cafSent.some(m => m.sid === 'phone-A' && m.data.type === 'media_flowing'), 'media_flowing routed to phone-A');

        // Active sender disconnects while bystander stays connected -> session MUST tear down!
        sendersList = [{ id: 'bystander-home' }];
        strictCaf.sysListeners.SD({ senderId: 'phone-A' });
        assert.strictEqual(rcv.getState().xboxPc, null, 'session torn down when active sender disconnected');
        assert.strictEqual(instances[0].closed, true);
    }

    // P1-1: CAF hardware capability reporting in receiver_ready (1080p Chromecast vs Nest Hub Max).
    {
        // Standard 1080p/4K Chromecast: 1280x720 CSS viewport, canDisplayType(1080p)=true, non-touch.
        const ccCaf = makeStrictCafMock({
            innerWidth: 1280,
            innerHeight: 720,
            canDisplayType: (mime, codec, w, h) => mime === 'video/mp4' && w === 1920 && h === 1080,
            getDeviceCapabilities: () => ({ touch_input_supported: false })
        });
        const ccRcv = rx.createReceiver({ window: ccCaf.fakeWin });
        ccRcv.start();
        ccCaf.sysListeners.SC({ senderId: 'phone-cc' });
        const ccReady = ccCaf.cafSent.find(m => m.data.type === 'receiver_ready');
        assert.ok(ccReady);
        assert.strictEqual(ccReady.data.screenW, 1280);
        assert.strictEqual(ccReady.data.screenH, 720);
        assert.strictEqual(ccReady.data.canDisplay1080p, true, 'Chromecast 1280x720 CSS reports canDisplay1080p=true');
        assert.strictEqual(ccReady.data.isTouchDisplay, false, 'Chromecast reports isTouchDisplay=false');

        // Nest Hub Max smart display: 1280x800 touch display, canDisplayType(1080p)=false.
        const hubCaf = makeStrictCafMock({
            innerWidth: 1280,
            innerHeight: 800,
            canDisplayType: () => false,
            getDeviceCapabilities: () => ({ touch_input_supported: true })
        });
        const hubRcv = rx.createReceiver({ window: hubCaf.fakeWin });
        hubRcv.start();
        hubCaf.sysListeners.SC({ senderId: 'phone-hub' });
        const hubReady = hubCaf.cafSent.find(m => m.data.type === 'receiver_ready');
        assert.ok(hubReady);
        assert.strictEqual(hubReady.data.screenW, 1280);
        assert.strictEqual(hubReady.data.screenH, 800);
        assert.strictEqual(hubReady.data.canDisplay1080p, false, 'Nest Hub reports canDisplay1080p=false');
        assert.strictEqual(hubReady.data.isTouchDisplay, true, 'Nest Hub reports isTouchDisplay=true');
    }

    // MEDIUM-3: Stale session offer rejection cannot kill Session 2, and local_input_ice forwards candidates!
    {
        let now = 4000;
        const sentToPhone = [];
        const factoryState = { rejectOfferOnce: true, triggerRejectOffer: null };
        const { MockPC, instances } = makeMockPcFactory(factoryState);
        const rcv = rx.createReceiver({
            RTCPeerConnection: MockPC,
            now: () => now,
            perfNow: () => now,
            sendCustomMessage: (sid, obj) => sentToPhone.push({ sid, obj })
        });
        rcv.handleCustomMessage('phone-1', { type: 'xbox_session_init', sessionNonce: 'sess-1' });
        rcv.handleCustomMessage('phone-1', { type: 'xbox_session_init', sessionNonce: 'sess-2' });
        // Trigger Session 1's pending createOffer rejection after Session 2 is active.
        factoryState.triggerRejectOffer();
        await new Promise(r => setTimeout(r, 15));
        assert.strictEqual(rcv.getState().sessionNonce, 'sess-2', 'Session 2 survived Session 1 rejection');
        assert.ok(rcv.getState().xboxPc === instances[1], 'Session 2 PC intact');
        assert.ok(!sentToPhone.some(m => m.obj.type === 'xbox_error'), 'no spurious xbox_error from stale session');

        // local_input_offer with mismatched nonce ignored; matching nonce + local_input_ice accepted!
        rcv.handleCustomMessage('phone-1', { type: 'local_input_offer', sessionNonce: 'sess-1', sdp: 'v=0\r\n' });
        assert.strictEqual(rcv.getState().localInputPc, null, 'wrong-nonce local_input_offer ignored');

        rcv.handleCustomMessage('phone-1', { type: 'local_input_offer', sessionNonce: 'sess-2', sdp: 'v=0\r\n', candidates: [] });
        const lpc = rcv.getState().localInputPc;
        assert.ok(lpc !== null, 'valid local_input_offer created localInputPc');
        rcv.handleCustomMessage('phone-1', {
            type: 'local_input_ice',
            sessionNonce: 'sess-2',
            candidates: [{ candidate: 'candidate:1 1 udp 1 192.168.1.2 5000 typ host', sdpMid: '0', sdpMLineIndex: 0 }]
        });
        assert.strictEqual(lpc.addedCandidates.length, 1, 'local_input_ice candidate forwarded');
        rcv.closeXboxSession('done');
    }

    // Decoupled <audio>, 0 ms receiver hints on both tracks, and PII-free receiver_stats sampling.
    {
        let statsCall = 0;
        const sentToPhone = [];
        const factoryState = {
            getStats: (pc) => {
                const map = new Map();
                if (pc === instances[0]) {
                    statsCall += 1;
                    map.set('v1', {
                        type: 'inbound-rtp',
                        kind: 'video',
                        decoderImplementation: 'MediaCodec',
                        framesPerSecond: 59.94,
                        frameWidth: 1280,
                        frameHeight: 720,
                        totalDecodeTime: statsCall === 1 ? 0.12 : 0.24,
                        framesDecoded: statsCall === 1 ? 60 : 120,
                        jitterBufferDelay: statsCall === 1 ? 0.48 : 0.90,
                        jitterBufferEmittedCount: statsCall === 1 ? 60 : 120
                    });
                    map.set('a1', {
                        type: 'inbound-rtp',
                        kind: 'audio',
                        jitterBufferDelay: statsCall === 1 ? 1.50 : 3.00,
                        jitterBufferEmittedCount: statsCall === 1 ? 50 : 100
                    });
                    map.set('t1', { type: 'transport', selectedCandidatePairId: 'cp1' });
                    map.set('cp1', {
                        type: 'candidate-pair',
                        id: 'cp1',
                        state: 'succeeded',
                        nominated: true,
                        currentRoundTripTime: 0.0184,
                        localCandidateId: '192.168.1.99'
                    });
                } else {
                    map.set('cp-lan', {
                        type: 'candidate-pair',
                        id: 'cp-lan',
                        state: 'succeeded',
                        nominated: true,
                        currentRoundTripTime: 0.0007
                    });
                }
                return map;
            }
        };
        const { MockPC, instances } = makeMockPcFactory(factoryState);
        const videoEl = { muted: false, srcObject: null, play: () => Promise.resolve() };
        const audioEl = { srcObject: null, play: () => Promise.resolve() };
        const rcv = rx.createReceiver({
            RTCPeerConnection: MockPC,
            videoEl,
            audioEl,
            sendCustomMessage: (sid, obj) => sentToPhone.push({ sid, obj })
        });
        rcv.handleCustomMessage('phone-1', { type: 'xbox_session_init', sessionNonce: 'sess-stats' });
        const pc = instances[0];
        const vRx = { jitterBufferTarget: 50, playoutDelayHint: 0.05 };
        const aRx = { jitterBufferTarget: 50, playoutDelayHint: 0.05 };
        const vStream = { kind: 'vstream' };
        const aStream = { kind: 'astream' };
        pc.ontrack({ track: { kind: 'video' }, receiver: vRx, streams: [vStream] });
        pc.ontrack({ track: { kind: 'audio' }, receiver: aRx, streams: [aStream] });
        assert.strictEqual(vRx.jitterBufferTarget, 0, 'video jitterBufferTarget=0');
        assert.strictEqual(vRx.playoutDelayHint, 0, 'video playoutDelayHint=0');
        assert.strictEqual(aRx.jitterBufferTarget, 0, 'audio jitterBufferTarget=0');
        assert.strictEqual(aRx.playoutDelayHint, 0, 'audio playoutDelayHint=0');
        assert.strictEqual(videoEl.muted, true, 'videoEl muted for decoupled audio');
        assert.strictEqual(videoEl.srcObject, vStream, 'video routed to videoEl');
        assert.strictEqual(audioEl.srcObject, aStream, 'audio routed to audioEl');

        rcv.handleCustomMessage('phone-1', { type: 'local_input_offer', sessionNonce: 'sess-stats', sdp: 'v=0\r\n', candidates: [] });
        const firstStats = await rcv.sampleStats();
        assert.ok(firstStats, 'sampleStats emitted first sample');
        assert.strictEqual(firstStats.type, 'receiver_stats');
        assert.strictEqual(firstStats.decoder, 'MediaCodec');
        assert.strictEqual(firstStats.width, 1280);
        assert.strictEqual(firstStats.height, 720);
        assert.strictEqual(firstStats.fps, 59.9);
        assert.strictEqual(firstStats.decodeMs, 2);
        assert.strictEqual(firstStats.videoJbMs, 8);
        assert.strictEqual(firstStats.audioJbMs, 30);
        assert.strictEqual(firstStats.xboxRttMs, 18.4);
        assert.strictEqual(firstStats.lanRttMs, 0.7);
        const serialized = JSON.stringify(firstStats);
        assert.strictEqual(serialized.indexOf('192.168.1.99'), -1, 'zero IPs in receiver_stats');

        const secondStats = await rcv.sampleStats();
        assert.strictEqual(secondStats.videoJbMs, 7, 'delta videoJbMs computed on second sample');

        rcv.closeXboxSession('done');
        assert.strictEqual(videoEl.srcObject, null, 'videoEl.srcObject cleared on close');
        assert.strictEqual(audioEl.srcObject, null, 'audioEl.srcObject cleared on close');
        assert.strictEqual(await rcv.sampleStats(), null, 'sampleStats no-op after closeXboxSession');
    }

    console.log('NODE_PARITY_OK');
})().catch((err) => {
    console.error(err);
    process.exit(1);
});
"""
    res = subprocess.run(
        [node_bin, "-e", script, str(RECEIVER_JS), json.dumps(oracle)],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0 or "NODE_PARITY_OK" not in res.stdout:
        raise AssertionError(
            f"Node.js C++ oracle parity failed:\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    print("  [ok] Node.js byte-for-byte C++ xbox_input_codec oracle parity passed")
    return True


def find_chromium_binary():
    env_bin = os.environ.get("CHROME_BIN")
    if env_bin and os.path.isfile(env_bin) and os.access(env_bin, os.X_OK):
        return env_bin
    for name in ("google-chrome", "google-chrome-stable", "chromium", "chromium-browser"):
        found = shutil.which(name)
        if found:
            return found
    home = Path.home()
    candidates = sorted(
        glob.glob(str(home / ".cache/ms-playwright/chromium-*/chrome-linux*/chrome")),
        reverse=True,
    ) + sorted(
        glob.glob(str(home / ".cache/ms-playwright/chromium_headless_shell-*/chrome-linux*/headless_shell")),
        reverse=True,
    )
    for cand in candidates:
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def run_headless_chromium_e2e(oracle):
    chrome = find_chromium_binary()
    if not chrome:
        if os.environ.get("OXC_REQUIRE_CHROMIUM") == "1":
            raise RuntimeError("OXC_REQUIRE_CHROMIUM=1 set, but no Chromium binary found")
        print("  [skip] No Headless Chromium binary found on host; skipping browser WebRTC E2E")
        return False

    result_event = threading.Event()
    result_box = {}

    harness_html = """<!DOCTYPE html>
<html>
<head><meta charset="utf-8"><title>OpenXCloud Cast Receiver E2E</title></head>
<body>
<video id="stream" autoplay playsinline muted></video>
<audio id="audioStream" autoplay></audio>
<div id="overlay"><p id="status">Waiting</p></div>
<script>
window.__OXC_CAST_NO_AUTOSTART__ = true;
</script>
<script src="/receiver.js"></script>
<script>
(function () {
    'use strict';
    var oracle = __ORACLE_JSON__;
    var reportSent = false;

    function finish(ok, details) {
        if (reportSent) return;
        reportSent = true;
        fetch('/report', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ ok: ok, details: details })
        }).catch(function () {});
    }

    window.addEventListener('error', function (ev) {
        finish(false, { error: 'window.error: ' + (ev && ev.message ? ev.message : String(ev)) });
    });
    window.addEventListener('unhandledrejection', function (ev) {
        finish(false, { error: 'unhandledrejection: ' + String(ev && ev.reason ? ev.reason : ev) });
    });

    function assert(cond, msg) {
        if (!cond) throw new Error('Assertion failed: ' + msg);
    }

    function toHex(buf) {
        var u8 = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
        var out = '';
        for (var i = 0; i < u8.length; i += 1) {
            var h = u8[i].toString(16);
            out += (h.length === 1 ? '0' + h : h);
        }
        return out;
    }

    function fromHex(h) {
        var out = new Uint8Array(h.length / 2);
        for (var i = 0; i < out.length; i += 1) {
            out[i] = parseInt(h.substr(i * 2, 2), 16);
        }
        return out;
    }

    try {
        var rxMod = window.OpenXCloudCastReceiver;
        assert(rxMod && typeof rxMod.createReceiver === 'function', 'module exported');

        // 1. Verify strict CAF v3 context.start() order & custom namespace registration via mock window.cast.
        var cafStartOpts = null;
        var cafStarted = false;
        var cafReadySent = false;
        var cafBuses = {};
        var cafListeners = {};
        var cafSysListeners = {};
        var cafSent = [];
        function cafGetBus(ns, msgType) {
            if (!cafBuses[ns]) {
                if (cafStarted) {
                    throw new Error('New namespaces can not be requested after start has been called');
                }
                cafBuses[ns] = { type: msgType || 'JSON' };
            }
            if (msgType && cafBuses[ns].type !== msgType) {
                throw new Error('Invalid messageType for the namespace');
            }
            return cafBuses[ns];
        }
        window.cast = {
            framework: {
                system: {
                    EventType: { SENDER_CONNECTED: 'sc', SENDER_DISCONNECTED: 'sd' },
                    MessageType: { STRING: 'STRING', JSON: 'JSON' }
                },
                CastReceiverContext: {
                    getInstance: function () {
                        return {
                            addCustomMessageListener: function (ns, cb) {
                                var resolvedType = (cafStartOpts && cafStartOpts.customNamespaces && cafStartOpts.customNamespaces[ns]) || 'JSON';
                                cafGetBus(ns, resolvedType);
                                cafListeners[ns] = cb;
                            },
                            addEventListener: function (ev, cb) { cafSysListeners[ev] = cb; },
                            canDisplayType: function () { return true; },
                            getDeviceCapabilities: function () { return { touch_input_supported: false }; },
                            getSenders: function () { return [{ id: 'sender-test' }]; },
                            sendCustomMessage: function (ns, sid, data) {
                                cafSent.push({ ns: ns, sid: sid, data: JSON.parse(data) });
                            },
                            start: function (opts) {
                                cafStartOpts = opts || {};
                                if (cafStartOpts.customNamespaces) {
                                    var keys = Object.keys(cafStartOpts.customNamespaces);
                                    for (var k = 0; k < keys.length; k += 1) {
                                        cafGetBus(keys[k], cafStartOpts.customNamespaces[keys[k]]);
                                    }
                                }
                                cafStarted = true;
                                cafReadySent = true;
                            }
                        };
                    }
                }
            }
        };

        // Track exact DataChannel creation order & options on RTCPeerConnection.
        var NativeRTCPC = window.RTCPeerConnection;
        var createdChannels = [];
        var trackedPcs = [];
        function InstrumentedRTCPC(cfg) {
            var pc = new NativeRTCPC(cfg);
            trackedPcs.push(pc);
            var origCreateDc = pc.createDataChannel.bind(pc);
            pc.createDataChannel = function (label, opts) {
                createdChannels.push({ label: label, options: opts || {} });
                return origCreateDc(label, opts);
            };
            return pc;
        }
        InstrumentedRTCPC.prototype = NativeRTCPC.prototype;

        var fakeNow = 10000;
        var receiver = rxMod.createReceiver({
            window: window,
            document: document,
            RTCPeerConnection: InstrumentedRTCPC,
            RTCRtpReceiver: window.RTCRtpReceiver,
            now: function () { return fakeNow; },
            perfNow: function () { return 1250.25; }
        });
        receiver.start();

        assert(cafReadySent === true, 'CAF v3 ready sent without start() throw');
        assert(cafStartOpts && cafStartOpts.disableIdleTimeout === true, 'CAF disableIdleTimeout');
        assert(cafStartOpts.maxInactivity === 3600, 'CAF maxInactivity');
        assert(cafBuses[rxMod.NAMESPACE] && cafBuses[rxMod.NAMESPACE].type === 'STRING', 'CAF bus type STRING');
        assert(typeof cafListeners[rxMod.NAMESPACE] === 'function', 'CAF namespace registered');
        assert(typeof cafSysListeners.sc === 'function', 'CAF SENDER_CONNECTED registered');
        cafSysListeners.sc({ senderId: 'sender-test' });
        var readyEvt = null;
        for (var rIdx = 0; rIdx < cafSent.length; rIdx += 1) {
            if (cafSent[rIdx].data.type === 'receiver_ready') readyEvt = cafSent[rIdx].data;
        }
        assert(readyEvt !== null, 'receiver_ready emitted on SENDER_CONNECTED');
        assert(readyEvt.canDisplay1080p === true, 'receiver_ready canDisplay1080p boolean');
        assert(readyEvt.isTouchDisplay === false, 'receiver_ready isTouchDisplay boolean');

        // 2. Drive xbox_session_init -> verify exact 6 DataChannels & real H.264 SDP offer!
        cafListeners[rxMod.NAMESPACE]({
            senderId: 'sender-test',
            data: JSON.stringify({
                type: 'xbox_session_init',
                sessionNonce: 'nonce-1',
                homeMode: false,
                width: 1920,
                height: 1080,
                maxFps: 60,
                iceServers: []
            })
        });

        var expected = [
            { label: 'unreliableinput', protocol: '2.0', ordered: false, maxRetransmits: 0 },
            { label: 'reliableinput', protocol: '2.0', ordered: true },
            { label: 'input', protocol: '1.0', ordered: true },
            { label: 'chat', protocol: 'chatV1', ordered: true },
            { label: 'control', protocol: 'controlV1', ordered: true },
            { label: 'message', protocol: 'messageV1', ordered: true }
        ];
        assert(createdChannels.length === 6, '6 Xbox DataChannels created');
        for (var i = 0; i < 6; i += 1) {
            assert(createdChannels[i].label === expected[i].label, 'DC order ' + i);
            assert(createdChannels[i].options.protocol === expected[i].protocol, 'DC proto ' + i);
            assert(createdChannels[i].options.ordered === expected[i].ordered, 'DC ordered ' + i);
            if (typeof expected[i].maxRetransmits === 'number') {
                assert(createdChannels[i].options.maxRetransmits === expected[i].maxRetransmits, 'DC maxRetransmits ' + i);
            }
        }

        // Wait for real SDP offer emitted to Phone.
        function waitFor(pred, timeoutMs, label) {
            return new Promise(function (resolve, reject) {
                var start = Date.now();
                function poll() {
                    var v = pred();
                    if (v) return resolve(v);
                    if (Date.now() - start > timeoutMs) {
                        return reject(new Error('Timeout waiting for: ' + label));
                    }
                    setTimeout(poll, 20);
                }
                poll();
            });
        }

        waitFor(function () {
            for (var k = 0; k < cafSent.length; k += 1) {
                if (cafSent[k].data.type === 'xbox_sdp_offer') return cafSent[k].data;
            }
            return null;
        }, 5000, 'xbox_sdp_offer').then(function (offerMsg) {
            assert(offerMsg.sessionNonce === 'nonce-1', 'offer nonce');
            assert(offerMsg.sdp.indexOf('m=audio') !== -1, 'SDP has m=audio');
            assert(offerMsg.sdp.indexOf('m=video') !== -1, 'SDP has m=video');
            assert(offerMsg.sdp.indexOf('H264') !== -1, 'SDP has H264');
            assert(offerMsg.sdp.indexOf('m=application') !== -1, 'SDP has DataChannel');
            assert(offerMsg.iceUfrag.length > 0, 'iceUfrag extracted');

            // 3. Connect a real simulated Xbox RTCPeerConnection to receiver's xboxPc!
            var simXbox = new NativeRTCPC({ iceServers: [] });
            var xboxDcs = {};
            var xboxMsgRx = [];
            var xboxCtrlRx = [];
            var xboxUnrelRx = [];
            var xboxRelRx = [];

            simXbox.ondatachannel = function (ev) {
                var dc = ev.channel;
                dc.binaryType = 'arraybuffer';
                xboxDcs[dc.label] = dc;
                dc.onmessage = function (mev) {
                    if (dc.label === 'message') {
                        var parsed = JSON.parse(mev.data);
                        xboxMsgRx.push(parsed);
                        if (parsed.type === 'Handshake') {
                            dc.send(JSON.stringify({ type: 'HandshakeAck', version: 'messageV1', id: parsed.id, cv: '0' }));
                        }
                    } else if (dc.label === 'control') {
                        xboxCtrlRx.push(JSON.parse(mev.data));
                    } else if (dc.label === 'unreliableinput') {
                        xboxUnrelRx.push(new Uint8Array(mev.data));
                    } else if (dc.label === 'reliableinput') {
                        xboxRelRx.push(new Uint8Array(mev.data));
                    }
                };
            };

            // MEDIUM-1 regression: ontrack sets playoutDelayHint/jitterBufferTarget, does NOT hide
            // overlay or mark mediaFlowing prematurely before real <video> playback flows!
            var fakeVideoReceiver = { playoutDelayHint: 0.5, jitterBufferTarget: 100 };
            var fakeAudioReceiver = { playoutDelayHint: 0.5, jitterBufferTarget: 100 };
            var canvas = document.createElement('canvas');
            canvas.width = 64;
            canvas.height = 36;
            var ctx2d = canvas.getContext('2d');
            ctx2d.fillStyle = '#1b8a5a';
            ctx2d.fillRect(0, 0, 64, 36);
            var realVideoStream = canvas.captureStream(10);
            var realVideoTrack = realVideoStream.getVideoTracks()[0];
            var audioCtx = new (window.AudioContext || window.webkitAudioContext)();
            var audioDest = audioCtx.createMediaStreamDestination();
            var realAudioStream = audioDest.stream;
            var realAudioTrack = realAudioStream.getAudioTracks()[0];
            var st = receiver.getState();
            st.xboxPc.ontrack({ track: realVideoTrack, receiver: fakeVideoReceiver, streams: [realVideoStream] });
            st.xboxPc.ontrack({ track: realAudioTrack, receiver: fakeAudioReceiver, streams: [realAudioStream] });
            assert(fakeVideoReceiver.playoutDelayHint === 0, 'video playoutDelayHint=0');
            assert(fakeVideoReceiver.jitterBufferTarget === 0, 'video jitterBufferTarget=0');
            assert(fakeAudioReceiver.playoutDelayHint === 0, 'audio playoutDelayHint=0');
            assert(fakeAudioReceiver.jitterBufferTarget === 0, 'audio jitterBufferTarget=0');
            var streamVideoEl = document.getElementById('stream');
            var streamAudioEl = document.getElementById('audioStream');
            assert(streamVideoEl.muted === true, 'video element stays muted');
            assert(streamVideoEl.srcObject && streamVideoEl.srcObject.getVideoTracks().length === 1, 'video track isolated on #stream');
            assert(streamVideoEl.srcObject.getAudioTracks().length === 0, 'no audio track on #stream');
            assert(streamAudioEl.srcObject && streamAudioEl.srcObject.getAudioTracks().length === 1, 'audio track isolated on #audioStream');
            assert(streamAudioEl.srcObject.getVideoTracks().length === 0, 'no video track on #audioStream');
            assert(receiver.getState().mediaFlowing === false, 'ontrack did NOT prematurely mark mediaFlowing');
            assert(document.getElementById('overlay').style.display !== 'none', 'overlay stays visible until <video> plays');

            // Paint a frame so Chromium <video> decodes real media and fires loadeddata/playing!
            ctx2d.fillStyle = '#2ea043';
            ctx2d.fillRect(8, 8, 48, 20);
            var framePump = setInterval(function () {
                ctx2d.fillRect(0, 0, 64, 36);
            }, 50);

            var xboxCandidates = [];
            simXbox.onicecandidate = function (ev) {
                if (ev.candidate) {
                    xboxCandidates.push({
                        candidate: ev.candidate.candidate,
                        sdpMid: ev.candidate.sdpMid,
                        sdpMLineIndex: ev.candidate.sdpMLineIndex
                    });
                }
            };

            return simXbox.setRemoteDescription({ type: 'offer', sdp: offerMsg.sdp }).then(function () {
                var p = Promise.resolve();
                for (var c = 0; c < offerMsg.candidates.length; c += 1) {
                    (function (cand) {
                        p = p.then(function () { return simXbox.addIceCandidate(cand).catch(function () {}); });
                    })(offerMsg.candidates[c]);
                }
                return p;
            }).then(function () {
                return simXbox.createAnswer();
            }).then(function (ans) {
                return simXbox.setLocalDescription(ans);
            }).then(function () {
                return new Promise(function (r) { setTimeout(r, 250); });
            }).then(function () {
                cafListeners[rxMod.NAMESPACE]({
                    senderId: 'sender-test',
                    data: JSON.stringify({
                        type: 'xbox_sdp_answer',
                        sessionNonce: 'nonce-1',
                        sdp: simXbox.localDescription.sdp,
                        inputMode: { modern: true, version: 9, reliableVersion: 9 },
                        remoteCandidates: xboxCandidates
                    })
                });
                return waitFor(function () {
                    return receiver.getState().mediaFlowing === true &&
                        document.getElementById('overlay').style.display === 'none' &&
                        xboxMsgRx.length >= 7 && xboxCtrlRx.length >= 2 && xboxRelRx.length >= 1;
                }, 5000, 'real <video> playing + Xbox handshake + 6 envelopes + control bootstrap + clientMetadata');
            }).then(function () {
                clearInterval(framePump);
                // Verify handshake + 6 system envelopes + authorizationRequest + metadata!
                assert(xboxMsgRx[0].type === 'Handshake', 'Handshake sent');
                var targets = xboxMsgRx.slice(1).map(function (m) { return m.target; });
                assert(targets.indexOf('/streaming/systemUi/configuration') !== -1, 'env 1');
                assert(targets.indexOf('/streaming/characteristics/dimensionschanged') !== -1, 'env 6');
                var hasAuth = xboxCtrlRx.some(function (m) { return m.message === 'authorizationRequest'; });
                assert(hasAuth, 'authorizationRequest sent');
                assert(xboxRelRx[0].byteLength === 15, '15-byte V2 clientMetadata received');

                // Advance clock past 8 ms metadata settle window so gamepad input flows immediately.
                fakeNow += 20;

                // 4. Real P2P Route B ("oxc-input") DataChannel over local RTCPeerConnection!
                var phoneLocalPc = new NativeRTCPC({ iceServers: [] });
                var phoneLocalDc = phoneLocalPc.createDataChannel('oxc-input', { ordered: false, maxRetransmits: 0 });
                phoneLocalDc.binaryType = 'arraybuffer';
                var phoneCands = [];
                phoneLocalPc.onicecandidate = function (ev) {
                    if (ev.candidate) {
                        phoneCands.push({
                            candidate: ev.candidate.candidate,
                            sdpMid: ev.candidate.sdpMid,
                            sdpMLineIndex: ev.candidate.sdpMLineIndex
                        });
                    }
                };
                return phoneLocalPc.createOffer().then(function (lo) {
                    return phoneLocalPc.setLocalDescription(lo);
                }).then(function () {
                    return new Promise(function (r) { setTimeout(r, 200); });
                }).then(function () {
                    cafListeners[rxMod.NAMESPACE]({
                        senderId: 'sender-test',
                        data: JSON.stringify({
                            type: 'local_input_offer',
                            sessionNonce: 'nonce-1',
                            sdp: phoneLocalPc.localDescription.sdp,
                            candidates: phoneCands
                        })
                    });
                    return waitFor(function () {
                        for (var k = 0; k < cafSent.length; k += 1) {
                            if (cafSent[k].data.type === 'local_input_answer') return cafSent[k].data;
                        }
                        return null;
                    }, 5000, 'local_input_answer');
                }).then(function (la) {
                    return phoneLocalPc.setRemoteDescription({ type: 'answer', sdp: la.sdp }).then(function () {
                        var p = Promise.resolve();
                        for (var c = 0; c < la.candidates.length; c += 1) {
                            (function (cand) {
                                p = p.then(function () { return phoneLocalPc.addIceCandidate(cand).catch(function () {}); });
                            })(la.candidates[c]);
                        }
                        return p;
                    });
                }).then(function () {
                    return waitFor(function () { return phoneLocalDc.readyState === 'open'; }, 5000, 'oxc-input open');
                }).then(function () {
                    // Send exact C++-encoded 20-byte Route B packet (seq=101, keyframe flag set)!
                    var beforeUnrel = xboxUnrelRx.length;
                    phoneLocalDc.send(fromHex(oracle.route_b_bin));
                    return waitFor(function () {
                        return xboxUnrelRx.length > beforeUnrel && receiver.getState().activeInputRoute === 'local_udp';
                    }, 5000, 'Route B binary input forwarded to Xbox');
                }).then(function () {
                    var lastReport = xboxUnrelRx[xboxUnrelRx.length - 1];
                    assert(lastReport.byteLength === 60, 'V2 v9 1-pad report is 60 bytes');
                    assert(receiver.getState().lastSeq === 101, 'Route B seq=101 tracked');

                    // 5. Route A JSON fallback: stale seq=100 MUST be dropped; newer seq=102 accepted!
                    cafListeners[rxMod.NAMESPACE]({
                        senderId: 'sender-test',
                        data: JSON.stringify({
                            type: 'input', seq: 100, b: 0, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0
                        })
                    });
                    assert(receiver.getState().lastSeq === 101, 'stale seq=100 dropped');
                    assert(receiver.getState().currentState.buttons !== 0, 'stale packet did not zero state');

                    cafListeners[rxMod.NAMESPACE]({
                        senderId: 'sender-test',
                        data: JSON.stringify({
                            type: 'input', seq: 102, b: rxMod.BUTTON.B, lt: 0, rt: 0, lx: 20000, ly: 0, rx: 0, ry: 0
                        })
                    });
                    assert(receiver.getState().lastSeq === 102, 'Route A seq=102 accepted');
                    assert(receiver.getState().activeInputRoute === 'cast_fallback', 'route switched to cast_fallback');
                    assert(receiver.getState().currentState.buttons === rxMod.BUTTON.B, 'Route A state applied');

                    // 6. 500 ms deadman neutralization when phone drops!
                    var countBeforeDeadman = xboxUnrelRx.length;
                    fakeNow += 550;
                    receiver.runInputTick();
                    return waitFor(function () {
                        return xboxUnrelRx.length > countBeforeDeadman;
                    }, 2000, 'deadman neutral report sent to Xbox').then(function () {
                        var stAfter = receiver.getState();
                        assert(stAfter.deadmanNeutralized === true, 'deadmanNeutralized flag set');
                        assert(stAfter.currentState.buttons === 0 && stAfter.currentState.lx === 0, 'state zeroed by deadman');

                        // 7. Full C++ oracle parity inside Chromium V8 as well!
                        assert(toHex(rxMod.encodeModernClientMetadata(9, 1, 1234.5)) === oracle.meta_v9, 'v8 meta_v9');
                        assert(toHex(rxMod.encodeLegacyInputReport(8, 13, 500.5, [{
                            index: 0,
                            state: { buttons: rxMod.BUTTON.A | rxMod.BUTTON.RB | rxMod.BUTTON.UP | rxMod.BUTTON.GUIDE,
                                     lt: 40000, rt: 65535, lx: -32767, ly: 16384, rx: 1200, ry: -900 }
                        }])) === oracle.leg_v8, 'v8 leg_v8');

                        // 8. Verify live Chromium getStats() emits PII-free receiver_stats and teardown clears #audioStream.
                        return receiver.sampleStats().then(function (statsPayload) {
                            assert(statsPayload && statsPayload.type === 'receiver_stats', 'Chromium receiver_stats emitted');
                            assert(typeof statsPayload.decoder === 'string', 'decoder string present');
                            assert(typeof statsPayload.fps === 'number', 'fps number present');
                            assert(typeof statsPayload.decodeMs === 'number', 'decodeMs number present');
                            assert(typeof statsPayload.videoJbMs === 'number', 'videoJbMs number present');
                            assert(typeof statsPayload.audioJbMs === 'number', 'audioJbMs number present');
                            assert(typeof statsPayload.xboxRttMs === 'number', 'xboxRttMs number present');
                            assert(typeof statsPayload.lanRttMs === 'number', 'lanRttMs number present');
                            assert(cafSent.some(function (m) { return m.data && m.data.type === 'receiver_stats'; }), 'receiver_stats sent via CAF');

                            phoneLocalPc.close();
                            simXbox.close();
                            receiver.closeXboxSession('Done');
                            assert(document.getElementById('stream').srcObject === null, '#stream cleared on close');
                            assert(document.getElementById('audioStream').srcObject === null, '#audioStream cleared on close');
                            finish(true, {
                                channels: createdChannels.map(function (c) { return c.label; }),
                                envelopes: targets.length,
                                unreliableReports: xboxUnrelRx.length,
                                statsKeys: Object.keys(statsPayload)
                            });
                        });
                    });
                });
            });
        }).catch(function (err) {
            finish(false, { error: String(err && err.stack ? err.stack : err) });
        });
    } catch (err) {
        finish(false, { error: String(err && err.stack ? err.stack : err) });
    }
})();
</script>
</body>
</html>
""".replace("__ORACLE_JSON__", json.dumps(oracle))

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass

        def do_GET(self):
            if self.path == "/e2e.html":
                body = harness_html.encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
            elif self.path == "/receiver.js":
                body = RECEIVER_JS.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "application/javascript; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(body)
            else:
                self.send_response(404)
                self.send_header("Connection", "close")
                self.end_headers()

        def do_POST(self):
            if self.path == "/report":
                length = int(self.headers.get("Content-Length", "0"))
                raw = self.rfile.read(length)
                result_box["report"] = json.loads(raw.decode("utf-8"))
                self.send_response(200)
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(b"ok")
                result_event.set()
            else:
                self.send_response(404)
                self.send_header("Connection", "close")
                self.end_headers()

    class ReusableServer(http.server.ThreadingHTTPServer):
        allow_reuse_address = True

    with ReusableServer(("127.0.0.1", 0), Handler) as httpd:
        port = httpd.server_address[1]
        server_thread = threading.Thread(target=httpd.serve_forever, daemon=True)
        server_thread.start()

        with tempfile.TemporaryDirectory(prefix="oxc-chrome-profile-") as profile_dir:
            cmd = [chrome]
            if Path(chrome).name != "headless_shell":
                cmd.append("--headless=new")
            cmd.extend([
                "--no-sandbox",
                "--disable-gpu",
                "--disable-dev-shm-usage",
                "--disable-background-networking",
                "--autoplay-policy=no-user-gesture-required",
                f"--user-data-dir={profile_dir}",
                f"http://127.0.0.1:{port}/e2e.html",
            ])
            proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                got = result_event.wait(timeout=20.0)
            finally:
                proc.terminate()
                try:
                    proc.wait(timeout=5.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                httpd.shutdown()

            if not got:
                stderr = proc.stderr.read().decode("utf-8", errors="replace") if proc.stderr else ""
                raise AssertionError(
                    f"Headless Chromium E2E timed out without posting report.\nChrome: {chrome}\nSTDERR:\n{stderr[-1200:]}"
                )

    report = result_box.get("report", {})
    if not report.get("ok"):
        raise AssertionError(f"Headless Chromium E2E failed: {json.dumps(report, indent=2)}")
    print(f"  [ok] Headless Chromium real WebRTC E2E passed ({Path(chrome).name}): {report.get('details')}")
    return True


def main():
    print("-- cast-receiver-e2e")
    check_es2018_and_static_guards()
    oracle = build_and_run_cpp_oracle()
    node_ran = run_node_parity_check(oracle)
    chrome_ran = run_headless_chromium_e2e(oracle)
    if not node_ran and not chrome_ran:
        raise RuntimeError("Neither Node.js nor Chromium was available to verify receiver.js runtime parity")
    print("test_cast_receiver_e2e: all assertions passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
