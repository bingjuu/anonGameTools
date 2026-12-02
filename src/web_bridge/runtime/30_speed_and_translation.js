  // ---- Speed control (monotonic piecewise-linear JS clocks + optional RPG Maker SceneManager) ----
  function installMonotonicSpeedClocks() {
    if (state.speedClockInstalled) return;
    var origPerfNow = (root.performance && typeof root.performance.now === 'function')
      ? root.performance.now.bind(root.performance)
      : null;
    var origDateNow = (root.Date && typeof root.Date.now === 'function')
      ? root.Date.now.bind(root.Date)
      : null;
    var origRaf = (typeof root.requestAnimationFrame === 'function')
      ? root.requestAnimationFrame.bind(root)
      : null;
    var origSetTimeout = (typeof root.setTimeout === 'function')
      ? root.setTimeout.bind(root)
      : null;
    var origSetInterval = (typeof root.setInterval === 'function')
      ? root.setInterval.bind(root)
      : null;

    var p0 = origPerfNow ? origPerfNow() : 0;
    var d0 = origDateNow ? origDateNow() : 0;

    var clk = {
      origPerfNow: origPerfNow,
      origDateNow: origDateNow,
      origRaf: origRaf,
      origSetTimeout: origSetTimeout,
      origSetInterval: origSetInterval,
      perfRealBase: p0,
      perfVirtBase: p0,
      perfLast: p0,
      dateRealBase: d0,
      dateVirtBase: d0,
      dateLast: d0,
      rafInitialized: false,
      rafRealBase: 0,
      rafVirtBase: 0,
      rafLast: 0,
      rafSeenMult: state.speedMultiplier,
      lastRafReal: 0
    };
    state.speedClock = clk;
    state.speedClockInstalled = true;

    function computePerfNow() {
      var realNow = clk.origPerfNow();
      var delta = Math.max(0, realNow - clk.perfRealBase);
      var virt = clk.perfVirtBase + delta * state.speedMultiplier;
      if (virt < clk.perfLast) virt = clk.perfLast;
      clk.perfLast = virt;
      return virt;
    }

    function computeDateNow() {
      var realNow = clk.origDateNow();
      var delta = Math.max(0, realNow - clk.dateRealBase);
      var virt = Math.floor(clk.dateVirtBase + delta * state.speedMultiplier);
      if (virt < clk.dateLast) virt = clk.dateLast;
      clk.dateLast = virt;
      return virt;
    }

    function computeRafTs(realTs) {
      if (!clk.rafInitialized) {
        clk.rafInitialized = true;
        clk.rafRealBase = realTs;
        clk.rafVirtBase = realTs;
        clk.rafLast = realTs;
        clk.rafSeenMult = state.speedMultiplier;
        clk.lastRafReal = realTs;
        return realTs;
      }
      var delta = Math.max(0, realTs - clk.rafRealBase);
      var virt = clk.rafVirtBase + delta * clk.rafSeenMult;
      if (virt < clk.rafLast) virt = clk.rafLast;
      if (clk.rafSeenMult !== state.speedMultiplier) {
        clk.rafRealBase = realTs;
        clk.rafVirtBase = virt;
        clk.rafSeenMult = state.speedMultiplier;
      }
      clk.rafLast = virt;
      clk.lastRafReal = realTs;
      return virt;
    }

    clk.reanchor = function (nextMult) {
      if (clk.origPerfNow) {
        var realP = clk.origPerfNow();
        var virtP = computePerfNow();
        clk.perfRealBase = realP;
        clk.perfVirtBase = virtP;
        clk.perfLast = virtP;
      }
      if (clk.origDateNow) {
        var realD = clk.origDateNow();
        var virtD = computeDateNow();
        clk.dateRealBase = realD;
        clk.dateVirtBase = virtD;
        clk.dateLast = virtD;
      }
      if (clk.rafInitialized && clk.origPerfNow) {
        // Re-anchor rAF smoothly at current real performance timestamp so subsequent frames use nextMult cleanly
        var realNow = clk.origPerfNow();
        var anchorReal = Math.max(realNow, clk.lastRafReal);
        var delta = Math.max(0, anchorReal - clk.rafRealBase);
        var virtR = clk.rafVirtBase + delta * clk.rafSeenMult;
        if (virtR < clk.rafLast) virtR = clk.rafLast;
        clk.rafRealBase = anchorReal;
        clk.rafVirtBase = virtR;
        clk.rafLast = virtR;
        clk.rafSeenMult = nextMult;
      }
    };

    if (origPerfNow) {
      try { root.performance.now = computePerfNow; } catch (_) {}
    }
    if (origDateNow) {
      try { root.Date.now = computeDateNow; } catch (_) {}
    }
    if (origRaf) {
      try {
        root.requestAnimationFrame = function (cb) {
          return origRaf(function (ts) {
            cb(computeRafTs(ts));
          });
        };
      } catch (_) {}
    }
    if (origSetTimeout) {
      try {
        root.setTimeout = function (fn, delay) {
          var rest = Array.prototype.slice.call(arguments, 2);
          var scaled = delay;
          if (typeof delay === 'number' && isFiniteNum(delay) && delay > 0 && state.speedMultiplier !== 1.0) {
            scaled = Math.max(1, Math.round(delay / state.speedMultiplier));
          }
          return origSetTimeout.apply(null, [fn, scaled].concat(rest));
        };
      } catch (_) {}
    }
    if (origSetInterval) {
      try {
        root.setInterval = function (fn, delay) {
          var rest = Array.prototype.slice.call(arguments, 2);
          var scaled = delay;
          if (typeof delay === 'number' && isFiniteNum(delay) && delay > 0 && state.speedMultiplier !== 1.0) {
            scaled = Math.max(1, Math.round(delay / state.speedMultiplier));
          }
          return origSetInterval.apply(null, [fn, scaled].concat(rest));
        };
      } catch (_) {}
    }
  }

  function handleSpeedSet(args) {
    var raw = (args && args.multiplier !== undefined)
      ? args.multiplier
      : (args && args.scale !== undefined ? args.scale : 1.0);
    var mult = Number(raw);
    if (!isFiniteNum(mult) || mult <= 0) return errResult('invalid-multiplier');
    var clamped = Math.min(10.0, Math.max(0.1, mult));
    var prev = state.speedMultiplier;

    // Zero wrapping overhead if speed has never left 1.0x
    if (!state.speedClockInstalled && clamped === 1.0 && !state.origSceneUpdateMain) {
      return okResult({ multiplier: 1.0, previousMultiplier: prev, mode: 'noop' });
    }

    if (!state.speedClockInstalled) {
      installMonotonicSpeedClocks();
    }
    if (state.speedClock && typeof state.speedClock.reanchor === 'function') {
      state.speedClock.reanchor(clamped);
    }
    state.speedMultiplier = clamped;

    var mode = 'js-monotonic';
    if (root.SceneManager && typeof root.SceneManager.updateMain === 'function') {
      mode = 'rpgmaker-scene';
      if (clamped === 1.0) {
        if (state.origSceneUpdateMain) {
          root.SceneManager.updateMain = state.origSceneUpdateMain;
          state.origSceneUpdateMain = null;
        }
      } else {
        if (!state.origSceneUpdateMain) {
          state.origSceneUpdateMain = root.SceneManager.updateMain;
        }
        var orig = state.origSceneUpdateMain;
        var accum = 0;
        root.SceneManager.updateMain = function () {
          accum += state.speedMultiplier;
          var steps = Math.min(Math.floor(accum), 8);
          accum = Math.min(accum - steps, 8);
          if (steps <= 0) return;
          var i;
          for (i = 0; i < steps; i++) {
            orig.apply(this, arguments);
          }
        };
      }
    }

    return okResult({ multiplier: state.speedMultiplier, previousMultiplier: prev, mode: mode });
  }

  // ---- CORS/CSP-immune Translation Bridge (Node http.request or CDP Runtime.addBinding) ----
  function getTranslateSender() {
    if (typeof root.__agtNodeTranslateBatch === 'function') return root.__agtNodeTranslateBatch;
    if (typeof root.__agtTranslateBatch === 'function') return root.__agtTranslateBatch;
    return null;
  }

  function requestTranslateCallback(texts, sourceLang, targetLang, onComplete) {
    var list = [];
    var i;
    if (Array.isArray(texts)) {
      for (i = 0; i < texts.length; i++) list.push(String(texts[i]));
    }
    if (list.length === 0) {
      onComplete({ ok: true, translations: [] });
      return;
    }
    var sender = getTranslateSender();
    if (!sender) {
      onComplete({ ok: false, translations: list.slice() });
      return;
    }
    var reqId = 'tr_' + (state.translateSeq++);
    var schedTimeout = nativeSetTimeout || setTimeout;
    var cancelTimeout = nativeClearTimeout || clearTimeout;
    var timer = schedTimeout(function () {
      if (state.pendingTranslations.has(reqId)) {
        state.pendingTranslations.del(reqId);
        onComplete({ ok: false, translations: list.slice() });
      }
    }, 10000);
    state.pendingTranslations.set(reqId, { resolve: onComplete, timer: timer, origTexts: list });
    try {
      sender(JSON.stringify({
        requestId: reqId,
        texts: list,
        sourceLang: sourceLang || state.config.sourceLang,
        targetLang: targetLang || state.config.targetLang
      }));
    } catch (_) {
      cancelTimeout(timer);
      state.pendingTranslations.del(reqId);
      onComplete({ ok: false, translations: list.slice() });
    }
  }

  function requestTranslateWithStatus(texts, sourceLang, targetLang) {
    return new Promise(function (resolve) {
      requestTranslateCallback(texts, sourceLang, targetLang, resolve);
    });
  }

  function requestTranslate(texts, sourceLang, targetLang) {
    return requestTranslateWithStatus(texts, sourceLang, targetLang).then(function (r) {
      return r.translations;
    });
  }

  function resolveTranslate(requestId, translations, error) {
    var key = String(requestId || '');
    var pending = state.pendingTranslations.get(key);
    if (!pending) return;
    (nativeClearTimeout || clearTimeout)(pending.timer);
    state.pendingTranslations.del(key);
    if (!error && Array.isArray(translations) && translations.length === pending.origTexts.length) {
      pending.resolve({ ok: true, translations: translations });
    } else {
      pending.resolve({ ok: false, translations: pending.origTexts.slice() });
    }
  }

  function enqueueTranslation(text, onDone) {
    if (!state.config.translationEnabled) return;
    if (typeof text !== 'string' || !text.trim()) return;
    if (state.translationCache.has(text)) {
      if (typeof onDone === 'function') onDone(state.translationCache.get(text));
      return;
    }
    var item = state.translationQueueMap.get(text);
    if (!item) {
      item = { text: text, callbacks: [] };
      state.translationQueueMap.set(text, item);
      state.translationQueue.push(item);
    }
    if (typeof onDone === 'function') item.callbacks.push(onDone);
    if (state.translationFlushTimer === null) {
      state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
    }
  }

  function flushTranslationQueue() {
    state.translationFlushTimer = null;
    if (state.translationQueue.length === 0) return;
    var batch = state.translationQueue.splice(0, 20);
    var i, j;
    for (i = 0; i < batch.length; i++) {
      state.translationQueueMap.del(batch[i].text);
    }
    if (state.translationQueue.length > 0) {
      state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
    }
    var texts = [];
    for (i = 0; i < batch.length; i++) texts.push(batch[i].text);
    requestTranslateCallback(texts, null, null, function (res) {
      var results = res.translations;
      for (i = 0; i < batch.length; i++) {
        var translated = typeof results[i] === 'string' ? results[i] : batch[i].text;
        // Only cache confirmed translations; never poison cache on error/timeout fallback
        if (res.ok) {
          state.translationCache.set(batch[i].text, translated);
        }
        var cbs = batch[i].callbacks;
        for (j = 0; j < cbs.length; j++) {
          try {
            cbs[j](translated);
          } catch (_) {}
        }
      }
    });
  }

  function installRpgTranslationHooks() {
    if (state.rpgHooksInstalled) return;
    if (root.Window_Base && root.Window_Base.prototype &&
        typeof root.Window_Base.prototype.convertEscapeCharacters === 'function') {
      var origConvert = root.Window_Base.prototype.convertEscapeCharacters;
      root.Window_Base.prototype.convertEscapeCharacters = function (text) {
        if (!state.config.translationEnabled || state.inTranslateHook || typeof text !== 'string' || !text.trim()) {
          return origConvert.call(this, text);
        }
        if (state.translationCache.has(text)) {
          state.inTranslateHook = true;
          try {
            return origConvert.call(this, state.translationCache.get(text));
          } finally {
            state.inTranslateHook = false;
          }
        }
        enqueueTranslation(text, null);
        return origConvert.call(this, text);
      };

      if (typeof root.Window_Base.prototype.drawText === 'function') {
        var origDrawText = root.Window_Base.prototype.drawText;
        root.Window_Base.prototype.drawText = function (text) {
          if (!state.config.translationEnabled || state.inTranslateHook || typeof text !== 'string') {
            return origDrawText.apply(this, arguments);
          }
          var trimmed = text.trim();
          if (!trimmed || trimmed.length < 2 || NUMERIC_ONLY_RE.test(trimmed)) {
            return origDrawText.apply(this, arguments);
          }
          if (state.translationCache.has(text)) {
            var argsCopy = Array.prototype.slice.call(arguments);
            argsCopy[0] = state.translationCache.get(text);
            state.inTranslateHook = true;
            try {
              return origDrawText.apply(this, argsCopy);
            } finally {
              state.inTranslateHook = false;
            }
          }
          enqueueTranslation(text, null);
          return origDrawText.apply(this, arguments);
        };
      }

      state.rpgHooksInstalled = true;
    }
  }

  function ensureRpgCreateObjectsHook() {
    if (!state.rpgCreateObjectsWrapped && root.DataManager &&
        typeof root.DataManager.createGameObjects === 'function') {
      state.rpgCreateObjectsWrapped = true;
      var origCreateObjects = root.DataManager.createGameObjects;
      root.DataManager.createGameObjects = function () {
        var ret = origCreateObjects.apply(this, arguments);
        try {
          syncHooks();
          if (state.config.demosaicEnabled) {
            handleMosaicApply({ action: 'hide' });
          }
        } catch (_) {}
        return ret;
      };
    }
  }

  function translateTextNodesIn(container) {
    if (!state.config.translationEnabled || !container || typeof document === 'undefined' || !document.createTreeWalker) return;
    var walker = document.createTreeWalker(container, 4 /* NodeFilter.SHOW_TEXT */);
    var node;
    while ((node = walker.nextNode())) {
      var parent = node.parentNode;
      if (!parent) continue;
      var tag = parent.nodeName;
      if (tag === 'SCRIPT' || tag === 'STYLE' || tag === 'CODE' || tag === 'NOSCRIPT') continue;
      var raw = node.nodeValue;
      if (!raw || !raw.trim() || raw.trim().length < 2) continue;
      if (node.__agtTranslatedFor === raw) continue;
      (function (capturedNode, capturedRaw) {
        enqueueTranslation(capturedRaw, function (tr) {
          if (capturedNode.nodeValue === capturedRaw && tr !== capturedRaw) {
            capturedNode.__agtTranslatedFor = tr;
            capturedNode.nodeValue = tr;
          }
        });
      })(node, raw);
    }
  }

