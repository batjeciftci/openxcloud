/* OpenXCloud Google Cast Custom Web Receiver (strict ES2018, zero build step).
 * Handles split-signaling direct Xbox WebRTC, local message/control handshake,
 * byte-exact V2 & Legacy Xbox binary input framing, and dual-route (LAN UDP + Cast fallback) input.
 */
(function (root) {
    'use strict';

    var NAMESPACE = 'urn:x-cast:io.github.batjeciftci.openxcloud';
    var ACCESS_KEY = '4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E';
    var DEFAULT_STUN_SERVERS = [
        {
            urls: [
                'stun:stun.l.google.com:19302',
                'stun:stun1.l.google.com:19302',
                'stun:stun.cloudflare.com:3478'
            ]
        }
    ];

    // Exact Xbox WebRTC DataChannel order matching packages/webrtc/src/stream_session.cpp.
    var DATA_CHANNELS = [
        { label: 'unreliableinput', options: { protocol: '2.0', ordered: false, maxRetransmits: 0 }, binary: true },
        { label: 'reliableinput', options: { protocol: '2.0', ordered: true }, binary: true },
        { label: 'input', options: { protocol: '1.0', ordered: true }, binary: true },
        { label: 'chat', options: { protocol: 'chatV1', ordered: true }, binary: false },
        { label: 'control', options: { protocol: 'controlV1', ordered: true }, binary: false },
        { label: 'message', options: { protocol: 'messageV1', ordered: true }, binary: false }
    ];

    var ROUTE_B_PACKET_BYTES = 20;
    var INPUT_FLAG_KEEPALIVE = 0x01;
    var INPUT_FLAG_KEYFRAME = 0x02;
    var INPUT_VALID_FLAGS_MASK = INPUT_FLAG_KEEPALIVE | INPUT_FLAG_KEYFRAME;

    var DEADMAN_MS = 500;
    var KEEPALIVE_MS = 500;
    var RETRANSMIT_MS = 16;
    var PHYSICALITY_SETTLE_MS = 16;
    var METADATA_SETTLE_MS = 8;
    var UNACKED_REPEAT_LIMIT = 3;
    var ACK_STALL_REPEAT_LIMIT = 8;

    // Exact Xbox button bitmask matching packages/core/src/domain/input.hpp.
    var BUTTON = {
        GUIDE: 2,
        MENU: 4,
        VIEW: 8,
        A: 16,
        B: 32,
        X: 64,
        Y: 128,
        UP: 256,
        DOWN: 512,
        LEFT: 1024,
        RIGHT: 2048,
        LB: 4096,
        RB: 8192,
        LS: 16384,
        RS: 32768
    };

    // Exact V2 transition counter slot table matching xbox_input_codec.cpp:32-38 (slot 11 unused).
    var MODERN_TRANSITION_BUTTONS = [
        { mask: BUTTON.UP, slot: 0 },
        { mask: BUTTON.DOWN, slot: 1 },
        { mask: BUTTON.LEFT, slot: 2 },
        { mask: BUTTON.RIGHT, slot: 3 },
        { mask: BUTTON.MENU, slot: 4 },
        { mask: BUTTON.VIEW, slot: 5 },
        { mask: BUTTON.LS, slot: 6 },
        { mask: BUTTON.RS, slot: 7 },
        { mask: BUTTON.LB, slot: 8 },
        { mask: BUTTON.RB, slot: 9 },
        { mask: BUTTON.GUIDE, slot: 10 },
        { mask: BUTTON.A, slot: 12 },
        { mask: BUTTON.B, slot: 13 },
        { mask: BUTTON.X, slot: 14 },
        { mask: BUTTON.Y, slot: 15 }
    ];

    function uuid4() {
        var bytes = new Uint8Array(16);
        if (typeof crypto !== 'undefined' && typeof crypto.getRandomValues === 'function') {
            crypto.getRandomValues(bytes);
        } else {
            for (var i = 0; i < 16; i += 1) {
                bytes[i] = Math.floor(Math.random() * 256) & 0xff;
            }
        }
        bytes[6] = (bytes[6] & 0x0f) | 0x40;
        bytes[8] = (bytes[8] & 0x3f) | 0x80;
        var hex = [];
        for (var j = 0; j < 16; j += 1) {
            var h = bytes[j].toString(16);
            hex.push(h.length === 1 ? '0' + h : h);
        }
        return (
            hex.slice(0, 4).join('') + '-' +
            hex.slice(4, 6).join('') + '-' +
            hex.slice(6, 8).join('') + '-' +
            hex.slice(8, 10).join('') + '-' +
            hex.slice(10, 16).join('')
        );
    }

    function clampAxis(v) {
        var n = v | 0;
        if (n < -32767) return -32767;
        if (n > 32767) return 32767;
        return n;
    }

    function clampU16(v) {
        var n = Number(v) || 0;
        if (n < 0) return 0;
        if (n > 65535) return 65535;
        return n & 0xffff;
    }

    function neutralGamepad() {
        return { buttons: 0, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0 };
    }

    function gamepadEqual(a, b) {
        return (
            a.buttons === b.buttons &&
            a.lt === b.lt &&
            a.rt === b.rt &&
            a.lx === b.lx &&
            a.ly === b.ly &&
            a.rx === b.rx &&
            a.ry === b.ry
        );
    }

    function isNeutralGamepad(s) {
        return (
            s.buttons === 0 &&
            s.lt === 0 &&
            s.rt === 0 &&
            s.lx === 0 &&
            s.ly === 0 &&
            s.rx === 0 &&
            s.ry === 0
        );
    }

    function isNewerSeq(incomingSeq, lastSeq, hasLast) {
        if (!hasLast) return true;
        var diff = ((incomingSeq >>> 0) - (lastSeq >>> 0)) >>> 0;
        return diff !== 0 && diff < 0x80000000;
    }

    function gamepadPhysicality(state, stickThreshold) {
        var threshold = typeof stickThreshold === 'number' ? stickThreshold : 0.0;
        var p = 0;
        for (var i = 0; i < MODERN_TRANSITION_BUTTONS.length; i += 1) {
            var btn = MODERN_TRANSITION_BUTTONS[i];
            if ((state.buttons & btn.mask) !== 0) {
                p = (p | (1 << btn.slot)) >>> 0;
            }
        }
        if (state.lt) p = (p | (1 << 16)) >>> 0;
        if (state.rt) p = (p | (1 << 17)) >>> 0;
        if (Math.hypot(state.lx / 32767.0, state.ly / 32767.0) > threshold) {
            p = (p | (1 << 18) | (1 << 19)) >>> 0;
        }
        if (Math.hypot(state.rx / 32767.0, state.ry / 32767.0) > threshold) {
            p = (p | (1 << 20) | (1 << 21)) >>> 0;
        }
        return p >>> 0;
    }

    function ModernGamepadSlot() {
        this.attached = false;
        this.state = neutralGamepad();
        this.physicality = 0;
        this.transitionCounters = new Uint8Array(16);
    }

    ModernGamepadSlot.prototype.attach = function () {
        this.attached = true;
        this.state = neutralGamepad();
        this.physicality = 0;
        this.transitionCounters.fill(0);
    };

    ModernGamepadSlot.prototype.detach = function () {
        this.attached = false;
        this.state = neutralGamepad();
        this.physicality = 0;
        this.transitionCounters.fill(0);
    };

    ModernGamepadSlot.prototype.record = function (next) {
        if (!this.attached) return false;
        var normalized = {
            buttons: clampU16(next.buttons),
            lt: clampU16(next.lt),
            rt: clampU16(next.rt),
            lx: clampAxis(next.lx),
            ly: clampAxis(next.ly),
            rx: clampAxis(next.rx),
            ry: clampAxis(next.ry)
        };
        if (gamepadEqual(this.state, normalized)) return false;
        for (var i = 0; i < MODERN_TRANSITION_BUTTONS.length; i += 1) {
            var btn = MODERN_TRANSITION_BUTTONS[i];
            if ((this.state.buttons & btn.mask) !== (normalized.buttons & btn.mask)) {
                this.transitionCounters[btn.slot] = (this.transitionCounters[btn.slot] + 1) & 0xff;
            }
        }
        this.state = normalized;
        this.physicality = gamepadPhysicality(this.state, 0.0);
        return true;
    };

    ModernGamepadSlot.prototype.settlePhysicality = function () {
        if (!this.attached) return false;
        var settled = gamepadPhysicality(this.state, 0.1);
        if (settled === this.physicality) return false;
        this.physicality = settled;
        return true;
    };

    ModernGamepadSlot.prototype.needsPhysicalitySettle = function () {
        return this.attached && gamepadPhysicality(this.state, 0.1) !== this.physicality;
    };

    ModernGamepadSlot.prototype.snapshot = function (index) {
        var copy = new Uint8Array(16);
        copy.set(this.transitionCounters);
        return {
            index: index & 0xff,
            transitionCounters: copy,
            leftTrigger: this.state.lt,
            rightTrigger: this.state.rt,
            leftX: this.state.lx,
            leftY: this.state.ly,
            rightX: this.state.rx,
            rightY: this.state.ry,
            physicality: this.physicality >>> 0,
            virtualPhysicality: 0
        };
    };

    function encodeModernClientMetadata(version, inputToken, timestampMs) {
        if (version < 9 || version > 10) return new Uint8Array(0);
        var buf = new ArrayBuffer(15);
        var view = new DataView(buf);
        view.setUint16(0, 1 << 3, true); // clientMetadata (0x0008)
        view.setUint32(2, inputToken >>> 0, true);
        view.setFloat64(6, timestampMs, true);
        view.setUint8(14, 0); // maxTouchPoints
        return new Uint8Array(buf);
    }

    function encodeModernInputReport(version, inputToken, timestampMs, frame) {
        if (version < 9 || version > 10 || !frame || !frame.pads || frame.pads.length > 4) {
            return new Uint8Array(0);
        }
        var padCount = frame.pads.length;
        var totalBytes = 23 + padCount * 37 + (version >= 10 ? 1 : 0);
        var buf = new ArrayBuffer(totalBytes);
        var view = new DataView(buf);
        var out = new Uint8Array(buf);
        var off = 0;

        view.setUint16(off, 1 << 9, true); // unreliableInputReport (0x0200)
        off += 2;
        view.setUint32(off, inputToken >>> 0, true);
        off += 4;
        view.setFloat64(off, timestampMs, true);
        off += 8;
        view.setUint32(off, frame.frameId >>> 0, true);
        off += 4;
        view.setUint8(off, padCount);
        off += 1;

        for (var i = 0; i < padCount; i += 1) {
            var pad = frame.pads[i];
            view.setUint8(off, pad.index & 0xff);
            off += 1;
            for (var c = 0; c < 16; c += 1) {
                out[off + c] = pad.transitionCounters[c] & 0xff;
            }
            off += 16;
            view.setUint16(off, clampU16(pad.leftTrigger), true);
            off += 2;
            view.setUint16(off, clampU16(pad.rightTrigger), true);
            off += 2;
            view.setInt16(off, clampAxis(pad.leftX), true);
            off += 2;
            view.setInt16(off, clampAxis(pad.leftY), true);
            off += 2;
            view.setInt16(off, clampAxis(pad.rightX), true);
            off += 2;
            view.setInt16(off, clampAxis(pad.rightY), true);
            off += 2;
            view.setUint32(off, pad.physicality >>> 0, true);
            off += 4;
            view.setUint32(off, (pad.virtualPhysicality || 0) >>> 0, true);
            off += 4;
        }

        view.setUint8(off++, 0); // pointer frames
        view.setUint8(off++, 0); // keyboard reports
        view.setUint8(off++, 0); // mouse reports
        if (version >= 10) {
            view.setUint8(off++, 0); // lock-key state
        }
        view.setUint8(off++, 0); // sensors
        return out;
    }

    function parseModernInputAck(buffer) {
        if (!buffer) return null;
        var bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
        if (bytes.byteLength !== 6) return null;
        var view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        var flags = view.getUint16(0, true);
        if ((flags & (1 << 10)) === 0) return null;
        return { frameId: view.getUint32(2, true) };
    }

    function encodeLegacyClientMetadata(version, inputToken, timestampMs, maxTouchPoints) {
        if (version < 3 || version > 10) return new Uint8Array(0);
        var headerSize = (version >= 8 ? 2 : 1) + 4 + (version >= 7 ? 8 : 0);
        var buf = new ArrayBuffer(headerSize + 1);
        var view = new DataView(buf);
        var off = 0;
        if (version >= 8) {
            view.setUint16(off, 1 << 3, true);
            off += 2;
        } else {
            view.setUint8(off, 1 << 3);
            off += 1;
        }
        view.setUint32(off, inputToken >>> 0, true);
        off += 4;
        if (version >= 7) {
            view.setFloat64(off, timestampMs, true);
            off += 8;
        }
        view.setUint8(off, (maxTouchPoints || 0) & 0xff);
        return new Uint8Array(buf);
    }

    function encodeLegacyInputReport(version, inputToken, timestampMs, pads) {
        var list = pads || [];
        if (version < 1 || version > 10 || list.length > 4) return new Uint8Array(0);
        var headerSize = (version >= 8 ? 2 : 1) + 4 + (version >= 7 ? 8 : 0);
        var padSize = version >= 2 ? 23 : 15;
        var hasGamepads = list.length > 0;
        var flags = hasGamepads ? (1 << 1) : 0;
        var totalSize = headerSize + (hasGamepads ? 1 + list.length * padSize : 0);
        var buf = new ArrayBuffer(totalSize);
        var view = new DataView(buf);
        var off = 0;

        if (version >= 8) {
            view.setUint16(off, flags, true);
            off += 2;
        } else {
            view.setUint8(off, flags & 0xff);
            off += 1;
        }
        view.setUint32(off, inputToken >>> 0, true);
        off += 4;
        if (version >= 7) {
            view.setFloat64(off, timestampMs, true);
            off += 8;
        }
        if (!hasGamepads) return new Uint8Array(buf);

        view.setUint8(off, list.length);
        off += 1;
        for (var i = 0; i < list.length; i += 1) {
            var entry = list[i];
            var s = entry.state;
            view.setUint8(off, entry.index & 0xff);
            off += 1;
            view.setUint16(off, clampU16(s.buttons), true);
            off += 2;
            view.setInt16(off, clampAxis(s.lx), true);
            off += 2;
            view.setInt16(off, clampAxis(s.ly), true);
            off += 2;
            view.setInt16(off, clampAxis(s.rx), true);
            off += 2;
            view.setInt16(off, clampAxis(s.ry), true);
            off += 2;
            view.setUint16(off, clampU16(s.lt), true);
            off += 2;
            view.setUint16(off, clampU16(s.rt), true);
            off += 2;
            if (version >= 2) {
                var phys = typeof entry.physicality === 'number'
                    ? (entry.physicality >>> 0)
                    : gamepadPhysicality(s, 0.0);
                view.setUint32(off, phys, true);
                off += 4;
                view.setUint32(off, 0, true); // virtualPhysicality
                off += 4;
            }
        }
        return new Uint8Array(buf);
    }

    function parseInputRumble(buffer, version) {
        if (!buffer) return null;
        var bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
        var wideFlags = version >= 8;
        var flagBytes = wideFlags ? 2 : 1;
        if (bytes.byteLength < flagBytes) return null;
        var view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        var flags = wideFlags ? view.getUint16(0, true) : view.getUint8(0);
        if ((flags & 0x80) === 0) return null;
        var off = flagBytes;
        if ((flags & 0x10) !== 0) {
            // ServerMetadata precedes rumble when both flags appear in one frame.
            if (bytes.byteLength < off + 8) return null;
            off += 8;
        }
        if (bytes.byteLength < off + 11) return null;
        var rumbleType = bytes[off + 0];
        var gamepadIndex = bytes[off + 1];
        if (gamepadIndex >= 4) return null;
        return {
            rumbleType: rumbleType,
            gamepadIndex: gamepadIndex,
            leftMotor: Math.min(bytes[off + 2], 100),
            rightMotor: Math.min(bytes[off + 3], 100),
            leftTrigger: Math.min(bytes[off + 4], 100),
            rightTrigger: Math.min(bytes[off + 5], 100),
            durationMs: view.getUint16(off + 6, true),
            delayMs: view.getUint16(off + 8, true),
            repeat: bytes[off + 10]
        };
    }

    function decodeRouteBInputPacket(buffer) {
        if (!buffer) return null;
        var bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
        if (bytes.byteLength !== ROUTE_B_PACKET_BYTES) return null;
        var view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        var flags = bytes[18];
        var reserved = bytes[19];
        if ((flags & ~INPUT_VALID_FLAGS_MASK) !== 0 || reserved !== 0) return null;
        return {
            seq: view.getUint32(0, true),
            state: {
                buttons: view.getUint16(4, true),
                lt: view.getUint16(6, true),
                rt: view.getUint16(8, true),
                lx: clampAxis(view.getInt16(10, true)),
                ly: clampAxis(view.getInt16(12, true)),
                rx: clampAxis(view.getInt16(14, true)),
                ry: clampAxis(view.getInt16(16, true))
            },
            flags: flags
        };
    }

    function decodeRouteAInputJson(msg) {
        if (!msg || typeof msg !== 'object' || msg.type !== 'input') return null;
        if (typeof msg.seq !== 'number' || !isFinite(msg.seq) || msg.seq < 0 || msg.seq > 0xffffffff) {
            return null;
        }
        var flags = 0;
        if (msg.ka) flags |= INPUT_FLAG_KEEPALIVE;
        if (msg.kf) flags |= INPUT_FLAG_KEYFRAME;
        return {
            seq: msg.seq >>> 0,
            state: {
                buttons: clampU16(msg.b),
                lt: clampU16(msg.lt),
                rt: clampU16(msg.rt),
                lx: clampAxis(msg.lx),
                ly: clampAxis(msg.ly),
                rx: clampAxis(msg.rx),
                ry: clampAxis(msg.ry)
            },
            flags: flags
        };
    }

    function extractIceUfrag(sdp) {
        if (typeof sdp !== 'string') return '';
        var match = sdp.match(/^a=ice-ufrag:([^\r\n]+)/m);
        return match ? match[1] : '';
    }

    function selectPreferredH264Codecs(capabilities) {
        if (!capabilities || !Array.isArray(capabilities.codecs)) return [];
        var h264BaselineMain = [];
        var h264Other = [];
        var rtxCodecs = [];
        for (var i = 0; i < capabilities.codecs.length; i += 1) {
            var codec = capabilities.codecs[i];
            if (!codec || typeof codec.mimeType !== 'string') continue;
            var mime = codec.mimeType.toLowerCase();
            if (mime === 'video/h264') {
                var fmtp = typeof codec.sdpFmtpLine === 'string' ? codec.sdpFmtpLine.toLowerCase() : '';
                if (fmtp.indexOf('42e0') !== -1 || fmtp.indexOf('4d00') !== -1) {
                    h264BaselineMain.push(codec);
                } else {
                    h264Other.push(codec);
                }
            } else if (mime === 'video/rtx') {
                rtxCodecs.push(codec);
            }
        }
        var orderedH264 = h264BaselineMain.concat(h264Other);
        if (orderedH264.length === 0) return [];
        return orderedH264.concat(rtxCodecs);
    }

    function buildMessageEnvelope(target, contentObj) {
        return JSON.stringify({
            type: 'Message',
            id: uuid4(),
            cv: '',
            target: target,
            content: JSON.stringify(contentObj)
        });
    }

    function buildHandshakeAckEnvelopes(width, height, installId) {
        return [
            buildMessageEnvelope('/streaming/systemUi/configuration', {
                version: [0, 2, 0],
                systemUis: []
            }),
            buildMessageEnvelope('/streaming/properties/clientappinstallidchanged', {
                clientAppInstallId: installId
            }),
            buildMessageEnvelope('/streaming/characteristics/orientationchanged', {
                orientation: 0
            }),
            buildMessageEnvelope('/streaming/characteristics/touchinputenabledchanged', {
                touchInputEnabled: false
            }),
            buildMessageEnvelope('/streaming/characteristics/clientdevicecapabilities', {}),
            buildMessageEnvelope('/streaming/characteristics/dimensionschanged', {
                horizontal: width,
                vertical: height,
                preferredWidth: width,
                preferredHeight: height,
                safeAreaLeft: 0,
                safeAreaTop: 0,
                safeAreaRight: width,
                safeAreaBottom: height,
                supportsCustomResolution: true
            })
        ];
    }

    function createReceiver(deps) {
        var opts = deps || {};
        var doc = opts.document || (typeof document !== 'undefined' ? document : null);
        var win = opts.window || (typeof window !== 'undefined' ? window : null);
        var nowFn = opts.now || function () { return Date.now(); };
        var perfNowFn = opts.perfNow || function () {
            if (typeof performance !== 'undefined' && typeof performance.now === 'function') {
                return performance.now();
            }
            return nowFn();
        };
        var RTCPeerCtor = opts.RTCPeerConnection ||
            (win && win.RTCPeerConnection) ||
            (typeof RTCPeerConnection !== 'undefined' ? RTCPeerConnection : null);
        var RTCRtpReceiverObj = opts.RTCRtpReceiver ||
            (win && win.RTCRtpReceiver) ||
            (typeof RTCRtpReceiver !== 'undefined' ? RTCRtpReceiver : null);

        var videoEl = opts.videoEl || (doc ? doc.getElementById('stream') : null);
        var audioEl = opts.audioEl || (doc ? doc.getElementById('audioStream') : null);
        var overlayEl = opts.overlayEl || (doc ? doc.getElementById('overlay') : null);
        var statusEl = opts.statusEl || (doc ? doc.getElementById('status') : null);
        var statsIntervalMs = typeof opts.statsIntervalMs === 'number' && opts.statsIntervalMs > 0
            ? opts.statsIntervalMs
            : 5000;

        var castContext = null;
        var activeSenderId = null;
        var installId = uuid4();

        // Active Xbox peer and session state.
        var xboxPc = null;
        var xboxChannels = {};
        var sessionNonce = '';
        var sessionConfig = {
            homeMode: false,
            width: 1920,
            height: 1080,
            maxFps: 60,
            resolutionAlias: ''
        };
        var inputMode = { modern: true, version: 9, reliableVersion: 9 };
        var handshakeDone = false;
        var controlBootstrapSent = false;
        var mediaFlowing = false;
        var gamepadRegistered = false;
        var metadataSent = false;
        var metadataSentAt = 0;

        // Input state machine (shared across Route B LAN UDP and Route A Cast fallback).
        var inputToken = 1;
        var frameId = 1;
        var modernSlot = new ModernGamepadSlot();
        var currentState = neutralGamepad();
        var lastSeq = 0;
        var hasLastSeq = false;
        var activeInputRoute = 'none';
        var lastInputReceivedAt = 0;
        var deadmanNeutralized = false;
        var legacyInputDirty = false;
        var lastInputChangedAt = 0;
        var lastReportSentAt = 0;
        var pendingUnacked = false;
        var pendingFrame = null;
        var pendingRepeats = 0;
        var hasSeenAck = false;
        var tickTimer = null;
        var statsTimer = null;
        var prevStats = {
            decodeTime: 0,
            framesDecoded: 0,
            vJbDelay: 0,
            vJbCount: 0,
            aJbDelay: 0,
            aJbCount: 0
        };

        // Local P2P Route B input peer and receiver-scoped timers.
        var localInputPc = null;
        var localInputDc = null;
        var localInputGatherTimer = null;
        var localInputFallbackTimer = null;

        // Ice gathering timer for Xbox offer.
        var offerGatherTimer = null;
        var offerHardTimer = null;
        var offerSent = false;
        var localCandidates = [];

        function setStatus(text, showOverlay) {
            if (statusEl) statusEl.textContent = text;
            if (overlayEl) {
                if (showOverlay) {
                    overlayEl.classList.remove('hidden');
                    overlayEl.style.display = '';
                } else {
                    overlayEl.classList.add('hidden');
                    overlayEl.style.display = 'none';
                }
            }
        }

        function sendToPhone(payloadObj, targetSenderId) {
            var destSenderId = targetSenderId || activeSenderId;
            if (typeof opts.sendCustomMessage === 'function') {
                opts.sendCustomMessage(destSenderId, payloadObj);
                return;
            }
            if (!castContext) return;
            var jsonStr = JSON.stringify(payloadObj);
            try {
                if (destSenderId) {
                    castContext.sendCustomMessage(NAMESPACE, destSenderId, jsonStr);
                } else if (typeof castContext.getSenders === 'function') {
                    var senders = castContext.getSenders();
                    for (var i = 0; i < senders.length; i += 1) {
                        var sid = senders[i] && senders[i].id ? senders[i].id : senders[i];
                        if (sid) castContext.sendCustomMessage(NAMESPACE, sid, jsonStr);
                    }
                }
            } catch (e) {
                // Ignore disconnected sender race during teardown.
            }
        }

        function sendControlJson(obj) {
            var dc = xboxChannels.control;
            if (!dc || dc.readyState !== 'open') return false;
            try {
                dc.send(JSON.stringify(obj));
                return true;
            } catch (e) {
                return false;
            }
        }

        function sendMessageJson(strOrObj) {
            var dc = xboxChannels.message;
            if (!dc || dc.readyState !== 'open') return false;
            try {
                dc.send(typeof strOrObj === 'string' ? strOrObj : JSON.stringify(strOrObj));
                return true;
            } catch (e) {
                return false;
            }
        }

        function requestKeyframe() {
            sendControlJson({ message: 'videoKeyframeRequested', ifrRequested: true });
        }

        function inputChannelsReady() {
            if (inputMode.modern) {
                return (
                    xboxChannels.reliableinput && xboxChannels.reliableinput.readyState === 'open' &&
                    xboxChannels.unreliableinput && xboxChannels.unreliableinput.readyState === 'open'
                );
            }
            return xboxChannels.input && xboxChannels.input.readyState === 'open';
        }

        function maybeSendClientMetadata() {
            if (metadataSent) return;
            var ts = perfNowFn();
            if (inputMode.modern) {
                var rel = xboxChannels.reliableinput;
                if (!rel || rel.readyState !== 'open') return;
                var pkt = encodeModernClientMetadata(inputMode.reliableVersion || inputMode.version || 9, inputToken++, ts);
                if (pkt.byteLength > 0) {
                    try {
                        rel.send(pkt);
                        metadataSent = true;
                        metadataSentAt = nowFn();
                    } catch (e) {
                        // Retry on next tick.
                    }
                }
            } else {
                // Legacy clientMetadata is gated on handshakeDone (matching input_transport.cpp).
                if (!handshakeDone) return;
                var leg = xboxChannels.input;
                if (!leg || leg.readyState !== 'open') return;
                if (inputMode.version >= 3) {
                    var legMeta = encodeLegacyClientMetadata(inputMode.version, inputToken++, ts, 0);
                    if (legMeta.byteLength > 0) {
                        try {
                            leg.send(legMeta);
                            metadataSent = true;
                            metadataSentAt = nowFn();
                        } catch (e) {
                            // Retry on next tick.
                        }
                    }
                } else {
                    metadataSent = true;
                    metadataSentAt = nowFn();
                }
            }
        }

        function maybeRunControlBootstrap() {
            if (controlBootstrapSent) return;
            if (!handshakeDone) return;
            if (!xboxChannels.control || xboxChannels.control.readyState !== 'open') return;
            if (!inputChannelsReady()) return;

            controlBootstrapSent = true;
            if (!sessionConfig.homeMode && sessionConfig.resolutionAlias) {
                sendControlJson({
                    message: 'userRequestedResolutionUpdate',
                    resolutionAlias: sessionConfig.resolutionAlias
                });
            }
            sendControlJson({
                message: 'authorizationRequest',
                accessKey: ACCESS_KEY
            });
            if (sessionConfig.homeMode) {
                var size = { width: sessionConfig.width, height: sessionConfig.height };
                sendControlJson({
                    message: 'VideoPreference',
                    type: 'VideoPreference',
                    resolution: size,
                    dimensions: size,
                    maxFPS: sessionConfig.maxFps > 0 ? sessionConfig.maxFps : 60
                });
                sendControlJson({
                    message: 'userRequestedResolutionUpdate',
                    resolutionAlias: String(sessionConfig.height)
                });
            }
            maybeSendClientMetadata();
        }

        function ensureGamepadRegistered() {
            if (gamepadRegistered) return true;
            if (!handshakeDone || !mediaFlowing) return false;
            if (!xboxChannels.control || xboxChannels.control.readyState !== 'open') return false;
            if (sendControlJson({ message: 'gamepadChanged', gamepadIndex: 0, wasAdded: true })) {
                gamepadRegistered = true;
                modernSlot.attach();
                return true;
            }
            return false;
        }

        function sendModernFrame(frame, isRetransmit) {
            var dc = xboxChannels.unreliableinput;
            if (!dc || dc.readyState !== 'open') return false;
            var ts = perfNowFn();
            var bytes = encodeModernInputReport(inputMode.version || 9, inputToken++, ts, frame);
            if (bytes.byteLength === 0) return false;
            try {
                dc.send(bytes);
                lastReportSentAt = nowFn();
                if (!isRetransmit) {
                    pendingFrame = frame;
                    pendingUnacked = true;
                    pendingRepeats = 0;
                }
                return true;
            } catch (e) {
                return false;
            }
        }

        function sendLegacyState(state) {
            var dc = xboxChannels.input;
            if (!dc || dc.readyState !== 'open') return false;
            var ts = perfNowFn();
            var bytes = encodeLegacyInputReport(inputMode.version || 8, inputToken++, ts, [
                { index: 0, state: state }
            ]);
            if (bytes.byteLength === 0) return false;
            try {
                dc.send(bytes);
                lastReportSentAt = nowFn();
                legacyInputDirty = false;
                return true;
            } catch (e) {
                return false;
            }
        }

        function pushGamepadToXbox(state, forceSend) {
            maybeSendClientMetadata();
            if (!ensureGamepadRegistered()) return false;
            var now = nowFn();
            if (inputMode.modern) {
                if (!metadataSent || (now - metadataSentAt) < METADATA_SETTLE_MS) return false;
                var changed = modernSlot.record(state);
                if (!changed && !forceSend) return false;
                var frame = {
                    frameId: frameId++,
                    pads: [modernSlot.snapshot(0)]
                };
                return sendModernFrame(frame, false);
            }
            return sendLegacyState(state);
        }

        function applyIncomingInput(seq, state, flags, routeName) {
            if (!isNewerSeq(seq, lastSeq, hasLastSeq)) {
                return false;
            }
            lastSeq = seq >>> 0;
            hasLastSeq = true;
            lastInputReceivedAt = nowFn();
            deadmanNeutralized = false;

            if (activeInputRoute !== routeName) {
                activeInputRoute = routeName;
                sendToPhone({
                    type: 'input_route_active',
                    sessionNonce: sessionNonce,
                    route: routeName
                });
            }

            if ((flags & INPUT_FLAG_KEYFRAME) !== 0) {
                requestKeyframe();
            }

            var changed = !gamepadEqual(currentState, state);
            currentState = {
                buttons: state.buttons,
                lt: state.lt,
                rt: state.rt,
                lx: state.lx,
                ly: state.ly,
                rx: state.rx,
                ry: state.ry
            };
            if (changed) {
                lastInputChangedAt = nowFn();
                legacyInputDirty = true;
                pushGamepadToXbox(currentState, false);
            }
            return true;
        }

        function runInputTick() {
            if (!xboxPc) return;
            var now = nowFn();

            // 500 ms deadman neutralization if phone drops while sticks/buttons are held.
            if (lastInputReceivedAt > 0 && !deadmanNeutralized && (now - lastInputReceivedAt) >= DEADMAN_MS) {
                deadmanNeutralized = true;
                if (!isNeutralGamepad(currentState)) {
                    currentState = neutralGamepad();
                    lastInputChangedAt = now;
                    legacyInputDirty = true;
                    pushGamepadToXbox(currentState, true);
                }
            }

            maybeSendClientMetadata();
            if (!ensureGamepadRegistered()) return;

            if (inputMode.modern) {
                if (!metadataSent || (now - metadataSentAt) < METADATA_SETTLE_MS) return;

                // Flush inputs received before mediaFlowing or during the 8 ms metadata settle window.
                if (!gamepadEqual(modernSlot.state, currentState)) {
                    pushGamepadToXbox(currentState, false);
                    return;
                }

                // Idle physicality settle after 16 ms.
                if (modernSlot.needsPhysicalitySettle() && (now - lastInputChangedAt) >= PHYSICALITY_SETTLE_MS) {
                    if (modernSlot.settlePhysicality()) {
                        var settledFrame = {
                            frameId: frameId++,
                            pads: [modernSlot.snapshot(0)]
                        };
                        sendModernFrame(settledFrame, false);
                        return;
                    }
                }

                // Bounded unacked retransmit every 16 ms.
                var limit = hasSeenAck ? ACK_STALL_REPEAT_LIMIT : UNACKED_REPEAT_LIMIT;
                if (pendingUnacked && pendingFrame && pendingRepeats < limit &&
                    (now - lastReportSentAt) >= RETRANSMIT_MS) {
                    pendingRepeats += 1;
                    sendModernFrame(pendingFrame, true);
                    return;
                }

                // 2 Hz keepalive so Remote Play does not hit KickForNoClientConnection.
                if (lastReportSentAt === 0 || (now - lastReportSentAt) >= KEEPALIVE_MS) {
                    var keepFrame = {
                        frameId: frameId++,
                        pads: [modernSlot.snapshot(0)]
                    };
                    sendModernFrame(keepFrame, false);
                }
            } else {
                if (legacyInputDirty || lastReportSentAt === 0 || (now - lastReportSentAt) >= KEEPALIVE_MS) {
                    sendLegacyState(currentState);
                }
            }
        }

        function handleXboxMessage(rawData) {
            var msg = null;
            try {
                msg = JSON.parse(rawData);
            } catch (e) {
                return;
            }
            if (!msg || typeof msg !== 'object') return;
            var type = msg.type || '';
            var target = msg.target || '';

            if (type === 'HandshakeAck') {
                var envelopes = buildHandshakeAckEnvelopes(
                    sessionConfig.width,
                    sessionConfig.height,
                    installId
                );
                for (var i = 0; i < envelopes.length; i += 1) {
                    sendMessageJson(envelopes[i]);
                }
                handshakeDone = true;
                maybeSendClientMetadata();
                maybeRunControlBootstrap();
                requestKeyframe();
                return;
            }

            if (type === 'TransactionStart' && target.indexOf('ShowMessageDialog') !== -1) {
                sendMessageJson({
                    type: 'TransactionComplete',
                    content: '{"Result":0}',
                    id: msg.id || '',
                    cv: ''
                });
                return;
            }

            if (type === 'TransactionStart' && target.indexOf('serverInitiatedDisconnect') !== -1) {
                sendMessageJson({
                    type: 'TransactionComplete',
                    content: '""',
                    id: msg.id || '',
                    cv: ''
                });
                var detail = null;
                try {
                    detail = typeof msg.content === 'string' ? JSON.parse(msg.content) : msg.content;
                } catch (e2) {
                    detail = null;
                }
                var reason = detail && typeof detail.reason === 'string' ? detail.reason : 'Disconnected';
                if (reason.indexOf('WarningFor') === 0) {
                    var secs = detail && typeof detail.secondsUntilKick === 'number'
                        ? detail.secondsUntilKick
                        : 120;
                    sendToPhone({
                        type: 'xbox_idle_warning',
                        sessionNonce: sessionNonce,
                        seconds: secs
                    });
                } else {
                    sendToPhone({
                        type: 'xbox_disconnected',
                        sessionNonce: sessionNonce,
                        reason: reason
                    });
                    closeXboxSession('Disconnected: ' + reason);
                }
            }
        }

        function handleIncomingRumbleBuffer(data, ver) {
            var rumble = parseInputRumble(data, ver);
            if (!rumble) return;
            sendToPhone({
                type: 'xbox_rumble',
                sessionNonce: sessionNonce,
                gamepadIndex: rumble.gamepadIndex,
                leftMotor: rumble.leftMotor,
                rightMotor: rumble.rightMotor,
                leftTrigger: rumble.leftTrigger,
                rightTrigger: rumble.rightTrigger,
                durationMs: rumble.durationMs,
                delayMs: rumble.delayMs,
                repeat: rumble.repeat
            });
        }

        function flushOfferToPhone(expectedPc, expectedNonce) {
            if (offerSent || !xboxPc || xboxPc !== expectedPc || !xboxPc.localDescription) return;
            offerSent = true;
            if (offerGatherTimer) {
                clearTimeout(offerGatherTimer);
                offerGatherTimer = null;
            }
            if (offerHardTimer) {
                clearTimeout(offerHardTimer);
                offerHardTimer = null;
            }
            var sdp = xboxPc.localDescription.sdp || '';
            sendToPhone({
                type: 'xbox_sdp_offer',
                sessionNonce: expectedNonce,
                sdp: sdp,
                iceUfrag: extractIceUfrag(sdp),
                candidates: localCandidates.slice()
            });
            localCandidates = [];
        }

        function closeLocalInputPeer() {
            if (localInputGatherTimer) {
                clearTimeout(localInputGatherTimer);
                localInputGatherTimer = null;
            }
            if (localInputFallbackTimer) {
                clearTimeout(localInputFallbackTimer);
                localInputFallbackTimer = null;
            }
            if (localInputDc) {
                localInputDc.onmessage = null;
                localInputDc.onopen = null;
                localInputDc.onclose = null;
                try { localInputDc.close(); } catch (e) {}
                localInputDc = null;
            }
            if (localInputPc) {
                localInputPc.ondatachannel = null;
                localInputPc.onicecandidate = null;
                localInputPc.onconnectionstatechange = null;
                try { localInputPc.close(); } catch (e) {}
                localInputPc = null;
            }
        }

        function round1(val) {
            return Math.round(val * 10) / 10;
        }

        function extractRttMs(report) {
            if (!report || typeof report.forEach !== 'function') return -1;
            var selectedId = '';
            var fallbackRtt = -1;
            var selectedRtt = -1;
            report.forEach(function (stat) {
                if (!stat) return;
                if (stat.type === 'transport' && stat.selectedCandidatePairId) {
                    selectedId = stat.selectedCandidatePairId;
                }
            });
            report.forEach(function (stat) {
                if (!stat || stat.type !== 'candidate-pair') return;
                if (typeof stat.currentRoundTripTime !== 'number' || !isFinite(stat.currentRoundTripTime)) {
                    return;
                }
                var ms = round1(stat.currentRoundTripTime * 1000);
                if (selectedId && stat.id === selectedId) {
                    selectedRtt = ms;
                } else if (stat.nominated === true && stat.state === 'succeeded') {
                    if (selectedRtt < 0) selectedRtt = ms;
                } else if (stat.state === 'succeeded') {
                    if (fallbackRtt < 0) fallbackRtt = ms;
                }
            });
            return selectedRtt >= 0 ? selectedRtt : fallbackRtt;
        }

        function sampleStats() {
            var pc = xboxPc;
            var lpc = localInputPc;
            var nonce = sessionNonce;
            if (!pc || typeof pc.getStats !== 'function') {
                return Promise.resolve(null);
            }
            var xboxPromise = pc.getStats().catch(function () { return null; });
            var lanPromise = (lpc && typeof lpc.getStats === 'function')
                ? lpc.getStats().catch(function () { return null; })
                : Promise.resolve(null);

            return Promise.all([xboxPromise, lanPromise]).then(function (reports) {
                if (xboxPc !== pc || sessionNonce !== nonce) return null;
                var xboxReport = reports[0];
                var lanReport = reports[1];
                if (!xboxReport || typeof xboxReport.forEach !== 'function') return null;

                var decoder = 'unknown';
                var fps = 0;
                var width = 0;
                var height = 0;
                var decodeMs = -1;
                var videoJbMs = -1;
                var audioJbMs = -1;

                xboxReport.forEach(function (stat) {
                    if (!stat || stat.type !== 'inbound-rtp') return;
                    var kind = stat.kind || stat.mediaType || '';
                    if (kind === 'video') {
                        if (typeof stat.decoderImplementation === 'string' && stat.decoderImplementation.length > 0) {
                            decoder = stat.decoderImplementation;
                        }
                        if (typeof stat.framesPerSecond === 'number' && isFinite(stat.framesPerSecond)) {
                            fps = round1(stat.framesPerSecond);
                        }
                        if (typeof stat.frameWidth === 'number' && stat.frameWidth > 0) {
                            width = Math.round(stat.frameWidth);
                        }
                        if (typeof stat.frameHeight === 'number' && stat.frameHeight > 0) {
                            height = Math.round(stat.frameHeight);
                        }
                        if (typeof stat.totalDecodeTime === 'number' && typeof stat.framesDecoded === 'number') {
                            var dFrames = stat.framesDecoded - prevStats.framesDecoded;
                            var dDecode = stat.totalDecodeTime - prevStats.decodeTime;
                            if (dFrames > 0 && dDecode >= 0) {
                                decodeMs = round1((dDecode / dFrames) * 1000);
                            } else if (stat.framesDecoded > 0 && stat.totalDecodeTime >= 0) {
                                decodeMs = round1((stat.totalDecodeTime / stat.framesDecoded) * 1000);
                            }
                            prevStats.decodeTime = stat.totalDecodeTime;
                            prevStats.framesDecoded = stat.framesDecoded;
                        }
                        if (typeof stat.jitterBufferDelay === 'number' &&
                            typeof stat.jitterBufferEmittedCount === 'number') {
                            var dVCount = stat.jitterBufferEmittedCount - prevStats.vJbCount;
                            var dVDelay = stat.jitterBufferDelay - prevStats.vJbDelay;
                            if (dVCount > 0 && dVDelay >= 0) {
                                videoJbMs = round1((dVDelay / dVCount) * 1000);
                            } else if (stat.jitterBufferEmittedCount > 0 && stat.jitterBufferDelay >= 0) {
                                videoJbMs = round1((stat.jitterBufferDelay / stat.jitterBufferEmittedCount) * 1000);
                            }
                            prevStats.vJbDelay = stat.jitterBufferDelay;
                            prevStats.vJbCount = stat.jitterBufferEmittedCount;
                        }
                    } else if (kind === 'audio') {
                        if (typeof stat.jitterBufferDelay === 'number' &&
                            typeof stat.jitterBufferEmittedCount === 'number') {
                            var dACount = stat.jitterBufferEmittedCount - prevStats.aJbCount;
                            var dADelay = stat.jitterBufferDelay - prevStats.aJbDelay;
                            if (dACount > 0 && dADelay >= 0) {
                                audioJbMs = round1((dADelay / dACount) * 1000);
                            } else if (stat.jitterBufferEmittedCount > 0 && stat.jitterBufferDelay >= 0) {
                                audioJbMs = round1((stat.jitterBufferDelay / stat.jitterBufferEmittedCount) * 1000);
                            }
                            prevStats.aJbDelay = stat.jitterBufferDelay;
                            prevStats.aJbCount = stat.jitterBufferEmittedCount;
                        }
                    }
                });

                var payload = {
                    type: 'receiver_stats',
                    sessionNonce: nonce,
                    decoder: decoder,
                    fps: fps,
                    width: width,
                    height: height,
                    decodeMs: decodeMs,
                    videoJbMs: videoJbMs,
                    audioJbMs: audioJbMs,
                    xboxRttMs: extractRttMs(xboxReport),
                    lanRttMs: extractRttMs(lanReport)
                };
                sendToPhone(payload);
                return payload;
            });
        }

        function buildTrackMediaStream(track, fallbackStreams) {
            if (track && typeof MediaStream !== 'undefined') {
                try {
                    return new MediaStream([track]);
                } catch (e) {
                    // Fallback below for synthetic non-MediaStreamTrack unit test objects.
                }
            }
            if (fallbackStreams && fallbackStreams[0]) {
                return fallbackStreams[0];
            }
            return null;
        }

        function closeXboxSession(statusText) {
            if (offerGatherTimer) {
                clearTimeout(offerGatherTimer);
                offerGatherTimer = null;
            }
            if (offerHardTimer) {
                clearTimeout(offerHardTimer);
                offerHardTimer = null;
            }
            if (tickTimer) {
                clearInterval(tickTimer);
                tickTimer = null;
            }
            if (statsTimer) {
                clearInterval(statsTimer);
                statsTimer = null;
            }
            prevStats = {
                decodeTime: 0,
                framesDecoded: 0,
                vJbDelay: 0,
                vJbCount: 0,
                aJbDelay: 0,
                aJbCount: 0
            };
            var labels = Object.keys(xboxChannels);
            for (var i = 0; i < labels.length; i += 1) {
                var ch = xboxChannels[labels[i]];
                if (ch) {
                    ch.onopen = null;
                    ch.onmessage = null;
                    ch.onclose = null;
                    try { ch.close(); } catch (e) {}
                }
            }
            xboxChannels = {};
            if (xboxPc) {
                xboxPc.ontrack = null;
                xboxPc.onicecandidate = null;
                xboxPc.onconnectionstatechange = null;
                try { xboxPc.close(); } catch (e) {}
                xboxPc = null;
            }
            closeLocalInputPeer();
            if (videoEl) {
                try { videoEl.srcObject = null; } catch (e) {}
            }
            if (audioEl) {
                try { audioEl.srcObject = null; } catch (e) {}
            }
            sessionNonce = '';
            handshakeDone = false;
            controlBootstrapSent = false;
            mediaFlowing = false;
            gamepadRegistered = false;
            metadataSent = false;
            metadataSentAt = 0;
            pendingUnacked = false;
            pendingFrame = null;
            pendingRepeats = 0;
            hasSeenAck = false;
            modernSlot.detach();
            currentState = neutralGamepad();
            lastSeq = 0;
            hasLastSeq = false;
            lastInputReceivedAt = 0;
            deadmanNeutralized = false;
            legacyInputDirty = false;
            activeInputRoute = 'none';
            offerSent = false;
            localCandidates = [];
            setStatus(statusText || 'Waiting for OpenXCloud...', true);
        }

        function handleXboxSessionInit(msg) {
            if (!RTCPeerCtor) {
                sendToPhone({
                    type: 'xbox_error',
                    sessionNonce: msg.sessionNonce || '',
                    error: 'RTCPeerConnection unavailable'
                });
                return;
            }
            closeXboxSession('Connecting to Xbox stream...');

            sessionNonce = typeof msg.sessionNonce === 'string' ? msg.sessionNonce : '';
            sessionConfig = {
                homeMode: Boolean(msg.homeMode),
                width: typeof msg.width === 'number' && msg.width > 0 ? msg.width : 1920,
                height: typeof msg.height === 'number' && msg.height > 0 ? msg.height : 1080,
                maxFps: typeof msg.maxFps === 'number' && msg.maxFps > 0 ? msg.maxFps : 60,
                resolutionAlias: typeof msg.resolutionAlias === 'string' ? msg.resolutionAlias : ''
            };
            inputMode = { modern: true, version: 9, reliableVersion: 9 };
            inputToken = 1;
            frameId = 1;

            var iceServers = Array.isArray(msg.iceServers) && msg.iceServers.length > 0
                ? msg.iceServers
                : DEFAULT_STUN_SERVERS;

            var pc = new RTCPeerCtor({ iceServers: iceServers });
            var nonce = sessionNonce;
            xboxPc = pc;

            // mid 0: audio sendrecv (Opus 48 kHz stereo), mid 1: video recvonly (H.264 + RTX).
            if (typeof pc.addTransceiver === 'function') {
                pc.addTransceiver('audio', { direction: 'sendrecv' });
                var videoTx = pc.addTransceiver('video', { direction: 'recvonly' });
                if (videoTx && typeof videoTx.setCodecPreferences === 'function' &&
                    RTCRtpReceiverObj && typeof RTCRtpReceiverObj.getCapabilities === 'function') {
                    try {
                        var caps = RTCRtpReceiverObj.getCapabilities('video');
                        var preferred = selectPreferredH264Codecs(caps);
                        if (preferred.length > 0) {
                            videoTx.setCodecPreferences(preferred);
                        }
                    } catch (e) {
                        // Continue with browser default codecs if preference call is unsupported.
                    }
                }
            }

            // Create all 6 Xbox DataChannels in exact SCTP stream-ID order before createOffer().
            for (var i = 0; i < DATA_CHANNELS.length; i += 1) {
                var spec = DATA_CHANNELS[i];
                var dc = pc.createDataChannel(spec.label, spec.options);
                if (spec.binary) {
                    dc.binaryType = 'arraybuffer';
                }
                xboxChannels[spec.label] = dc;
            }

            xboxChannels.message.onopen = function () {
                if (xboxPc !== pc) return;
                sendMessageJson({
                    type: 'Handshake',
                    version: 'messageV1',
                    id: uuid4(),
                    cv: '0'
                });
            };
            xboxChannels.message.onmessage = function (ev) {
                if (xboxPc !== pc) return;
                if (typeof ev.data === 'string') {
                    handleXboxMessage(ev.data);
                }
            };

            xboxChannels.control.onopen = function () {
                if (xboxPc !== pc) return;
                maybeRunControlBootstrap();
            };

            xboxChannels.reliableinput.onopen = function () {
                if (xboxPc !== pc) return;
                maybeSendClientMetadata();
                maybeRunControlBootstrap();
            };
            xboxChannels.reliableinput.onmessage = function (ev) {
                if (xboxPc !== pc) return;
                if (ev.data instanceof ArrayBuffer) {
                    handleIncomingRumbleBuffer(ev.data, inputMode.reliableVersion || 9);
                }
            };

            xboxChannels.unreliableinput.onopen = function () {
                if (xboxPc !== pc) return;
                maybeRunControlBootstrap();
            };
            xboxChannels.unreliableinput.onmessage = function (ev) {
                if (xboxPc !== pc) return;
                if (ev.data instanceof ArrayBuffer) {
                    var ack = parseModernInputAck(ev.data);
                    if (ack) {
                        hasSeenAck = true;
                        // Only clear pendingUnacked when ack.frameId >= pendingFrame.frameId (wrap-safe).
                        if (pendingFrame && !isNewerSeq(pendingFrame.frameId, ack.frameId, true)) {
                            pendingUnacked = false;
                        }
                    }
                }
            };

            xboxChannels.input.onopen = function () {
                if (xboxPc !== pc) return;
                maybeSendClientMetadata();
                maybeRunControlBootstrap();
            };
            xboxChannels.input.onmessage = function (ev) {
                if (xboxPc !== pc) return;
                if (ev.data instanceof ArrayBuffer) {
                    handleIncomingRumbleBuffer(ev.data, inputMode.version || 8);
                }
            };

            pc.ontrack = function (ev) {
                if (xboxPc !== pc) return;
                var rx = ev.receiver;
                var kind = ev.track && ev.track.kind ? ev.track.kind : '';
                if (rx && (kind === 'video' || kind === 'audio')) {
                    if ('jitterBufferTarget' in rx) rx.jitterBufferTarget = 0;
                    if ('playoutDelayHint' in rx) rx.playoutDelayHint = 0;
                }
                if (kind === 'video' && ev.track) {
                    if (videoEl) {
                        videoEl.muted = true;
                        var videoStream = buildTrackMediaStream(ev.track, ev.streams);
                        if (videoStream) videoEl.srcObject = videoStream;
                        if (typeof videoEl.play === 'function') {
                            var videoPlay = videoEl.play();
                            if (videoPlay && typeof videoPlay.catch === 'function') {
                                videoPlay.catch(function () {});
                            }
                        }
                    } else {
                        // DOM-less unit test fallback: wait for RTP track unmute instead of hiding overlay prematurely.
                        ev.track.onunmute = function () {
                            if (xboxPc === pc) markMediaFlowing();
                        };
                    }
                } else if (kind === 'audio' && ev.track) {
                    if (audioEl) {
                        var audioStream = buildTrackMediaStream(ev.track, ev.streams);
                        if (audioStream) audioEl.srcObject = audioStream;
                        if (typeof audioEl.play === 'function') {
                            var audioPlay = audioEl.play();
                            if (audioPlay && typeof audioPlay.catch === 'function') {
                                audioPlay.catch(function () {});
                            }
                        }
                    } else if (videoEl && !videoEl.srcObject && ev.streams && ev.streams[0]) {
                        videoEl.srcObject = ev.streams[0];
                    }
                }
            };

            pc.onicecandidate = function (ev) {
                if (xboxPc !== pc) return;
                if (!ev.candidate) {
                    flushOfferToPhone(pc, nonce);
                    return;
                }
                var candObj = {
                    candidate: ev.candidate.candidate,
                    sdpMid: ev.candidate.sdpMid,
                    sdpMLineIndex: ev.candidate.sdpMLineIndex
                };
                if (!offerSent) {
                    localCandidates.push(candObj);
                    if (!offerGatherTimer) {
                        offerGatherTimer = setTimeout(function () {
                            flushOfferToPhone(pc, nonce);
                        }, 600);
                    }
                } else {
                    sendToPhone({
                        type: 'xbox_ice_local',
                        sessionNonce: nonce,
                        candidates: [candObj]
                    });
                }
            };

            pc.onconnectionstatechange = function () {
                if (xboxPc !== pc) return;
                var st = pc.connectionState;
                if (st === 'failed' || st === 'closed') {
                    sendToPhone({
                        type: 'xbox_disconnected',
                        sessionNonce: nonce,
                        reason: 'WebRTC ' + st
                    });
                    closeXboxSession('Stream ended');
                }
            };

            tickTimer = setInterval(runInputTick, 16);
            statsTimer = setInterval(function () { sampleStats(); }, statsIntervalMs);

            pc.createOffer().then(function (offer) {
                if (xboxPc !== pc) return;
                return pc.setLocalDescription(offer);
            }).then(function () {
                if (xboxPc !== pc) return;
                if (pc.iceGatheringState === 'complete') {
                    flushOfferToPhone(pc, nonce);
                } else {
                    offerHardTimer = setTimeout(function () {
                        flushOfferToPhone(pc, nonce);
                    }, 3000);
                }
            }).catch(function (err) {
                if (xboxPc !== pc) return;
                sendToPhone({
                    type: 'xbox_error',
                    sessionNonce: nonce,
                    error: err && err.message ? err.message : 'Offer creation failed'
                });
                closeXboxSession('Failed to start stream');
            });
        }

        function markMediaFlowing() {
            if (!xboxPc || mediaFlowing) return;
            mediaFlowing = true;
            setStatus('Streaming', false);
            ensureGamepadRegistered();
            sendToPhone({
                type: 'media_flowing',
                sessionNonce: sessionNonce,
                width: videoEl && videoEl.videoWidth ? videoEl.videoWidth : sessionConfig.width,
                height: videoEl && videoEl.videoHeight ? videoEl.videoHeight : sessionConfig.height
            });
        }

        function handleXboxSdpAnswer(msg) {
            var pc = xboxPc;
            var nonce = sessionNonce;
            if (!pc) return;
            if (nonce && msg.sessionNonce && msg.sessionNonce !== nonce) return;
            if (msg.inputMode && typeof msg.inputMode === 'object') {
                inputMode = {
                    modern: Boolean(msg.inputMode.modern),
                    version: typeof msg.inputMode.version === 'number' ? msg.inputMode.version : 9,
                    reliableVersion: typeof msg.inputMode.reliableVersion === 'number'
                        ? msg.inputMode.reliableVersion
                        : 9
                };
            }
            pc.setRemoteDescription({ type: 'answer', sdp: msg.sdp }).then(function () {
                if (xboxPc !== pc || !Array.isArray(msg.remoteCandidates)) return;
                for (var i = 0; i < msg.remoteCandidates.length; i += 1) {
                    var c = msg.remoteCandidates[i];
                    if (c && c.candidate) {
                        pc.addIceCandidate(c).catch(function () {});
                    }
                }
            }).catch(function (err) {
                if (xboxPc !== pc) return;
                sendToPhone({
                    type: 'xbox_error',
                    sessionNonce: nonce,
                    error: err && err.message ? err.message : 'Answer rejected'
                });
            });
        }

        function handleXboxIceRemote(msg) {
            var pc = xboxPc;
            if (!pc || !Array.isArray(msg.candidates)) return;
            if (sessionNonce && msg.sessionNonce && msg.sessionNonce !== sessionNonce) return;
            for (var i = 0; i < msg.candidates.length; i += 1) {
                var c = msg.candidates[i];
                if (c && c.candidate) {
                    pc.addIceCandidate(c).catch(function () {});
                }
            }
        }

        function handleLocalInputOffer(msg) {
            if (!RTCPeerCtor || !xboxPc || typeof msg.sdp !== 'string') return;
            if (sessionNonce && msg.sessionNonce && msg.sessionNonce !== sessionNonce) return;
            closeLocalInputPeer();
            // LAN host-only P2P peer (zero STUN latency) for 1-3 ms 20-byte binary gamepad packets.
            var lpc = new RTCPeerCtor({ iceServers: [] });
            var lnonce = sessionNonce;
            localInputPc = lpc;
            var answerSent = false;
            var localAnsCandidates = [];

            function sendLocalAnswer() {
                if (answerSent || localInputPc !== lpc || !lpc.localDescription) return;
                answerSent = true;
                if (localInputGatherTimer) {
                    clearTimeout(localInputGatherTimer);
                    localInputGatherTimer = null;
                }
                if (localInputFallbackTimer) {
                    clearTimeout(localInputFallbackTimer);
                    localInputFallbackTimer = null;
                }
                sendToPhone({
                    type: 'local_input_answer',
                    sessionNonce: lnonce,
                    sdp: lpc.localDescription.sdp || '',
                    candidates: localAnsCandidates.slice()
                });
                localAnsCandidates = [];
            }

            lpc.ondatachannel = function (ev) {
                if (localInputPc !== lpc) return;
                var dc = ev.channel;
                if (!dc || dc.label !== 'oxc-input') return;
                localInputDc = dc;
                dc.binaryType = 'arraybuffer';
                dc.onmessage = function (mev) {
                    if (localInputPc !== lpc || localInputDc !== dc) return;
                    if (!(mev.data instanceof ArrayBuffer)) return;
                    var pkt = decodeRouteBInputPacket(mev.data);
                    if (pkt) {
                        applyIncomingInput(pkt.seq, pkt.state, pkt.flags, 'local_udp');
                    }
                };
            };

            lpc.onicecandidate = function (ev) {
                if (localInputPc !== lpc) return;
                if (!ev.candidate) {
                    sendLocalAnswer();
                    return;
                }
                var candObj = {
                    candidate: ev.candidate.candidate,
                    sdpMid: ev.candidate.sdpMid,
                    sdpMLineIndex: ev.candidate.sdpMLineIndex
                };
                if (!answerSent) {
                    localAnsCandidates.push(candObj);
                    if (!localInputGatherTimer) {
                        localInputGatherTimer = setTimeout(sendLocalAnswer, 200);
                    }
                } else {
                    sendToPhone({
                        type: 'local_input_ice',
                        sessionNonce: lnonce,
                        candidates: [candObj]
                    });
                }
            };

            lpc.setRemoteDescription({ type: 'offer', sdp: msg.sdp }).then(function () {
                if (localInputPc !== lpc) return;
                if (Array.isArray(msg.candidates)) {
                    for (var i = 0; i < msg.candidates.length; i += 1) {
                        var c = msg.candidates[i];
                        if (c && c.candidate) {
                            lpc.addIceCandidate(c).catch(function () {});
                        }
                    }
                }
                return lpc.createAnswer();
            }).then(function (answer) {
                if (localInputPc !== lpc || !answer) return;
                return lpc.setLocalDescription(answer);
            }).then(function () {
                if (localInputPc !== lpc) return;
                if (lpc.iceGatheringState === 'complete') {
                    sendLocalAnswer();
                } else {
                    localInputFallbackTimer = setTimeout(sendLocalAnswer, 500);
                }
            }).catch(function () {
                if (localInputPc !== lpc) return;
                closeLocalInputPeer();
            });
        }

        function handleLocalInputIce(msg) {
            var lpc = localInputPc;
            if (!lpc || !Array.isArray(msg.candidates)) return;
            if (sessionNonce && msg.sessionNonce && msg.sessionNonce !== sessionNonce) return;
            for (var i = 0; i < msg.candidates.length; i += 1) {
                var c = msg.candidates[i];
                if (c && c.candidate) {
                    lpc.addIceCandidate(c).catch(function () {});
                }
            }
        }

        function handleCustomMessage(senderId, rawData) {
            var msg = null;
            if (typeof rawData === 'string') {
                try {
                    msg = JSON.parse(rawData);
                } catch (e) {
                    return;
                }
            } else if (rawData && typeof rawData === 'object') {
                msg = rawData;
            }
            if (!msg || typeof msg !== 'object') return;

            if (msg.type === 'xbox_session_init') {
                if (senderId) activeSenderId = senderId;
                handleXboxSessionInit(msg);
                return;
            }

            // Ignore session-mutating messages from bystander senders while another sender owns the session.
            if (xboxPc && activeSenderId && senderId && senderId !== activeSenderId) {
                return;
            }
            if (!activeSenderId && senderId) {
                activeSenderId = senderId;
            }

            switch (msg.type) {
                case 'xbox_sdp_answer':
                    handleXboxSdpAnswer(msg);
                    break;
                case 'xbox_ice_remote':
                    handleXboxIceRemote(msg);
                    break;
                case 'xbox_session_stop':
                    closeXboxSession('Waiting for OpenXCloud...');
                    break;
                case 'local_input_offer':
                    handleLocalInputOffer(msg);
                    break;
                case 'local_input_ice':
                    handleLocalInputIce(msg);
                    break;
                case 'input': {
                    var pkt = decodeRouteAInputJson(msg);
                    if (pkt) {
                        applyIncomingInput(pkt.seq, pkt.state, pkt.flags, 'cast_fallback');
                    }
                    break;
                }
                case 'keyframe_request':
                    requestKeyframe();
                    break;
                default:
                    break;
            }
        }

        function queryDisplayCapabilities() {
            var canDisplay1080p = true;
            var isTouchDisplay = false;
            if (castContext && typeof castContext.canDisplayType === 'function') {
                try {
                    var ok1080 = castContext.canDisplayType('video/mp4', 'avc1.64002a', 1920, 1080, 30);
                    if (typeof ok1080 === 'boolean') {
                        canDisplay1080p = ok1080;
                    }
                } catch (e) {
                    // Preserve default true when CAF canDisplayType is unavailable.
                }
            }
            if (castContext && typeof castContext.getDeviceCapabilities === 'function') {
                try {
                    var devCaps = castContext.getDeviceCapabilities();
                    if (devCaps && typeof devCaps === 'object') {
                        var touchKeys = [
                            'touch_input_supported',
                            'is_touch_enabled',
                            'TOUCH_INPUT_SUPPORTED',
                            'IS_TOUCH_ENABLED'
                        ];
                        var capEnum = win && win.cast && win.cast.framework &&
                            win.cast.framework.system && win.cast.framework.system.DeviceCapabilities;
                        if (capEnum && typeof capEnum.TOUCH_INPUT_SUPPORTED === 'string') {
                            touchKeys.push(capEnum.TOUCH_INPUT_SUPPORTED);
                        }
                        if (capEnum && typeof capEnum.IS_TOUCH_ENABLED === 'string') {
                            touchKeys.push(capEnum.IS_TOUCH_ENABLED);
                        }
                        for (var i = 0; i < touchKeys.length; i += 1) {
                            if (devCaps[touchKeys[i]] === true) {
                                isTouchDisplay = true;
                                break;
                            }
                        }
                    }
                } catch (e) {
                    // Preserve default false when device capabilities cannot be queried.
                }
            }
            return {
                canDisplay1080p: canDisplay1080p,
                isTouchDisplay: isTouchDisplay
            };
        }

        function sendReceiverReady(senderId) {
            if (!xboxPc && !activeSenderId && senderId) {
                activeSenderId = senderId;
            }
            var caps = queryDisplayCapabilities();
            sendToPhone({
                type: 'receiver_ready',
                proto: 1,
                screenW: win && typeof win.innerWidth === 'number' ? win.innerWidth : 1920,
                screenH: win && typeof win.innerHeight === 'number' ? win.innerHeight : 1080,
                canDisplay1080p: caps.canDisplay1080p,
                isTouchDisplay: caps.isTouchDisplay
            }, senderId || undefined);
        }

        if (videoEl && typeof videoEl.addEventListener === 'function') {
            videoEl.addEventListener('playing', function () {
                if (xboxPc) markMediaFlowing();
            });
            videoEl.addEventListener('loadeddata', function () {
                if (xboxPc && videoEl.videoWidth > 0) {
                    markMediaFlowing();
                }
            });
        }

        function start() {
            if (win && win.cast && win.cast.framework && win.cast.framework.CastReceiverContext) {
                try {
                    castContext = win.cast.framework.CastReceiverContext.getInstance();
                    var sysEvents = win.cast.framework.system && win.cast.framework.system.EventType;
                    if (sysEvents && typeof castContext.addEventListener === 'function') {
                        if (sysEvents.SENDER_CONNECTED) {
                            castContext.addEventListener(sysEvents.SENDER_CONNECTED, function (ev) {
                                sendReceiverReady(ev && ev.senderId ? ev.senderId : null);
                            });
                        }
                        if (sysEvents.SENDER_DISCONNECTED) {
                            castContext.addEventListener(sysEvents.SENDER_DISCONNECTED, function (ev) {
                                var discId = ev && ev.senderId ? ev.senderId : null;
                                var activeLeft = Boolean(discId && activeSenderId && discId === activeSenderId);
                                var noSenders = typeof castContext.getSenders === 'function' &&
                                    castContext.getSenders().length === 0;
                                if (activeLeft || noSenders) {
                                    activeSenderId = null;
                                    closeXboxSession('Waiting for OpenXCloud...');
                                }
                            });
                        }
                    }
                    var msgType = win.cast.framework.system && win.cast.framework.system.MessageType;
                    var customNamespaces = {};
                    customNamespaces[NAMESPACE] = (msgType && msgType.STRING) ? msgType.STRING : 'STRING';
                    // CAF v3 creates custom message buses during start() using customNamespaces;
                    // calling addCustomMessageListener() first creates a JSON bus and causes start()
                    // to throw "Invalid messageType for the namespace" before sending ready.
                    castContext.start({
                        disableIdleTimeout: true,
                        maxInactivity: 3600,
                        customNamespaces: customNamespaces
                    });
                    castContext.addCustomMessageListener(NAMESPACE, function (event) {
                        handleCustomMessage(event.senderId, event.data);
                    });
                } catch (err) {
                    if (typeof console !== 'undefined' && typeof console.error === 'function') {
                        console.error('Cast receiver start failed:', err);
                    }
                    setStatus(
                        'Cast receiver error: ' + (err && err.message ? err.message : String(err)),
                        true
                    );
                    return;
                }
            }
            setStatus('Waiting for OpenXCloud...', true);
        }

        return {
            start: start,
            handleCustomMessage: handleCustomMessage,
            sendReceiverReady: sendReceiverReady,
            applyIncomingInput: applyIncomingInput,
            runInputTick: runInputTick,
            sampleStats: sampleStats,
            markMediaFlowing: markMediaFlowing,
            closeXboxSession: closeXboxSession,
            getState: function () {
                return {
                    activeSenderId: activeSenderId,
                    sessionNonce: sessionNonce,
                    handshakeDone: handshakeDone,
                    controlBootstrapSent: controlBootstrapSent,
                    mediaFlowing: mediaFlowing,
                    gamepadRegistered: gamepadRegistered,
                    activeInputRoute: activeInputRoute,
                    lastSeq: lastSeq,
                    hasLastSeq: hasLastSeq,
                    deadmanNeutralized: deadmanNeutralized,
                    pendingUnacked: pendingUnacked,
                    pendingFrameId: pendingFrame ? pendingFrame.frameId : 0,
                    currentState: currentState,
                    xboxPc: xboxPc,
                    xboxChannels: xboxChannels,
                    localInputPc: localInputPc
                };
            }
        };
    }

    var exported = {
        NAMESPACE: NAMESPACE,
        DATA_CHANNELS: DATA_CHANNELS,
        BUTTON: BUTTON,
        ROUTE_B_PACKET_BYTES: ROUTE_B_PACKET_BYTES,
        INPUT_FLAG_KEEPALIVE: INPUT_FLAG_KEEPALIVE,
        INPUT_FLAG_KEYFRAME: INPUT_FLAG_KEYFRAME,
        DEADMAN_MS: DEADMAN_MS,
        uuid4: uuid4,
        isNewerSeq: isNewerSeq,
        gamepadPhysicality: gamepadPhysicality,
        ModernGamepadSlot: ModernGamepadSlot,
        encodeModernClientMetadata: encodeModernClientMetadata,
        encodeModernInputReport: encodeModernInputReport,
        parseModernInputAck: parseModernInputAck,
        encodeLegacyClientMetadata: encodeLegacyClientMetadata,
        encodeLegacyInputReport: encodeLegacyInputReport,
        parseInputRumble: parseInputRumble,
        decodeRouteBInputPacket: decodeRouteBInputPacket,
        decodeRouteAInputJson: decodeRouteAInputJson,
        selectPreferredH264Codecs: selectPreferredH264Codecs,
        buildHandshakeAckEnvelopes: buildHandshakeAckEnvelopes,
        createReceiver: createReceiver,
        activeInstance: null
    };

    if (typeof module !== 'undefined' && module.exports) {
        module.exports = exported;
    }
    if (root && typeof root === 'object') {
        root.OpenXCloudCastReceiver = exported;
    }

    if (typeof window !== 'undefined' && typeof document !== 'undefined' && !window.__OXC_CAST_NO_AUTOSTART__) {
        var boot = function () {
            if (!exported.activeInstance) {
                exported.activeInstance = createReceiver();
                exported.activeInstance.start();
            }
        };
        if (document.readyState === 'loading') {
            document.addEventListener('DOMContentLoaded', boot);
        } else {
            boot();
        }
    }
})(typeof window !== 'undefined' ? window : (typeof self !== 'undefined' ? self : this));
