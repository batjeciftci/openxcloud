// Tizen 5.5+ TV platform bridge: webapis/productinfo version, remote key registration and
// special Tizen key forwarding. Debug diagnostics are installed only by the native host.
(function () {
    'use strict';

    window.Module = window.Module || {};
    var initialCanvas = (typeof document !== 'undefined' && document.getElementById)
        ? document.getElementById('canvas')
        : null;
    if (initialCanvas && !window.Module.canvas) {
        window.Module.canvas = initialCanvas;
    }

    var fatalVisible = false;
    var fatalHardAbort = false;
    var fatalCloseBound = false;

    var diagNameKeys = '(?:gamertag|console_name|consolename|real_name|realname|display_name|displayname)';
    var diagSingleKeys = '(?:access_token|refresh_token|id_token|user_token|usertoken|xsts_token|xbl_token|token|authorization|cookie|secret|password|passwd|otc|user_code|usercode|device_code|devicecode|auth_code|code|email|xuid|account_id|accountid|account|serial_number|serialnumber|serial|device_id|deviceid|session_id|sessionid|duid)';

    function sanitizeDiagText(raw, maxLen) {
        var limit = (typeof maxLen === 'number' && maxLen > 0) ? maxLen : 240;
        var s = String(raw || '');
        s = s.replace(/[\x00-\x1f\x7f]+/g, ' ').replace(/\s+/g, ' ').trim();
        s = s.replace(/((?:https?|wss?):\/\/)[^\s"'<>)\]}?/#]+@/gi, '$1[redacted]@');
        s = s.replace(/((?:https?|wss?):\/\/[^\s"'<>)\]}?]+)\?[^\s"'<>)\]}]+/gi, '$1?[redacted]');
        s = s.replace(/\?[A-Za-z0-9_.-]+=[^\s"'<>)\]}]+/g, '?[redacted]');
        s = s.replace(/\b(authorization\s*[:=]\s*)XBL3\.0\s+x=[^\s"',&)\]}]+/gi, '$1XBL3.0 [redacted]');
        s = s.replace(/\bXBL3\.0\s+x=[^\s"',&)\]}]+/gi, 'XBL3.0 [redacted]');
        s = s.replace(/\b(Bearer|Basic)\s+[^\s"',;&)\]}]+/gi, '$1 [redacted]');
        s = s.replace(new RegExp('\\b(' + diagNameKeys + '\\s*[:=]\\s*)(?:"[^"]*"|\'[^\']*\')', 'gi'), '$1"[redacted]"');
        s = s.replace(new RegExp('\\b(' + diagNameKeys + '\\s*[:=]\\s*)([^,;|&)\\]}]+)', 'gi'), function (m, pfx, val) {
            var trimmed = String(val || '').trim();
            if (!trimmed || trimmed === '[redacted]') return m;
            return pfx + '[redacted]';
        });
        s = s.replace(new RegExp('\\b(' + diagSingleKeys + '\\s*[:=]\\s*)(?:"[^"]*"|\'[^\']*\')', 'gi'), '$1"[redacted]"');
        s = s.replace(new RegExp('\\b(' + diagSingleKeys + '\\s*[:=]\\s*)(?:(?:Bearer|Basic|XBL3\\.0)\\s+)?([^\\s,"\';&)\\]}]+)', 'gi'), function (m, pfx, val) {
            var trimmed = String(val || '').trim();
            if (!trimmed || trimmed === '[redacted]') return m;
            if (trimmed.indexOf('XBL3.0') === 0) return m;
            return pfx + '[redacted]';
        });
        s = s.replace(/\beyJ[A-Za-z0-9._=-]{8,}/g, '[redacted-jwt]');
        s = s.replace(/[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}(?!\.[A-Za-z0-9@]|[A-Za-z0-9@])/g, '[redacted-email]');
        s = s.replace(/\b(?:[0-9A-Fa-f]{2}[:\-]){5}[0-9A-Fa-f]{2}\b/g, '[redacted-mac]');
        s = s.replace(/(^|[^0-9A-Za-z.])((?:\d{1,3}\.){3}\d{1,3})(?![0-9A-Za-z]|\.[0-9A-Za-z.])/g, function (m, pfx, ip) {
            var parts = ip.split('.');
            for (var i = 0; i < 4; i++) {
                var n = parseInt(parts[i], 10);
                if (isNaN(n) || n > 255) return m;
            }
            return pfx + '[redacted-ip]';
        });
        s = s.replace(/\b(?:[0-9A-Fa-f]{1,4}:){7}[0-9A-Fa-f]{1,4}(?:%[A-Za-z0-9_-]+)?\b|(?:[0-9A-Fa-f]{1,4}:){1,6}:[0-9A-Fa-f:.]{0,20}(?:%[A-Za-z0-9_-]+)?|::[0-9A-Fa-f]{1,4}(?::[0-9A-Fa-f]{1,4}){0,5}(?:%[A-Za-z0-9_-]+)?|::ffff:(?:\d{1,3}\.){3}\d{1,3}/g, '[redacted-ip]');
        s = s.replace(/[A-Za-z0-9._~+/=-]{32,}/g, function (tok) {
            if (/^[A-Za-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+$/.test(tok)) return tok;
            return '[redacted-token]';
        });
        if (s.length > limit) {
            s = (limit >= 3) ? (s.slice(0, limit - 3).replace(/\s+$/, '') + '...') : s.slice(0, limit);
        }
        return s;
    }

    function getDiagAppVersion() {
        try {
            if (window.XC_APP_VERSION) return sanitizeDiagText(window.XC_APP_VERSION, 32);
            if (window.tizen && window.tizen.application &&
                typeof window.tizen.application.getCurrentApplication === 'function') {
                var info = window.tizen.application.getCurrentApplication().appInfo;
                if (info && info.version) return sanitizeDiagText(info.version, 32);
            }
        } catch (e) {}
        return 'unknown';
    }

    function getWebGlAlphaStatus() {
        try {
            var gl = window.Module && window.Module.ctx;
            if (!gl) {
                var c = document.getElementById('canvas');
                if (c && typeof c.getContext === 'function') {
                    gl = c.getContext('webgl2') || c.getContext('webgl') || c.getContext('experimental-webgl');
                }
            }
            if (gl && typeof gl.getContextAttributes === 'function') {
                var attrs = gl.getContextAttributes();
                if (attrs && typeof attrs.alpha === 'boolean') return String(attrs.alpha);
            }
        } catch (e) {}
        return 'unknown';
    }

    function extractTopStackLines(stackText) {
        if (!stackText) return [];
        var lines = String(stackText).split(/\r?\n/);
        var out = [];
        for (var i = 0; i < lines.length && out.length < 3; i++) {
            var clean = sanitizeDiagText(lines[i], 140);
            if (clean && clean !== 'Error') out.push(clean);
        }
        return out;
    }

    function isBenignError(message, name) {
        var combined = String(name || '') + ' ' + String(message || '');
        if (/ResizeObserver loop/i.test(combined)) return true;
        if (name === 'AbortError' || name === 'NotAllowedError') return true;
        return false;
    }

    function isBootSplashHidden() {
        if (window.__xcBootSplashHidden === true) return true;
        if (typeof document === 'undefined' || !document.getElementById) return true;
        var el = document.getElementById('xc-boot');
        if (!el) return true;
        if (el.classList && typeof el.classList.contains === 'function' && el.classList.contains('is-hidden')) {
            return true;
        }
        if (el.style && el.style.display === 'none') return true;
        return false;
    }

    function isFatalWasmError(name, message) {
        var n = String(name || '');
        var combined = n + ' ' + String(message || '');
        if (/^(?:WebAssembly\.)?(?:RuntimeError|CompileError|LinkError)$/i.test(n)) return true;
        if (/WebAssembly\.(?:RuntimeError|CompileError|LinkError)|out of memory|\bOOM\b|cannot enlarge memory|memory access out of bounds|table index is out of bounds/i.test(combined)) {
            return true;
        }
        return false;
    }

    function shouldShowFatalOverlay(source, name, message) {
        if (source === 'Module.onAbort') return true;
        if (isFatalWasmError(name, message)) return true;
        // Before first paint, any non-benign error/rejection likely left a black screen.
        if (!isBootSplashHidden()) return true;
        return false;
    }

    function bindFatalCloseButton() {
        if (fatalCloseBound) return;
        if (typeof document === 'undefined' || !document.getElementById) return;
        var btn = document.getElementById('xc-fatal-close');
        if (!btn || typeof btn.addEventListener !== 'function') return;
        fatalCloseBound = true;
        btn.addEventListener('click', function () {
            dismissFatalDiagnostic();
        }, false);
    }

    function dismissFatalDiagnostic() {
        if (!fatalVisible || fatalHardAbort) return false;
        fatalVisible = false;
        try {
            var overlay = document.getElementById('xc-fatal');
            if (overlay) overlay.style.display = 'none';
            var canvas = document.getElementById('canvas');
            if (canvas && typeof canvas.focus === 'function') canvas.focus();
        } catch (e) {}
        return true;
    }

    function showFatalDiagnostic(source, message, stackText) {
        if (fatalHardAbort) return;
        var isAbort = (source === 'Module.onAbort');
        if (fatalVisible && !isAbort) return;
        fatalVisible = true;
        if (isAbort) fatalHardAbort = true;
        try {
            if (typeof window.__xcHideBootSplash === 'function') window.__xcHideBootSplash();
        } catch (e) {}
        try {
            var overlay = document.getElementById('xc-fatal');
            var body = document.getElementById('xc-fatal-body');
            if (!overlay || !body) return;
            bindFatalCloseButton();
            var ua = (typeof navigator !== 'undefined' && navigator.userAgent)
                ? sanitizeDiagText(navigator.userAgent, 120)
                : 'unknown';
            var rows = [
                'App: ' + getDiagAppVersion(),
                'Tizen/UA: ' + ua,
                'WebGL alpha: ' + getWebGlAlphaStatus(),
                'Source: ' + sanitizeDiagText(source || 'runtime', 32),
                'Error: ' + (sanitizeDiagText(message || 'Unexpected error', 180) || 'Unexpected error')
            ];
            var stackLines = extractTopStackLines(stackText);
            for (var i = 0; i < stackLines.length; i++) {
                rows.push('  ' + stackLines[i]);
            }
            body.textContent = rows.join('\n');
            var btn = document.getElementById('xc-fatal-close');
            if (btn) {
                btn.style.display = fatalHardAbort ? 'none' : 'inline-block';
            }
            overlay.style.display = 'flex';
            if (btn && !fatalHardAbort && typeof btn.focus === 'function') {
                btn.focus();
            }
        } catch (e) {}
    }

    var prevOnAbort = (typeof window.Module.onAbort === 'function') ? window.Module.onAbort : null;
    window.Module.onAbort = function (what) {
        showFatalDiagnostic('Module.onAbort', what || 'WASM abort', '');
        if (prevOnAbort) return prevOnAbort(what);
    };

    if (typeof window.addEventListener === 'function') {
        window.addEventListener('keydown', function (ev) {
            if (!fatalVisible || fatalHardAbort || !ev) return;
            var code = ev.keyCode || ev.which || 0;
            var key = ev.key || '';
            if (code === 10009 || code === 27 || code === 13 || key === 'Escape' || key === 'Enter') {
                if (ev.preventDefault) ev.preventDefault();
                if (ev.stopPropagation) ev.stopPropagation();
                dismissFatalDiagnostic();
            }
        }, true);
        window.addEventListener('error', function (ev) {
            if (!ev) return;
            var errObj = ev.error;
            var name = errObj && errObj.name ? String(errObj.name) : '';
            var msg = (errObj && errObj.message) ? String(errObj.message) : String(ev.message || '');
            if (isBenignError(msg, name)) return;
            if (!shouldShowFatalOverlay('window.onerror', name, msg)) return;
            var stack = (errObj && errObj.stack) ? String(errObj.stack)
                : (ev.filename ? (String(ev.filename) + ':' + (ev.lineno || 0) + ':' + (ev.colno || 0)) : '');
            showFatalDiagnostic('window.onerror', msg || 'Script error', stack);
        }, false);
        window.addEventListener('unhandledrejection', function (ev) {
            if (!ev) return;
            var reason = ev.reason;
            var name = (reason && reason.name) ? String(reason.name) : '';
            var msg = (reason && reason.message) ? String(reason.message) : String(reason || '');
            if (isBenignError(msg, name)) return;
            if (!shouldShowFatalOverlay('unhandledrejection', name, msg)) return;
            var stack = (reason && reason.stack) ? String(reason.stack) : '';
            showFatalDiagnostic('unhandledrejection', msg || 'Unhandled promise rejection', stack);
        }, false);
    }

    var search = (typeof location !== 'undefined' && location.search) ? location.search : '';
    var explicitDebug = /(?:^|[?&])xc_debug=1(?:&|$)/.test(search);
    try {
        Object.defineProperty(window, '__xcDebugRequested', {
            value: explicitDebug,
            writable: false,
            configurable: false
        });
    } catch (e) {
        window.__xcDebugRequested = explicitDebug;
    }
    window.xcLinkHint = (typeof window.XC_LINK_HINT === 'number') ? window.XC_LINK_HINT : 0;

    window.xcOpenUrl = function (url) {
        if (typeof url !== 'string' || url.indexOf('https://') !== 0 || url.length <= 8) return false;
        try {
            if (window.tizen && window.tizen.application &&
                typeof window.tizen.application.launchAppControl === 'function' &&
                typeof window.tizen.ApplicationControl === 'function') {
                var appControl = new window.tizen.ApplicationControl(
                    'http://tizen.org/appcontrol/operation/view', url);
                window.tizen.application.launchAppControl(appControl, null,
                    function () {}, function () {});
                return true;
            }
        } catch (launchError) {
        }
        if (typeof window.open !== 'function') return false;
        try {
            var opened = window.open(url, '_blank');
            return !!opened;
        } catch (e) {
            return false;
        }
    };

    var videoAspectMode = 0;

    function applyVideoAspect(video) {
        if (!video) return;
        video.style.objectFit = (videoAspectMode === 1) ? 'fill' : 'contain';
    }

    window.xcSetVideoAspect = function (mode) {
        videoAspectMode = (mode === 1) ? 1 : 0;
        applyVideoAspect(document.getElementById('xc-video'));
    };

    window.xcSetVideoRect = function (x, y, w, h, aspectMode) {
        if (typeof aspectMode === 'number') {
            videoAspectMode = (aspectMode === 1) ? 1 : 0;
        }
        var video = document.getElementById('xc-video');
        if (!video) return;
        video.style.left = (x * 100 / 1920) + '%';
        video.style.top = (y * 100 / 1080) + '%';
        video.style.width = (w * 100 / 1920) + '%';
        video.style.height = (h * 100 / 1080) + '%';
        applyVideoAspect(video);
    };

    window.xcSetGamepadExclusive = function (enabled) {
        window.__xcGamepadExclusive = !!enabled;
        try {
            document.body.classList.toggle('gamepad-exclusive', !!enabled);
        } catch (e) {
        }
    };

    var keysRegistered = false;
    // Optional Tizen TV keys only: mandatory navigation/Return/Exit keys are always delivered
    // and reject registerKeyBatch on TV firmware.
    var tizenOptionalKeys = [
        'ColorF0Red', 'ColorF1Green', 'ColorF2Yellow', 'ColorF3Blue',
        'MediaPlayPause', 'MediaPlay', 'MediaPause', 'MediaStop', 'Info'
    ];

    window.xcRegisterTizenKeys = function () {
        if (keysRegistered) return;
        keysRegistered = true;
        try {
            if (!(window.tizen && window.tizen.tvinputdevice)) return;
            var device = window.tizen.tvinputdevice;
            if (typeof device.registerKeyBatch === 'function') {
                try {
                    device.registerKeyBatch(tizenOptionalKeys);
                    return;
                } catch (batchError) {
                    // Fall back to per-key registration if the batch call is rejected.
                }
            }
            if (typeof device.registerKey === 'function') {
                for (var i = 0; i < tizenOptionalKeys.length; i++) {
                    try {
                        device.registerKey(tizenOptionalKeys[i]);
                    } catch (keyError) {
                    }
                }
            }
        } catch (e) {
        }
    };

    function looksLikeVersion(value) {
        return /(?:^|[^0-9])(\d+)\.(\d+)/.test(String(value || ''));
    }

    window.xcGetTizenVersion = function () {
        try {
            if (window.XC_TIZEN_VERSION && looksLikeVersion(window.XC_TIZEN_VERSION)) {
                return String(window.XC_TIZEN_VERSION);
            }
            // Do not call webapis.productinfo.getVersion(): it returns the plugin version (e.g. "3.0"), not Tizen OS.
            if (window.tizen && tizen.systeminfo && typeof tizen.systeminfo.getCapability === 'function') {
                var capability = tizen.systeminfo.getCapability('http://tizen.org/feature/platform.version');
                if (looksLikeVersion(capability)) return String(capability);
            }
        } catch (e) {
        }
        return '5.5';
    };

    var screenAwake = false;

    function requestScreenAwake() {
        if (screenAwake) return;
        try {
            if (window.tizen && window.tizen.power &&
                typeof window.tizen.power.request === 'function') {
                window.tizen.power.request('SCREEN', 'SCREEN_NORMAL');
                screenAwake = true;
            }
        } catch (e) {
        }
    }

    function releaseScreenAwake() {
        if (!screenAwake) return;
        screenAwake = false;
        try {
            if (window.tizen && window.tizen.power &&
                typeof window.tizen.power.release === 'function') {
                window.tizen.power.release('SCREEN');
            }
        } catch (e) {
        }
    }

    function isDocumentHidden() {
        return typeof document !== 'undefined' &&
            (document.hidden === true || document.visibilityState === 'hidden');
    }

    window.xcExit = function () {
        releaseScreenAwake();
        try {
            if (window.tizen && tizen.application && tizen.application.getCurrentApplication) {
                tizen.application.getCurrentApplication().exit();
                return;
            }
        } catch (e) {
        }
        try {
            window.close();
        } catch (e) {
        }
    };

    var bootChimeCtx = null;
    var bootChimeSrc = null;

    window.__xcStopBootChime = function () {
        if (bootChimeSrc) {
            try { bootChimeSrc.onended = null; } catch (e) {}
            try { bootChimeSrc.stop(); } catch (e) {}
            try { bootChimeSrc.disconnect(); } catch (e) {}
            bootChimeSrc = null;
        }
        if (bootChimeCtx) {
            var ctx = bootChimeCtx;
            bootChimeCtx = null;
            try {
                if (typeof ctx.close === 'function') {
                    var closeRes = ctx.close();
                    if (closeRes && typeof closeRes.catch === 'function') {
                        closeRes.catch(function () {});
                    }
                }
            } catch (e) {}
        }
    };

    function logBootChime(level, msg) {
        try {
            if (typeof console === 'undefined') return;
            var fn = (level === 'warn' && typeof console.warn === 'function')
                ? console.warn
                : console.info;
            if (typeof fn === 'function') fn.call(console, '[boot-chime] ' + msg);
        } catch (e) {}
    }

    function bootChimeErrText(err) {
        var raw = (err && (err.message || err.name)) ? (err.message || err.name) : err;
        return sanitizeDiagText(raw, 160);
    }

    window.__xcPlayBootChime = function (pcmPtr, frames, sampleRate, samples) {
        window.__xcStopBootChime();
        try {
            var Ctor = window.AudioContext || window.webkitAudioContext;
            if (!Ctor || !(frames > 0) || !(sampleRate > 0)) {
                logBootChime('warn', 'unavailable (ctor=' + Boolean(Ctor) + ', frames=' + frames + ', rate=' + sampleRate + ')');
                return false;
            }
            var needed = frames * 2;
            var s16 = samples;
            if (s16) {
                if (typeof s16.length !== 'number' || s16.length < needed) {
                    logBootChime('warn', 'invalid sample buffer length');
                    return false;
                }
            } else {
                var heap = window.HEAP16 || (window.Module && window.Module.HEAP16);
                if (!heap || !(pcmPtr > 0) || (pcmPtr & 1) !== 0) {
                    logBootChime('warn', 'invalid heap pointer for boot chime');
                    return false;
                }
                var start = pcmPtr >> 1;
                if (start + needed > heap.length) {
                    logBootChime('warn', 'sample range exceeds heap length');
                    return false;
                }
                s16 = heap.subarray(start, start + needed);
            }
            var ctx = new Ctor();
            bootChimeCtx = ctx;
            logBootChime('info', 'AudioContext created (state=' + String(ctx.state) + ', frames=' + frames + ', rate=' + sampleRate + ')');
            var buf = ctx.createBuffer(2, frames, sampleRate);
            var left = buf.getChannelData(0);
            var right = buf.getChannelData(1);
            var inv = 1.0 / 32768.0;
            for (var i = 0; i < frames; i++) {
                left[i] = s16[i * 2] * inv;
                right[i] = s16[i * 2 + 1] * inv;
            }
            var src = ctx.createBufferSource();
            src.buffer = buf;
            src.connect(ctx.destination);
            src.onended = function () {
                if (bootChimeSrc === src) window.__xcStopBootChime();
            };
            bootChimeSrc = src;
            if (ctx.state === 'suspended' && typeof ctx.resume === 'function') {
                var res = ctx.resume();
                if (res && typeof res.then === 'function') {
                    res.then(function () {
                        logBootChime('info', 'AudioContext resume resolved (state=' + String(ctx.state) + ')');
                        if (bootChimeSrc === src) {
                            try {
                                src.start(0);
                            } catch (e) {
                                logBootChime('warn', 'start after resume failed: ' + bootChimeErrText(e));
                                window.__xcStopBootChime();
                            }
                        }
                    }, function (err) {
                        logBootChime('warn', 'AudioContext resume rejected (state=' + String(ctx.state) + '): ' + bootChimeErrText(err));
                        if (bootChimeSrc === src) window.__xcStopBootChime();
                    });
                    return true;
                }
            }
            src.start(0);
            return true;
        } catch (e) {
            logBootChime('warn', 'playback failed: ' + bootChimeErrText(e));
            window.__xcStopBootChime();
            return false;
        }
    };

    var MAX_HTTP_RESPONSE_BYTES = 16 * 1024 * 1024;
    var activeFetches = Object.create(null);

    function uint8ToBase64(bytes) {
        if (!bytes || !bytes.byteLength) return '';
        var view = (bytes instanceof Uint8Array) ? bytes : new Uint8Array(bytes);
        var chunks = [];
        var step = 0x8000;
        for (var i = 0; i < view.length; i += step) {
            var sub = view.subarray(i, Math.min(i + step, view.length));
            chunks.push(String.fromCharCode.apply(null, sub));
        }
        return btoa(chunks.join(''));
    }

    function readBoundedBody(resp, maxBytes, controller) {
        var lenHeader = (resp.headers && typeof resp.headers.get === 'function')
            ? resp.headers.get('content-length')
            : null;
        if (lenHeader) {
            var declared = parseInt(lenHeader, 10);
            if (!isNaN(declared) && declared > maxBytes) {
                if (controller) {
                    try { controller.abort(); } catch (e) {}
                }
                return Promise.reject(new Error('HTTP response body exceeds 16 MiB limit'));
            }
        }
        if (resp.body && typeof resp.body.getReader === 'function') {
            var reader = resp.body.getReader();
            var chunks = [];
            var total = 0;
            function pump() {
                return reader.read().then(function (result) {
                    if (result.done) {
                        var merged = new Uint8Array(total);
                        var offset = 0;
                        for (var i = 0; i < chunks.length; i++) {
                            merged.set(chunks[i], offset);
                            offset += chunks[i].byteLength;
                        }
                        return merged;
                    }
                    var chunk = result.value;
                    if (chunk && chunk.byteLength > 0) {
                        total += chunk.byteLength;
                        if (total > maxBytes) {
                            try { reader.cancel(); } catch (e) {}
                            throw new Error('HTTP response body exceeds 16 MiB limit');
                        }
                        chunks.push(chunk);
                    }
                    return pump();
                });
            }
            return pump();
        }
        return resp.arrayBuffer().then(function (buf) {
            if (buf.byteLength > maxBytes) {
                throw new Error('HTTP response body exceeds 16 MiB limit');
            }
            return new Uint8Array(buf);
        });
    }

    window.xcFetchAbort = function (requestId) {
        var key = String(requestId >>> 0);
        var entry = activeFetches[key];
        if (!entry) return;
        delete activeFetches[key];
        clearTimeout(entry.timer);
        if (entry.controller) {
            try { entry.controller.abort(); } catch (e) {}
        }
        if (entry.xhr) {
            try { entry.xhr.abort(); } catch (e) {}
        }
    };

    // Real Samsung TV widgets expose Tizen TV APIs and a Tizen/SMART-TV user agent; the
    // headless Chromium E2E shim and desktop browsers do not. Direct fetch() is gated on both.
    function isRealTizenTvRuntime() {
        if (typeof window === 'undefined' || !window.tizen) return false;
        return typeof window.xcTizenIsTvUserAgent === 'function' && window.xcTizenIsTvUserAgent() === true;
    }

    window.xcIsRealTizenTvRuntime = function () {
        return isRealTizenTvRuntime();
    };

    // Samsung TV DUID for the official play.xbox.com X-MS-Device-Info dev.hw.id header.
    // Returns '' when webapis/productinfo is absent, throws or returns an empty value.
    window.xcGetSamsungTvDuid = function () {
        try {
            if (!isRealTizenTvRuntime()) return '';
            if (!window.webapis || !window.webapis.productinfo ||
                typeof window.webapis.productinfo.getDuid !== 'function') return '';
            var duid = window.webapis.productinfo.getDuid();
            if (typeof duid !== 'string') return '';
            duid = duid.trim();
            return duid ? duid : '';
        } catch (e) {
            return '';
        }
    };

    window.xcFetchBridge = function (requestId, method, url, headersJson, bodyBytes, timeoutMs, complete, includeCredentials) {
        var key = String(requestId >>> 0);
        var done = false;
        var withCredentials = includeCredentials === true;
        var fetchVia = withCredentials ? 'fetch-mtls' : 'fetch';
        var xhrVia = withCredentials ? 'xhr-mtls' : 'xhr';
        var controller = (typeof AbortController === 'function') ? new AbortController() : null;
        var timer = null;
        var entry = { controller: controller, xhr: null, timer: null, via: '' };
        activeFetches[key] = entry;

        function finish(status, bytes, errText, viaText) {
            if (done) return;
            done = true;
            if (activeFetches[key] === entry) delete activeFetches[key];
            if (timer) {
                clearTimeout(timer);
                timer = null;
                entry.timer = null;
            }
            entry.xhr = null;
            complete(status, bytes, errText, viaText || entry.via || '');
        }

        // Debug E2E proxy wins when explicitly active. Otherwise only a real Tizen TV
        // widget may use direct fetch()/XHR after native Worker sockets were unavailable.
        var proxyUrl = (window.__xcDebugRequested === true && typeof window.__xcHttpProxy === 'string' && window.__xcHttpProxy)
            ? window.__xcHttpProxy
            : '';
        if (!proxyUrl && !isRealTizenTvRuntime()) {
            finish(0, null, 'debug proxy disabled', 'none');
            return;
        }

        var rawHeaders = {};
        try {
            if (headersJson) rawHeaders = JSON.parse(headersJson) || {};
        } catch (e) {
            finish(0, null, 'invalid headers JSON', proxyUrl ? 'proxy' : 'fetch');
            return;
        }

        var upperMethod = String(method || 'GET').toUpperCase();
        var waitMs = (typeof timeoutMs === 'number' && timeoutMs > 0) ? timeoutMs : 30000;
        var deadline = Date.now() + waitMs;
        timer = setTimeout(function () {
            if (controller) {
                try { controller.abort(); } catch (e) {}
            }
            if (entry.xhr) {
                try { entry.xhr.abort(); } catch (e) {}
            }
            finish(0, null, 'timeout', entry.via || (proxyUrl ? 'proxy' : fetchVia));
        }, waitMs);
        entry.timer = timer;

        if (proxyUrl) {
            entry.via = 'proxy';
            if (typeof fetch !== 'function') {
                finish(0, null, 'fetch unavailable', 'proxy');
                return;
            }
            var payload = JSON.stringify({
                method: upperMethod,
                url: String(url || ''),
                headers: rawHeaders,
                body_b64: uint8ToBase64(bodyBytes)
            });
            var proxyInit = {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: payload
            };
            if (controller) proxyInit.signal = controller.signal;
            fetch(proxyUrl, proxyInit).then(function (resp) {
                var statusHeader = (resp.headers && typeof resp.headers.get === 'function')
                    ? resp.headers.get('X-XC-Status')
                    : null;
                if (statusHeader !== null && statusHeader !== '') {
                    var upstreamStatus = parseInt(statusHeader, 10);
                    return readBoundedBody(resp, MAX_HTTP_RESPONSE_BYTES, controller).then(function (bytes) {
                        finish(isNaN(upstreamStatus) ? 0 : upstreamStatus, bytes, '', 'proxy');
                    });
                }
                return resp.text().then(function (text) {
                    var errMsg = 'proxy error';
                    try {
                        var parsed = JSON.parse(text);
                        if (parsed && parsed.error) errMsg = String(parsed.error);
                    } catch (e) {}
                    finish(0, null, errMsg, 'proxy');
                });
            }).catch(function (err) {
                var msg = (err && err.name === 'AbortError')
                    ? 'cancelled'
                    : (err && err.message ? err.message : String(err));
                finish(0, null, msg, 'proxy');
            });
            return;
        }

        function runXhrFallback(priorError, viaLabel) {
            if (done) return;
            var activeVia = viaLabel || xhrVia;
            entry.via = activeVia;
            if (typeof XMLHttpRequest !== 'function') {
                finish(0, null, priorError || 'XMLHttpRequest unavailable', activeVia);
                return;
            }
            var remainingMs = deadline - Date.now();
            if (remainingMs <= 0) {
                finish(0, null, 'timeout', activeVia);
                return;
            }
            var xhr;
            try {
                xhr = new XMLHttpRequest();
                entry.xhr = xhr;
                xhr.open(upperMethod, String(url || ''), true);
                xhr.responseType = 'arraybuffer';
                xhr.timeout = remainingMs;
                if (withCredentials) xhr.withCredentials = true;
                var headerKeys = Object.keys(rawHeaders);
                for (var i = 0; i < headerKeys.length; i++) {
                    try {
                        xhr.setRequestHeader(headerKeys[i], String(rawHeaders[headerKeys[i]]));
                    } catch (hdrErr) {}
                }
            } catch (openErr) {
                finish(0, null, openErr && openErr.message ? openErr.message : String(openErr), activeVia);
                return;
            }
            xhr.onreadystatechange = function () {
                if (done || xhr.readyState !== 2) return;
                try {
                    var lenHdr = typeof xhr.getResponseHeader === 'function'
                        ? xhr.getResponseHeader('content-length')
                        : null;
                    if (lenHdr) {
                        var declared = parseInt(lenHdr, 10);
                        if (!isNaN(declared) && declared > MAX_HTTP_RESPONSE_BYTES) {
                            finish(0, null, 'HTTP response body exceeds 16 MiB limit', activeVia);
                            try { xhr.abort(); } catch (e) {}
                        }
                    }
                } catch (e) {}
            };
            xhr.onprogress = function (ev) {
                if (done) return;
                if (ev && typeof ev.loaded === 'number' && ev.loaded > MAX_HTTP_RESPONSE_BYTES) {
                    finish(0, null, 'HTTP response body exceeds 16 MiB limit', activeVia);
                    try { xhr.abort(); } catch (e) {}
                }
            };
            xhr.onload = function () {
                if (done) return;
                var status = xhr.status | 0;
                if (status <= 0) {
                    finish(0, null, priorError ? (priorError + '; XHR status 0') : 'XHR status 0', activeVia);
                    return;
                }
                var buf = xhr.response;
                if (buf && buf.byteLength > MAX_HTTP_RESPONSE_BYTES) {
                    finish(0, null, 'HTTP response body exceeds 16 MiB limit', activeVia);
                    return;
                }
                var bytes = (buf && buf.byteLength > 0) ? new Uint8Array(buf) : null;
                finish(status, bytes, '', activeVia);
            };
            xhr.onerror = function () {
                finish(0, null, priorError ? (priorError + '; XHR network error') : 'XHR network error', activeVia);
            };
            xhr.ontimeout = function () {
                finish(0, null, 'timeout', activeVia);
            };
            xhr.onabort = function () {
                finish(0, null, 'cancelled', activeVia);
            };
            try {
                if (upperMethod !== 'GET' && upperMethod !== 'HEAD' && bodyBytes && bodyBytes.byteLength > 0) {
                    xhr.send(bodyBytes);
                } else {
                    xhr.send();
                }
            } catch (sendErr) {
                finish(0, null, sendErr && sendErr.message ? sendErr.message : String(sendErr), activeVia);
            }
        }

        if (typeof fetch !== 'function') {
            runXhrFallback('fetch unavailable', xhrVia);
            return;
        }

        entry.via = fetchVia;
        var init = {
            method: upperMethod,
            headers: rawHeaders
        };
        if (withCredentials) init.credentials = 'include';
        if (upperMethod !== 'GET' && upperMethod !== 'HEAD' && bodyBytes && bodyBytes.byteLength > 0) {
            init.body = bodyBytes;
        }
        if (controller) init.signal = controller.signal;
        var gotResponse = false;
        fetch(String(url || ''), init).then(function (resp) {
            gotResponse = true;
            var status = resp.status | 0;
            return readBoundedBody(resp, MAX_HTTP_RESPONSE_BYTES, controller).then(function (bytes) {
                finish(status, bytes, '', fetchVia);
            });
        }).catch(function (err) {
            if (done) return;
            if (err && err.name === 'AbortError') {
                finish(0, null, 'cancelled', fetchVia);
                return;
            }
            var msg = (err && err.message) ? err.message : String(err);
            if (!gotResponse && typeof XMLHttpRequest === 'function') {
                runXhrFallback(msg, withCredentials ? 'fetch-mtls->xhr-mtls' : 'fetch->xhr');
                return;
            }
            finish(0, null, msg, fetchVia);
        });
    };

    // SDL2's Emscripten key table does not map Tizen TV specific keys; forward them as
    // synthetic SDL keyboard events through the exported C helper.
    var tizenSpecialKeyCodes = {
        10009: true, 10182: true, 403: true, 404: true, 405: true, 406: true, 457: true, 10252: true
    };

    function forwardTizenKey(ev, down) {
        if (!ev || fatalVisible) return;
        var code = ev.keyCode || ev.which || 0;
        if (!tizenSpecialKeyCodes[code]) return;
        if (ev.preventDefault) ev.preventDefault();
        var mod = window.Module;
        if (mod && typeof mod._xc_tizen_key_event === 'function') {
            mod._xc_tizen_key_event(code | 0, down ? 1 : 0);
        }
    }

    if (!isDocumentHidden()) {
        requestScreenAwake();
    }

    if (typeof document !== 'undefined' && typeof document.addEventListener === 'function') {
        document.addEventListener('visibilitychange', function () {
            if (isDocumentHidden()) {
                releaseScreenAwake();
            } else {
                requestScreenAwake();
            }
        }, false);
    }

    if (typeof window.addEventListener === 'function') {
        window.addEventListener('keydown', function (ev) {
            forwardTizenKey(ev, true);
        }, false);
        window.addEventListener('keyup', function (ev) {
            forwardTizenKey(ev, false);
        }, false);
        window.addEventListener('pagehide', releaseScreenAwake, false);
        window.addEventListener('unload', releaseScreenAwake, false);
        window.addEventListener('load', function () {
            window.xcRegisterTizenKeys();
            if (!isDocumentHidden()) requestScreenAwake();
            try {
                var canvas = document.getElementById('canvas');
                if (canvas && canvas.focus) canvas.focus();
            } catch (e) {
            }
        }, false);
    }
})();
