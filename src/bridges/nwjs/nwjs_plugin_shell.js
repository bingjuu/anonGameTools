// anonGameTools NW.js Plugin Loopback Shell (Strict ES5, NW.js 0.12 Chromium 41 -> 0.8x+, Apache-2.0)
// Single source of truth embedded into NwjsPluginBridge via CMake.
(function () {
  'use strict';

  var root = typeof window !== 'undefined'
    ? window
    : (typeof self !== 'undefined' ? self : (typeof global !== 'undefined' ? global : this));

  if (!root || root.__agtNwjsShellInstalled) {
    return;
  }

  var nodeRequire = null;
  if (typeof window !== 'undefined' && typeof window.require === 'function') {
    nodeRequire = window.require;
  } else if (typeof require === 'function') {
    nodeRequire = require;
  } else if (root.nw && typeof root.nw.require === 'function') {
    nodeRequire = root.nw.require;
  }

  var proc = (typeof process !== 'undefined' && process) ? process : (root.process || null);
  if (!proc && nodeRequire) {
    try {
      proc = nodeRequire('process');
    } catch (_) {}
  }
  var env = (proc && proc.env) ? proc.env : {};

  var sessionId = String(env.ANONGAMETOOLS_SESSION_ID || '');
  var token = String(env.ANONGAMETOOLS_TOKEN || '');
  var handshakePath = String(env.ANONGAMETOOLS_HANDSHAKE || '');
  var translationUrl = String(env.ANONGAMETOOLS_TRANSLATION_URL || '');
  var translationSession = String(env.ANONGAMETOOLS_TRANSLATION_SESSION || sessionId);
  var translationToken = String(env.ANONGAMETOOLS_TRANSLATION_TOKEN || '');
  var translationEnabled = env.ANONGAMETOOLS_TRANSLATION_ENABLED === '1';
  var targetLang = String(env.ANONGAMETOOLS_TARGET_LANG || '');
  var demosaicEnabled = env.ANONGAMETOOLS_DEMOSAIC_ENABLED === '1';
  var engineHint = String(env.ANONGAMETOOLS_ENGINE_HINT || '');
  var muteAudio = env.ANONGAMETOOLS_MUTE_AUDIO === '1';

  var MAX_BODY_BYTES = 2 * 1024 * 1024;
  var httpServer = null;
  var serverStarted = false;
  var cachedHttpMod = null;
  var cachedHttpsMod = null;
  var cachedUrlMod = null;
  var cachedTranslationUrlKey = '';
  var cachedTranslationParsed = null;
  var batchHttpAgent = null;
  var agentExitHooked = false;
  var webAudioMuteWrapped = false;
  var mediaMuteWrapped = false;

  function getNodeHttpMod(isHttps) {
    if (!nodeRequire) return null;
    if (isHttps) {
      if (!cachedHttpsMod) {
        try { cachedHttpsMod = nodeRequire('https'); } catch (_) { cachedHttpsMod = null; }
      }
      return cachedHttpsMod;
    }
    if (!cachedHttpMod) {
      try { cachedHttpMod = nodeRequire('http'); } catch (_) { cachedHttpMod = null; }
    }
    return cachedHttpMod;
  }

  function getParsedTranslationEndpoint() {
    if (!translationUrl) {
      cachedTranslationUrlKey = '';
      cachedTranslationParsed = null;
      return null;
    }
    if (cachedTranslationParsed && cachedTranslationUrlKey === translationUrl) {
      return cachedTranslationParsed;
    }
    if (!cachedUrlMod && nodeRequire) {
      try { cachedUrlMod = nodeRequire('url'); } catch (_) { cachedUrlMod = null; }
    }
    if (!cachedUrlMod) return null;
    var parsed = cachedUrlMod.parse(translationUrl);
    var isHttps = parsed && parsed.protocol === 'https:';
    cachedTranslationUrlKey = translationUrl;
    cachedTranslationParsed = {
      isHttps: isHttps,
      hostname: (parsed && parsed.hostname) ? parsed.hostname : '127.0.0.1',
      port: (parsed && parsed.port) ? Number(parsed.port) : (isHttps ? 443 : 80),
      path: (parsed && parsed.path) ? parsed.path : '/batch'
    };
    return cachedTranslationParsed;
  }

  function destroyBatchHttpAgent() {
    if (batchHttpAgent && typeof batchHttpAgent.destroy === 'function') {
      try { batchHttpAgent.destroy(); } catch (_) {}
    }
    batchHttpAgent = null;
  }

  function getBatchHttpAgent(httpMod) {
    if (!batchHttpAgent && httpMod && typeof httpMod.Agent === 'function') {
      try {
        batchHttpAgent = new httpMod.Agent({ keepAlive: true, maxSockets: 4 });
        if (!agentExitHooked && proc && typeof proc.on === 'function') {
          agentExitHooked = true;
          proc.on('exit', destroyBatchHttpAgent);
        }
      } catch (_) {
        batchHttpAgent = null;
      }
    }
    return batchHttpAgent;
  }

  root.__agtBootstrapConfig = {
    engineHint: engineHint,
    translationEnabled: translationEnabled,
    demosaicEnabled: demosaicEnabled,
    targetLang: targetLang
  };

  function constantTimeEqual(a, b) {
    var sa = String(a || '');
    var sb = String(b || '');
    var lenA = sa.length;
    var lenB = sb.length;
    var maxLen = lenA > lenB ? lenA : lenB;
    var diff = lenA ^ lenB;
    var i;
    for (i = 0; i < maxLen; i++) {
      var ca = i < lenA ? sa.charCodeAt(i) : 0;
      var cb = i < lenB ? sb.charCodeAt(i) : 0;
      diff |= (ca ^ cb);
    }
    return diff === 0 && lenA > 0;
  }

  function applyJsAudioMute() {
    if (!muteAudio) return;
    try {
      if (root.AudioManager) {
        root.AudioManager.masterVolume = 0;
        if (typeof root.AudioManager._bgmVolume === 'number') root.AudioManager._bgmVolume = 0;
        if (typeof root.AudioManager._bgsVolume === 'number') root.AudioManager._bgsVolume = 0;
        if (typeof root.AudioManager._meVolume === 'number') root.AudioManager._meVolume = 0;
        if (typeof root.AudioManager._seVolume === 'number') root.AudioManager._seVolume = 0;
      }
    } catch (_) {}
    try {
      if (root.WebAudio) {
        root.WebAudio._masterVolume = 0;
        if (root.WebAudio._masterGainNode && root.WebAudio._masterGainNode.gain) {
          root.WebAudio._masterGainNode.gain.value = 0;
        }
        if (!webAudioMuteWrapped) {
          if (typeof root.WebAudio._createMasterGainNode === 'function') {
            var origCreateGain = root.WebAudio._createMasterGainNode;
            root.WebAudio._createMasterGainNode = function () {
              var ret = origCreateGain.apply(this, arguments);
              try {
                if (this._masterGainNode && this._masterGainNode.gain) {
                  this._masterGainNode.gain.value = 0;
                }
              } catch (_) {}
              return ret;
            };
          }
          if (typeof root.WebAudio.setMasterVolume === 'function') {
            var origSetVol = root.WebAudio.setMasterVolume;
            root.WebAudio.setMasterVolume = function () {
              return origSetVol.call(this, 0);
            };
          }
          webAudioMuteWrapped = true;
        }
      }
    } catch (_) {}
    try {
      if (!mediaMuteWrapped && root.HTMLMediaElement && root.HTMLMediaElement.prototype &&
          typeof root.HTMLMediaElement.prototype.play === 'function') {
        var origMediaPlay = root.HTMLMediaElement.prototype.play;
        root.HTMLMediaElement.prototype.play = function () {
          try {
            this.muted = true;
            this.volume = 0;
          } catch (_) {}
          return origMediaPlay.apply(this, arguments);
        };
        mediaMuteWrapped = true;
      }
    } catch (_) {}
  }

  // Node http.request transport to TranslationServer /batch (completely bypasses Chromium CORS/CSP)
  function nodeTranslateBatch(payloadJson) {
    var payload = null;
    try {
      payload = JSON.parse(String(payloadJson || '{}'));
    } catch (_) {
      return;
    }
    var reqId = payload && payload.requestId ? String(payload.requestId) : '';
    var texts = payload && Array.isArray(payload.texts) ? payload.texts : [];
    if (!reqId) return;

    function finish(translations, err) {
      if (typeof root.__agtResolveTranslate === 'function') {
        root.__agtResolveTranslate(reqId, translations, err);
      }
    }

    if (texts.length === 0) {
      finish([], null);
      return;
    }
    if (!nodeRequire || !translationUrl) {
      finish(null, 'translation-url-unavailable');
      return;
    }

    var parsed = getParsedTranslationEndpoint();
    var transportMod = parsed ? getNodeHttpMod(parsed.isHttps) : null;
    if (!parsed || !transportMod) {
      finish(null, 'node-http-unavailable');
      return;
    }

    var bodyStr = JSON.stringify({ texts: texts });
    var agent = parsed.isHttps ? null : getBatchHttpAgent(transportMod);
    var headers = {
      'Content-Type': 'application/json; charset=utf-8',
      'Content-Length': Buffer.byteLength(bodyStr, 'utf8'),
      'Connection': agent ? 'keep-alive' : 'close'
    };
    if (translationSession) {
      headers['X-UnityTools-Translation-Session'] = translationSession;
    }
    if (translationToken) {
      headers['X-UnityTools-Translation-Token'] = translationToken;
    }

    var settled = false;
    function settleOnce(translations, err) {
      if (settled) return;
      settled = true;
      finish(translations, err);
    }

    var reqOpts = {
      hostname: parsed.hostname,
      port: parsed.port,
      path: parsed.path,
      method: 'POST',
      headers: headers
    };
    if (agent) {
      reqOpts.agent = agent;
    }

    var req;
    try {
      req = transportMod.request(reqOpts, function (res) {
        var chunks = [];
        res.on('data', function (chunk) {
          chunks.push(chunk);
        });
        res.on('end', function () {
          var raw = Buffer.concat(chunks).toString('utf8');
          if (res.statusCode !== 200) {
            settleOnce(null, 'http-' + String(res.statusCode));
            return;
          }
          try {
            var parsedResp = JSON.parse(raw);
            if (parsedResp && Array.isArray(parsedResp.translations)) {
              settleOnce(parsedResp.translations, null);
            } else {
              settleOnce(null, 'invalid-translation-response');
            }
          } catch (_) {
            settleOnce(null, 'invalid-translation-json');
          }
        });
        res.on('error', function (err) {
          settleOnce(null, err && err.message ? err.message : 'response-error');
        });
        res.on('aborted', function () {
          settleOnce(null, 'response-aborted');
        });
        res.on('close', function () {
          settleOnce(null, 'response-closed');
        });
      });
      req.setTimeout(50000, function () {
        try { req.abort(); } catch (_) {}
        settleOnce(null, 'translation-timeout');
      });
      req.on('error', function (err) {
        settleOnce(null, err && err.message ? err.message : 'request-error');
      });
      req.write(bodyStr, 'utf8');
      req.end();
    } catch (e) {
      settleOnce(null, e && e.message ? e.message : 'request-exception');
    }
  }

  root.__agtNodeTranslateBatch = nodeTranslateBatch;
  if (typeof root.__agtTranslateBatch !== 'function') {
    root.__agtTranslateBatch = nodeTranslateBatch;
  }

  function sendJson(res, statusCode, obj, onFlushed) {
    var payload;
    try {
      if (obj && typeof obj === 'object' && obj.protocolVersion === undefined) {
        obj.protocolVersion = '2';
      }
      payload = JSON.stringify(obj);
    } catch (_) {
      payload = '{"protocolVersion":"2","ok":false,"state":"error","error":"serialize-failed"}';
    }
    res.writeHead(statusCode, {
      'Content-Type': 'application/json; charset=utf-8',
      'Content-Length': Buffer.byteLength(payload, 'utf8'),
      'Cache-Control': 'no-store',
      'Connection': 'close'
    });
    if (typeof onFlushed === 'function') {
      res.end(payload, 'utf8', onFlushed);
    } else {
      res.end(payload, 'utf8');
    }
  }

  function readRequestBody(req, res, onBody) {
    var chunks = [];
    var total = 0;
    var rejected = false;
    req.on('data', function (chunk) {
      if (rejected) return;
      total += chunk.length;
      if (total > MAX_BODY_BYTES) {
        rejected = true;
        chunks = [];
        if (typeof req.pause === 'function') {
          try { req.pause(); } catch (_) {}
        }
        sendJson(res, 413, { ok: false, state: 'error', error: 'payload-too-large' }, function () {
          try {
            if (req.socket && typeof req.socket.destroy === 'function') {
              req.socket.destroy();
            } else if (typeof req.destroy === 'function') {
              req.destroy();
            }
          } catch (_) {}
        });
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', function () {
      if (rejected) return;
      var raw = chunks.length > 0 ? Buffer.concat(chunks).toString('utf8') : '';
      onBody(raw);
    });
    req.on('error', function () {
      if (rejected) return;
      rejected = true;
      chunks = [];
      sendJson(res, 400, { ok: false, state: 'error', error: 'request-stream-error' });
    });
  }

  function startNwjsPluginServer() {
    applyJsAudioMute();

    if (typeof document !== 'undefined' && document && document.readyState === 'loading' &&
        typeof document.addEventListener === 'function') {
      document.addEventListener('DOMContentLoaded', function () {
        applyJsAudioMute();
        if (typeof root.__agtUpdateConfig === 'function') {
          try { root.__agtUpdateConfig({}); } catch (_) {}
        }
        if (demosaicEnabled && typeof root.__agtDispatch === 'function') {
          try { root.__agtDispatch('mosaic.apply', { action: 'hide' }); } catch (_) {}
        }
      });
    }

    if (serverStarted || !nodeRequire || !token) {
      return;
    }
    serverStarted = true;

    var httpMod = getNodeHttpMod(false);
    var fsMod = null;
    try {
      fsMod = nodeRequire('fs');
    } catch (_) {
      return;
    }
    if (!httpMod) {
      return;
    }

    function isValidPortString(portPart) {
      if (!/^\d{1,5}$/.test(portPart)) return false;
      var portNum = parseInt(portPart, 10);
      return portNum >= 1 && portNum <= 65535;
    }

    function isLoopbackHostHeader(hostVal) {
      if (hostVal === undefined || hostVal === null) return false;
      var raw = String(hostVal);
      if (raw.indexOf(',') >= 0) return false;
      var h = raw.trim().toLowerCase();
      if (!h) return false;
      for (var i = 0; i < h.length; ++i) {
        var code = h.charCodeAt(i);
        if (code <= 0x20 || code >= 0x7f) return false;
      }
      if (h.indexOf('[') === 0) {
        var endBracket = h.indexOf(']');
        if (endBracket <= 1) return false;
        if (h.slice(1, endBracket) !== '::1') return false;
        var rest = h.slice(endBracket + 1);
        if (!rest) return true;
        if (rest.charAt(0) !== ':') return false;
        return isValidPortString(rest.slice(1));
      }
      var colonIdx = h.indexOf(':');
      var hostOnly = colonIdx >= 0 ? h.slice(0, colonIdx) : h;
      var portPart = colonIdx >= 0 ? h.slice(colonIdx + 1) : '';
      if (hostOnly !== '127.0.0.1' && hostOnly !== 'localhost') return false;
      if (colonIdx >= 0) return isValidPortString(portPart);
      return true;
    }

    httpServer = httpMod.createServer(function (req, res) {
      var headers = req.headers || {};
      if (Object.prototype.hasOwnProperty.call(headers, 'origin')) {
        sendJson(res, 403, { protocolVersion: '2', ok: false, state: 'error', error: 'cross-origin-forbidden' });
        return;
      }
      if (Object.prototype.hasOwnProperty.call(headers, 'sec-fetch-site')) {
        var fetchSite = String(headers['sec-fetch-site'] || '').trim().toLowerCase();
        if (fetchSite !== 'none') {
          sendJson(res, 403, { protocolVersion: '2', ok: false, state: 'error', error: 'cross-origin-forbidden' });
          return;
        }
      }
      if (Object.prototype.hasOwnProperty.call(headers, 'host') && !isLoopbackHostHeader(headers['host'])) {
        sendJson(res, 403, { protocolVersion: '2', ok: false, state: 'error', error: 'invalid-host' });
        return;
      }
      var reqToken = headers['x-unitytools-token'] || '';
      var reqSession = headers['x-unitytools-session'] || '';
      var tokenOk = constantTimeEqual(reqToken, token);
      var sessionOk = !sessionId || constantTimeEqual(reqSession, sessionId);
      if (!tokenOk || !sessionOk) {
        sendJson(res, 403, { protocolVersion: '2', ok: false, state: 'error', error: 'unauthorized' });
        return;
      }

      var rawUrl = String(req.url || '/');
      var qIdx = rawUrl.indexOf('?');
      var reqPath = qIdx >= 0 ? rawUrl.slice(0, qIdx) : rawUrl;
      var method = String(req.method || 'GET').toUpperCase();

      if (method === 'GET' && reqPath === '/capabilities') {
        if (typeof root.__agtDispatch !== 'function') {
          sendJson(res, 503, { ok: false, state: 'error', error: 'runtime-not-installed' });
          return;
        }
        sendJson(res, 200, root.__agtDispatch('capabilities', {}));
        return;
      }

      if (method === 'POST' && reqPath === '/rpc') {
        readRequestBody(req, res, function (raw) {
          var body;
          try {
            body = raw ? JSON.parse(raw) : {};
          } catch (_) {
            sendJson(res, 400, { ok: false, state: 'error', error: 'invalid-json' });
            return;
          }
          if (typeof root.__agtDispatch !== 'function') {
            sendJson(res, 503, { ok: false, state: 'error', error: 'runtime-not-installed' });
            return;
          }
          var action = body && body.action ? String(body.action) : '';
          var args = (body && body.args && typeof body.args === 'object') ? body.args : {};
          sendJson(res, 200, root.__agtDispatch(action, args));
        });
        return;
      }

      if (method === 'POST' && reqPath === '/config/update') {
        readRequestBody(req, res, function (raw) {
          var body;
          try {
            body = raw ? JSON.parse(raw) : {};
          } catch (_) {
            sendJson(res, 400, { ok: false, state: 'error', error: 'invalid-json' });
            return;
          }
          if (body && typeof body === 'object') {
            if (body.translationUrl !== undefined) translationUrl = String(body.translationUrl || '');
            if (body.translationSession !== undefined) translationSession = String(body.translationSession || '');
            if (body.translationToken !== undefined) translationToken = String(body.translationToken || '');
            if (body.engineHint !== undefined) engineHint = String(body.engineHint || '');
            if (body.translationEnabled !== undefined) translationEnabled = !!body.translationEnabled;
            if (body.demosaicEnabled !== undefined) demosaicEnabled = !!body.demosaicEnabled;
            if (body.targetLang !== undefined) targetLang = String(body.targetLang || '');
          }
          if (typeof root.__agtUpdateConfig === 'function') {
            root.__agtUpdateConfig(body || {});
          }
          var caps = (typeof root.__agtDispatch === 'function')
            ? root.__agtDispatch('capabilities', {})
            : { ok: true, state: 'executed', result: {} };
          var resObj = (caps && caps.result) ? caps.result : {
            engineHint: engineHint,
            translationEnabled: translationEnabled,
            demosaicEnabled: demosaicEnabled,
            targetLang: targetLang
          };
          sendJson(res, 200, { protocolVersion: '2', ok: true, state: 'executed', result: resObj });
        });
        return;
      }

      sendJson(res, 404, { ok: false, state: 'error', error: 'not-found' });
    });

    httpServer.on('error', function () {});
    httpServer.listen(0, '127.0.0.1', function () {
      var addr = httpServer.address();
      var boundPort = (addr && typeof addr.port === 'number') ? addr.port : 0;
      if (handshakePath && boundPort > 0) {
        var hsPayload = JSON.stringify({
          protocolVersion: '1',
          runtime: 'nwjs-plugin',
          sessionId: sessionId,
          pid: (proc && typeof proc.pid === 'number') ? proc.pid : 0,
          port: boundPort,
          engineHint: engineHint
        });
        var tmpPath = handshakePath + '.tmp';
        try {
          fsMod.writeFileSync(tmpPath, hsPayload, 'utf8');
          fsMod.renameSync(tmpPath, handshakePath);
        } catch (_) {}
      }
    });

    if (typeof root.addEventListener === 'function') {
      root.addEventListener('unload', function () {
        destroyBatchHttpAgent();
        if (httpServer) {
          try { httpServer.close(); } catch (_) {}
        }
      });
    }
  }

  function stopNwjsPluginServer() {
    destroyBatchHttpAgent();
    if (httpServer) {
      try { httpServer.close(); } catch (_) {}
      httpServer = null;
    }
    serverStarted = false;
  }

  root.__agtNwjsShellInstalled = true;
  root.__agtStartNwjsPluginServer = startNwjsPluginServer;
  root.__agtStopNwjsPluginServer = stopNwjsPluginServer;
  applyJsAudioMute();
})();
