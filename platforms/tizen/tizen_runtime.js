// Tizen 5.5+ runtime probes inlined via emcc --pre-js so every Emscripten runtime thread
// (browser main thread and pthread Web Workers) evaluates them in its own global scope.
(function () {
    'use strict';

    function isWorkerScope() {
        return typeof window === 'undefined' && typeof importScripts === 'function';
    }

    function tizenWasm() {
        if (typeof tizentvwasm !== 'undefined' && tizentvwasm) return tizentvwasm;
        if (typeof self !== 'undefined' && self.tizentvwasm) return self.tizentvwasm;
        return null;
    }

    function hasFunction(value, name) {
        return !!value && typeof value[name] === 'function';
    }

    // Samsung exposes the Tizen Sockets Extension to Workers only. Host bindings are disabled
    // at build time, so native sockets use the SOCKFS path backed by SocketsManager and
    // HostResolverSync in the calling pthread Worker, never the browser main thread.
    function hasNativeSockets() {
        if (!isWorkerScope()) return false;
        var tw = tizenWasm();
        if (!tw || typeof tw.HostResolverSync !== 'function' || typeof tw.AddressInfo !== 'function') return false;
        if (!hasFunction(tw.SocketsManager, 'create') || !hasFunction(tw.SocketsManager, 'poll') ||
            !hasFunction(tw.SocketsManager, 'send') || !hasFunction(tw.SocketsManager, 'recv')) {
            return false;
        }
        return typeof tw.NetAddress === 'function' && typeof tw.PollFd === 'function' &&
               !!tw.PollFlags && !!tw.SockFlags && !!tw.MsgFlags && !!tw.ErrorCodes;
    }

    function isTvUserAgent() {
        var ua = (typeof navigator !== 'undefined' && navigator && typeof navigator.userAgent === 'string')
            ? navigator.userAgent
            : '';
        return /Tizen|SMART-TV/i.test(ua);
    }

    var root = (typeof self !== 'undefined') ? self
             : ((typeof globalThis !== 'undefined') ? globalThis : null);
    if (root) {
        root.xcTizenHasNativeSockets = hasNativeSockets;
        root.xcTizenIsTvUserAgent = isTvUserAgent;
    }
})();
