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
          if (state.speedMultiplier === 1.0 &&
              (!clk.rafInitialized || (clk.rafSeenMult === 1.0 && clk.rafVirtBase === clk.rafRealBase))) {
            return origRaf.call(root, cb);
          }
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
    if (!state.speedClockInstalled && clamped === 1.0) {
      return okResult({ multiplier: 1.0, previousMultiplier: prev, mode: 'noop' });
    }

    if (!state.speedClockInstalled) {
      installMonotonicSpeedClocks();
    }
    if (state.speedClock && typeof state.speedClock.reanchor === 'function') {
      state.speedClock.reanchor(clamped);
    }
    state.speedMultiplier = clamped;

    return okResult({ multiplier: state.speedMultiplier, previousMultiplier: prev, mode: 'js-monotonic' });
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
    }, 50000);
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

  var NON_SOURCE_FOREIGN_RE = /[\u3040-\u309F\u30A0-\u30FF\u31F0-\u31FF\uFF65-\uFF9FA-Za-z\uFF21-\uFF3A\uFF41-\uFF5A\uAC00-\uD7AF\u1100-\u11FF\u3130-\u318F]/;
  var SIMPLIFIED_CN_ONLY_RE = /[请问谢译选择剧务仓库备态设继续结认删读载语简戏标题单项说错误败过这吗们为对让给还该谁样边头间时东长进爱欢买卖举捡寻丢记应许护杀变换补闭锁连贴动币经验级击闪乐]/;

  function isTargetSimplifiedChinese() {
    var tl = String(state.config.targetLang || '').trim().toLowerCase();
    if (!tl) return false;
    if (tl === 'zh-tw' || tl === 'zh_tw' || tl === 'zh-hk' || tl === 'zh_hk' ||
        tl === 'zh-hant' || strContains(tl, '繁體') || strContains(tl, '繁体')) {
      return false;
    }
    return tl === 'zh' || strStartsWith(tl, 'zh-') || strStartsWith(tl, 'zh_') ||
           strContains(tl, '中文') || strContains(tl, 'chinese');
  }

  function shouldSkipTargetLangText(trimmed) {
    if (!isTargetSimplifiedChinese()) return false;
    if (NON_SOURCE_FOREIGN_RE.test(trimmed)) return false;
    return SIMPLIFIED_CN_ONLY_RE.test(trimmed);
  }

  function flushPendingWindowRefreshes() {
    var list = state.pendingRefreshList;
    state.pendingRefreshList = [];
    state.pendingRefreshWindows = createObjSet();
    state.refreshWindowsScheduled = false;
    var i;
    for (i = 0; i < list.length; i++) {
      var win = list[i];
      try {
        if (win && !win._destroyed && !win.destroyed && typeof win.refresh === 'function') {
          win.refresh();
        }
      } catch (_) {}
    }
  }

  function scheduleWindowRefresh(win) {
    if (!win || win._destroyed || win.destroyed || typeof win.refresh !== 'function') return;
    if (!state.pendingRefreshWindows.has(win)) {
      state.pendingRefreshWindows.add(win);
      state.pendingRefreshList.push(win);
    }
    if (!state.refreshWindowsScheduled) {
      state.refreshWindowsScheduled = true;
      (nativeSetTimeout || setTimeout)(flushPendingWindowRefreshes, 0);
    }
  }

  function getWindowRefreshCallback(win) {
    if (!win || typeof win.refresh !== 'function') return null;
    var cb = state.windowRefreshCallbacks.get(win);
    if (!cb) {
      cb = function () { scheduleWindowRefresh(win); };
      state.windowRefreshCallbacks.set(win, cb);
    }
    return cb;
  }

  var MAX_TRANSLATION_QUEUE = 1024;
  var MAX_INFLIGHT_BATCHES = 4;

  function enqueueTranslation(text, onDone) {
    if (!state.config.translationEnabled) return;
    if (typeof text !== 'string' || !text.trim()) return;
    var cached = state.translationCache.get(text);
    if (cached !== undefined) {
      if (typeof onDone === 'function') onDone(cached);
      return;
    }
    var inFlight = state.translationInFlight.get(text);
    if (inFlight) {
      if (typeof onDone === 'function' && inFlight.callbacks.indexOf(onDone) === -1) {
        inFlight.callbacks.push(onDone);
      }
      return;
    }
    var retryRec = state.translationRetryAfter.get(text);
    if (retryRec && nativeDateNow() < retryRec.retryAt) {
      return;
    }
    var item = state.translationQueueMap.get(text);
    if (!item) {
      if (state.translationQueue.length >= MAX_TRANSLATION_QUEUE) {
        return;
      }
      item = { text: text, callbacks: [] };
      state.translationQueueMap.set(text, item);
      state.translationQueue.push(item);
    }
    if (typeof onDone === 'function' && item.callbacks.indexOf(onDone) === -1) {
      item.callbacks.push(onDone);
    }
    if (state.translationFlushTimer === null && state.translationInFlightBatches < MAX_INFLIGHT_BATCHES) {
      state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
    }
  }

  function flushTranslationQueue() {
    state.translationFlushTimer = null;
    if (state.translationQueue.length === 0) return;
    if (state.translationInFlightBatches >= MAX_INFLIGHT_BATCHES) return;
    var batch = state.translationQueue.splice(0, 20);
    var i, j;
    var texts = [];
    for (i = 0; i < batch.length; i++) {
      var bItem = batch[i];
      state.translationQueueMap.del(bItem.text);
      state.translationInFlight.set(bItem.text, bItem);
      texts.push(bItem.text);
    }
    state.translationInFlightBatches++;
    if (state.translationQueue.length > 0 && state.translationInFlightBatches < MAX_INFLIGHT_BATCHES) {
      state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
    }
    requestTranslateCallback(texts, null, null, function (res) {
      if (state.translationInFlightBatches > 0) state.translationInFlightBatches--;
      var results = res.translations;
      var now = nativeDateNow();
      for (i = 0; i < batch.length; i++) {
        var entry = batch[i];
        state.translationInFlight.del(entry.text);
        var translated = typeof results[i] === 'string' ? results[i] : entry.text;
        // Only cache confirmed translations; never poison cache on error/timeout fallback
        if (res.ok) {
          state.translationCache.set(entry.text, translated);
          state.translationRetryAfter.del(entry.text);
          var cbs = entry.callbacks;
          for (j = 0; j < cbs.length; j++) {
            try {
              cbs[j](translated);
            } catch (_) {}
          }
        } else {
          var prevRetry = state.translationRetryAfter.get(entry.text);
          var failures = (prevRetry ? prevRetry.failures : 0) + 1;
          var capMs = Math.min(60000, 2000 * Math.pow(2, Math.min(failures - 1, 5)));
          var halfCap = Math.floor(capMs / 2);
          var delayMs = halfCap + Math.floor(Math.random() * halfCap);
          state.translationRetryAfter.set(entry.text, {
            retryAt: now + delayMs,
            failures: failures
          });
        }
      }
      if (state.translationQueue.length > 0 &&
          state.translationInFlightBatches < MAX_INFLIGHT_BATCHES &&
          state.translationFlushTimer === null) {
        state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
      }
    });
  }

  function installRpgTranslationHooks() {
    if (state.rpgHooksInstalled) return;
    if (!root.Window_Base || !root.Window_Base.prototype) return;

    if (!state.rpgConvertHooked &&
        typeof root.Window_Base.prototype.convertEscapeCharacters === 'function') {
      var origConvert = root.Window_Base.prototype.convertEscapeCharacters;
      root.Window_Base.prototype.convertEscapeCharacters = function (text) {
        if (!state.config.translationEnabled || state.inTranslateHook || typeof text !== 'string') {
          return origConvert.call(this, text);
        }
        var trimmed = text.trim();
        if (!trimmed) {
          return origConvert.call(this, text);
        }
        var cached = state.translationCache.get(text);
        if (cached !== undefined) {
          state.inTranslateHook = true;
          try {
            return origConvert.call(this, cached);
          } finally {
            state.inTranslateHook = false;
          }
        }
        if (!shouldSkipTargetLangText(trimmed)) {
          enqueueTranslation(text, getWindowRefreshCallback(this));
        }
        return origConvert.call(this, text);
      };
      state.rpgConvertHooked = true;
    }

    if (!state.rpgDrawTextHooked &&
        typeof root.Window_Base.prototype.drawText === 'function') {
      var origDrawText = root.Window_Base.prototype.drawText;
      root.Window_Base.prototype.drawText = function (text, x, y, maxWidth, align) {
        if (!state.config.translationEnabled || state.inTranslateHook || typeof text !== 'string') {
          return origDrawText.apply(this, arguments);
        }
        var trimmed = text.trim();
        if (!trimmed || trimmed.length < 2 || NUMERIC_ONLY_RE.test(trimmed) || shouldSkipTargetLangText(trimmed)) {
          return origDrawText.apply(this, arguments);
        }
        var cached = state.translationCache.get(trimmed);
        if (cached !== undefined) {
          var mapped = (text === trimmed) ? cached : text.replace(trimmed, cached);
          state.inTranslateHook = true;
          try {
            if (arguments.length <= 5) {
              switch (arguments.length) {
                case 1: return origDrawText.call(this, mapped);
                case 2: return origDrawText.call(this, mapped, x);
                case 3: return origDrawText.call(this, mapped, x, y);
                case 4: return origDrawText.call(this, mapped, x, y, maxWidth);
                default: return origDrawText.call(this, mapped, x, y, maxWidth, align);
              }
            }
            var argsCopy = new Array(arguments.length);
            var i;
            argsCopy[0] = mapped;
            for (i = 1; i < arguments.length; i++) argsCopy[i] = arguments[i];
            return origDrawText.apply(this, argsCopy);
          } finally {
            state.inTranslateHook = false;
          }
        }
        enqueueTranslation(trimmed, getWindowRefreshCallback(this));
        return origDrawText.apply(this, arguments);
      };
      state.rpgDrawTextHooked = true;
    }

    state.rpgHooksInstalled = state.rpgConvertHooked || state.rpgDrawTextHooked;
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

