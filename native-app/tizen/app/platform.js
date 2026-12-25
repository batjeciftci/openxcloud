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

    window.xcSetVideoRect = function (x, y, w, h) {
        var video = document.getElementById('xc-video');
        if (!video) return;
        video.style.left = (x * 100 / 1920) + '%';
        video.style.top = (y * 100 / 1080) + '%';
        video.style.width = (w * 100 / 1920) + '%';
        video.style.height = (h * 100 / 1080) + '%';
        video.style.objectFit = 'fill';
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
            if (window.webapis && webapis.productinfo && typeof webapis.productinfo.getVersion === 'function') {
                var product = webapis.productinfo.getVersion();
                if (looksLikeVersion(product)) return String(product);
            }
            if (window.tizen && tizen.systeminfo && typeof tizen.systeminfo.getCapability === 'function') {
                var capability = tizen.systeminfo.getCapability('http://tizen.org/feature/platform.version');
                if (looksLikeVersion(capability)) return String(capability);
            }
        } catch (e) {
        }
        return '5.5';
    };

    window.xcExit = function () {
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

    window.__xcPlayBootChime = function (pcmPtr, frames, sampleRate, samples) {
        window.__xcStopBootChime();
        try {
            var Ctor = window.AudioContext || window.webkitAudioContext;
            if (!Ctor || !(frames > 0) || !(sampleRate > 0)) return false;
            var needed = frames * 2;
            var s16 = samples;
            if (s16) {
                if (typeof s16.length !== 'number' || s16.length < needed) return false;
            } else {
                var heap = window.HEAP16 || (window.Module && window.Module.HEAP16);
                if (!heap || !(pcmPtr > 0) || (pcmPtr & 1) !== 0) return false;
                var start = pcmPtr >> 1;
                if (start + needed > heap.length) return false;
                s16 = heap.subarray(start, start + needed);
            }
            var ctx = new Ctor();
            bootChimeCtx = ctx;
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
                        if (bootChimeSrc === src) {
                            try { src.start(0); } catch (e) { window.__xcStopBootChime(); }
                        }
                    }, function () {
                        if (bootChimeSrc === src) window.__xcStopBootChime();
                    });
                    return true;
                }
            }
            src.start(0);
            return true;
        } catch (e) {
            window.__xcStopBootChime();
            return false;
        }
    };

    var MAX_HTTP_RESPONSE_BYTES = 4 * 1024 * 1024;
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
                return Promise.reject(new Error('HTTP response body exceeds 4 MiB limit'));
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
                            throw new Error('HTTP response body exceeds 4 MiB limit');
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
                throw new Error('HTTP response body exceeds 4 MiB limit');
            }
            return new Uint8Array(buf);
        });
    }

    window.xcFetchAbort = function (requestId) {
        var key = String(requestId >>> 0);
        var entry = activeFetches[key];
        if (!entry) return;
        delete activeFetches[key];
        if (entry.timer) clearTimeout(entry.timer);
        if (entry.controller) {
            try { entry.controller.abort(); } catch (e) {}
        }
    };

    window.xcFetchBridge = function (requestId, method, url, headersJson, bodyBytes, timeoutMs, complete) {
        var key = String(requestId >>> 0);
        var done = false;
        var controller = (typeof AbortController === 'function') ? new AbortController() : null;
        var timer = null;
        var entry = { controller: controller, timer: null };
        activeFetches[key] = entry;

        function finish(status, bytes, errText) {
            if (done) return;
            done = true;
            if (activeFetches[key] === entry) delete activeFetches[key];
            if (timer) {
                clearTimeout(timer);
                timer = null;
                entry.timer = null;
            }
            complete(status, bytes, errText);
        }

        // Debug E2E proxy only: real Samsung TVs use native libcurl over tizentvwasm sockets.
        var proxyUrl = (window.__xcDebugRequested === true && typeof window.__xcHttpProxy === 'string' && window.__xcHttpProxy)
            ? window.__xcHttpProxy
            : '';
        if (!proxyUrl) {
            finish(0, null, 'debug proxy disabled');
            return;
        }

        if (typeof fetch !== 'function') {
            finish(0, null, 'fetch unavailable');
            return;
        }

        var rawHeaders = {};
        try {
            if (headersJson) rawHeaders = JSON.parse(headersJson) || {};
        } catch (e) {
            finish(0, null, 'invalid headers JSON');
            return;
        }

        var upperMethod = String(method || 'GET').toUpperCase();
        var waitMs = (typeof timeoutMs === 'number' && timeoutMs > 0) ? timeoutMs : 30000;
        timer = setTimeout(function () {
            if (controller) {
                try { controller.abort(); } catch (e) {}
            }
            finish(0, null, 'timeout');
        }, waitMs);
        entry.timer = timer;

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
                    finish(isNaN(upstreamStatus) ? 0 : upstreamStatus, bytes, '');
                });
            }
            return resp.text().then(function (text) {
                var errMsg = 'proxy error';
                try {
                    var parsed = JSON.parse(text);
                    if (parsed && parsed.error) errMsg = String(parsed.error);
                } catch (e) {}
                finish(0, null, errMsg);
            });
        }).catch(function (err) {
            var msg = (err && err.name === 'AbortError')
                ? 'cancelled'
                : (err && err.message ? err.message : String(err));
            finish(0, null, msg);
        });
    };

    // SDL2's Emscripten key table does not map Tizen TV specific keys; forward them as
    // synthetic SDL keyboard events through the exported C helper.
    var tizenSpecialKeyCodes = {
        10009: true, 10182: true, 403: true, 404: true, 405: true, 406: true, 457: true, 10252: true
    };

    function forwardTizenKey(ev, down) {
        if (!ev) return;
        var code = ev.keyCode || ev.which || 0;
        if (!tizenSpecialKeyCodes[code]) return;
        if (ev.preventDefault) ev.preventDefault();
        var mod = window.Module;
        if (mod && typeof mod._xc_tizen_key_event === 'function') {
            mod._xc_tizen_key_event(code | 0, down ? 1 : 0);
        }
    }

    if (typeof window.addEventListener === 'function') {
        window.addEventListener('keydown', function (ev) {
            forwardTizenKey(ev, true);
        }, false);
        window.addEventListener('keyup', function (ev) {
            forwardTizenKey(ev, false);
        }, false);
        window.addEventListener('load', function () {
            window.xcRegisterTizenKeys();
            try {
                var canvas = document.getElementById('canvas');
                if (canvas && canvas.focus) canvas.focus();
            } catch (e) {
            }
        }, false);
    }
})();
