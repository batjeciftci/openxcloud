// Tizen 5.5+ TV platform bridge: webapis/productinfo version, remote key registration,
// special Tizen key forwarding and the optional debug/E2E diagnostics hooks.
(function () {
    'use strict';

    window.Module = window.Module || {};

    var search = (typeof location !== 'undefined' && location.search) ? location.search : '';
    var debugFromStorage = false;
    try {
        debugFromStorage = !!(window.localStorage && window.localStorage.getItem('XC_DEBUG') === '1');
    } catch (e) {
        debugFromStorage = false;
    }
    window.__xcDebugRequested = window.XC_DEBUG === true ||
        /(?:^|[?&])debug=1(?:&|$)/.test(search) || debugFromStorage;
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
    var tizenKeys = [
        'Return', 'Exit', 'Info', 'ColorF0Red', 'ColorF1Green', 'ColorF2Yellow', 'ColorF3Blue',
        'MediaPlayPause', 'Up', 'Down', 'Left', 'Right', 'Enter'
    ];

    window.xcRegisterTizenKeys = function () {
        if (keysRegistered) return;
        keysRegistered = true;
        try {
            if (!(window.tizen && window.tizen.tvinputdevice)) return;
            if (tizen.tvinputdevice.registerKeyBatch) {
                tizen.tvinputdevice.registerKeyBatch(tizenKeys);
            } else if (tizen.tvinputdevice.registerKey) {
                for (var i = 0; i < tizenKeys.length; i++) tizen.tvinputdevice.registerKey(tizenKeys[i]);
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

    var screenshotWaiters = [];
    window.xcAfterFrame = function () {
        if (!screenshotWaiters.length) return;
        var canvas = document.getElementById('canvas');
        var url = '';
        try {
            if (canvas && canvas.toDataURL) url = canvas.toDataURL('image/png');
        } catch (e) {
            url = '';
        }
        var waiters = screenshotWaiters;
        screenshotWaiters = [];
        for (var i = 0; i < waiters.length; i++) {
            try {
                waiters[i](url);
            } catch (e) {
            }
        }
    };

    window.xcEnableDiag = function (enabled) {
        if (!enabled || window.__xcDiag) return;
        window.__xcDiag = {
            enabled: true,
            key: function (keyCode, down) {
                if (window.Module && typeof Module._xc_tizen_key_event === 'function') {
                    Module._xc_tizen_key_event(keyCode | 0, down ? 1 : 0);
                }
            },
            gamepad: function (index, present, buttons, lx, ly, rx, ry, lt, rt, playstation) {
                if (window.Module && typeof Module._xc_tizen_debug_gamepad === 'function') {
                    Module._xc_tizen_debug_gamepad(index | 0, present ? 1 : 0, (buttons || 0) | 0,
                        lx | 0, ly | 0, rx | 0, ry | 0, lt | 0, rt | 0, playstation ? 1 : 0);
                }
            },
            state: function () {
                if (window.Module && typeof Module._xc_tizen_debug_state === 'function') {
                    Module._xc_tizen_debug_state();
                    try {
                        return JSON.parse(window.__xcDiagState || '{}');
                    } catch (e) {
                        return {};
                    }
                }
                return {};
            },
            screenshot: function () {
                return new Promise(function (resolve) {
                    screenshotWaiters.push(resolve);
                    setTimeout(function () {
                        if (screenshotWaiters.indexOf(resolve) >= 0) window.xcAfterFrame();
                    }, 250);
                });
            }
        };
    };
})();
