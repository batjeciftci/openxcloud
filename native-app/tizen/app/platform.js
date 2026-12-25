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
        if (!url || typeof window.open !== 'function') return false;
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
