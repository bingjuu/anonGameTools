// anonGameTools Web Bridge Runtime (Strict ES5, Chromium 41 / NW.js 0.12 -> 0.8x+, Apache-2.0)
// Single source of truth embedded into WebCdpBridge & NwjsPluginBridge via CMake.
(function () {
  'use strict';

  var root = typeof window !== 'undefined'
    ? window
    : (typeof self !== 'undefined' ? self : (typeof global !== 'undefined' ? global : this));
  var bootCfg = root.__agtBootstrapConfig || {};
  // Capture unscaled host timers before speed.set can wrap root.setTimeout / root.clearTimeout
  var nativeSetTimeout = typeof root.setTimeout === 'function' ? root.setTimeout.bind(root) : null;
  var nativeClearTimeout = typeof root.clearTimeout === 'function' ? root.clearTimeout.bind(root) : null;
  var nativeDateNow = (root.Date && typeof root.Date.now === 'function')
    ? root.Date.now.bind(root.Date)
    : function () { return new Date().getTime(); };

  if (root.__agtRuntimeInstalled) {
    if (typeof root.__agtUpdateConfig === 'function') {
      root.__agtUpdateConfig(bootCfg);
    }
    return;
  }

  // ---- Strict ES5 Helpers ----
  function isFiniteNum(v) {
    return typeof v === 'number' && isFinite(v);
  }

  function isIntegerNum(v) {
    return typeof v === 'number' && isFinite(v) && Math.floor(v) === v;
  }

  function isNaNNum(v) {
    return typeof v === 'number' && v !== v;
  }

  function strStartsWith(s, prefix) {
    return s.indexOf(prefix) === 0;
  }

  function strContains(s, sub) {
    return s.indexOf(sub) !== -1;
  }

  function extendObj(target, src) {
    if (!target || typeof target !== 'object' || !src || typeof src !== 'object') return target;
    var ks = Object.keys(src);
    var i;
    for (i = 0; i < ks.length; i++) {
      target[ks[i]] = src[ks[i]];
    }
    return target;
  }

  function createStrMap(maxEntries) {
    var cap = (typeof maxEntries === 'number' && maxEntries > 0) ? Math.floor(maxEntries) : 0;
    var map = Object.create(null);
    var head = null;
    var tail = null;
    var count = 0;

    function unlink(node) {
      if (node.prev) node.prev.next = node.next;
      else head = node.next;
      if (node.next) node.next.prev = node.prev;
      else tail = node.prev;
      node.prev = null;
      node.next = null;
    }

    function appendTail(node) {
      node.prev = tail;
      node.next = null;
      if (tail) tail.next = node;
      else head = node;
      tail = node;
    }

    return {
      has: function (k) {
        return Object.prototype.hasOwnProperty.call(map, String(k));
      },
      get: function (k) {
        var sk = String(k);
        if (!Object.prototype.hasOwnProperty.call(map, sk)) return undefined;
        var node = map[sk];
        if (cap > 0 && node !== tail) {
          unlink(node);
          appendTail(node);
        }
        return node.value;
      },
      set: function (k, v) {
        var sk = String(k);
        if (Object.prototype.hasOwnProperty.call(map, sk)) {
          var existing = map[sk];
          existing.value = v;
          if (cap > 0 && existing !== tail) {
            unlink(existing);
            appendTail(existing);
          }
          return;
        }
        if (cap > 0) {
          while (count >= cap && head) {
            var oldest = head;
            unlink(oldest);
            delete map[oldest.key];
            count--;
          }
        }
        var node = { key: sk, value: v, prev: null, next: null };
        map[sk] = node;
        appendTail(node);
        count++;
      },
      del: function (k) {
        var sk = String(k);
        if (!Object.prototype.hasOwnProperty.call(map, sk)) return false;
        var node = map[sk];
        unlink(node);
        delete map[sk];
        count--;
        return true;
      },
      clear: function () {
        map = Object.create(null);
        head = null;
        tail = null;
        count = 0;
      },
      keys: function () {
        var out = [];
        var cur = head;
        while (cur) {
          out.push(cur.key);
          cur = cur.next;
        }
        return out;
      },
      values: function () {
        var out = [];
        var cur = head;
        while (cur) {
          out.push(cur.value);
          cur = cur.next;
        }
        return out;
      },
      entries: function () {
        var out = [];
        var cur = head;
        while (cur) {
          out.push([cur.key, cur.value]);
          cur = cur.next;
        }
        return out;
      },
      size: function () {
        return count;
      }
    };
  }

  function createStrSet(initialArr) {
    var data = Object.create(null);
    var list = [];
    var s = {
      has: function (v) {
        return Object.prototype.hasOwnProperty.call(data, String(v));
      },
      add: function (v) {
        var sv = String(v);
        if (!Object.prototype.hasOwnProperty.call(data, sv)) {
          data[sv] = true;
          list.push(sv);
        }
      },
      values: function () {
        return list.slice();
      },
      size: function () {
        return list.length;
      }
    };
    if (Array.isArray(initialArr)) {
      var i;
      for (i = 0; i < initialArr.length; i++) {
        s.add(initialArr[i]);
      }
    }
    return s;
  }

  var nextObjId = 1;
  var OID_PROP = '__agt_oid';

  function isRefObj(obj) {
    return !!obj && (typeof obj === 'object' || typeof obj === 'function');
  }

  function getObjId(obj) {
    if (!isRefObj(obj)) return 0;
    if (Object.prototype.hasOwnProperty.call(obj, OID_PROP)) {
      return obj[OID_PROP];
    }
    return 0;
  }

  function ensureObjId(obj) {
    if (!isRefObj(obj)) return 0;
    if (Object.prototype.hasOwnProperty.call(obj, OID_PROP)) {
      return obj[OID_PROP];
    }
    var id = nextObjId++;
    try {
      Object.defineProperty(obj, OID_PROP, {
        value: id,
        enumerable: false,
        configurable: true
      });
      if (Object.prototype.hasOwnProperty.call(obj, OID_PROP) && obj[OID_PROP] === id) {
        return id;
      }
    } catch (_) {}
    return 0;
  }

  function createObjSet() {
    var WeakSetCtor = (typeof WeakSet === 'function') ? WeakSet : null;
    if (WeakSetCtor) {
      var ws = new WeakSetCtor();
      return {
        has: function (obj) {
          return isRefObj(obj) ? ws.has(obj) : false;
        },
        add: function (obj) {
          if (isRefObj(obj)) ws.add(obj);
        },
        del: function (obj) {
          if (isRefObj(obj)) ws['delete'](obj);
        }
      };
    }
    var byId = Object.create(null);
    var fallback = [];
    return {
      has: function (obj) {
        if (!isRefObj(obj)) return false;
        var id = getObjId(obj);
        if (id) return !!byId[id];
        return fallback.indexOf(obj) !== -1;
      },
      add: function (obj) {
        if (!isRefObj(obj)) return;
        var id = ensureObjId(obj);
        if (id) {
          byId[id] = true;
          return;
        }
        if (fallback.indexOf(obj) === -1) fallback.push(obj);
      },
      del: function (obj) {
        if (!isRefObj(obj)) return;
        var id = getObjId(obj);
        if (id) {
          delete byId[id];
          return;
        }
        var idx = fallback.indexOf(obj);
        if (idx !== -1) fallback.splice(idx, 1);
      }
    };
  }

  function createObjMap() {
    var WeakMapCtor = (typeof WeakMap === 'function') ? WeakMap : null;
    if (WeakMapCtor) {
      var wm = new WeakMapCtor();
      return {
        get: function (obj) {
          return isRefObj(obj) ? wm.get(obj) : undefined;
        },
        set: function (obj, val) {
          if (isRefObj(obj)) wm.set(obj, val);
        }
      };
    }
    var byId = Object.create(null);
    var fk = [];
    var fv = [];
    return {
      get: function (obj) {
        if (!isRefObj(obj)) return undefined;
        var id = getObjId(obj);
        if (id) return Object.prototype.hasOwnProperty.call(byId, id) ? byId[id] : undefined;
        var idx = fk.indexOf(obj);
        return idx !== -1 ? fv[idx] : undefined;
      },
      set: function (obj, val) {
        if (!isRefObj(obj)) return;
        var id = ensureObjId(obj);
        if (id) {
          byId[id] = val;
          return;
        }
        var idx = fk.indexOf(obj);
        if (idx !== -1) {
          fv[idx] = val;
        } else {
          fk.push(obj);
          fv.push(val);
        }
      }
    };
  }

  var state = {
    config: {
      engineHint: String(bootCfg.engineHint || ''),
      translationEnabled: !!bootCfg.translationEnabled,
      demosaicEnabled: !!bootCfg.demosaicEnabled,
      sourceLang: String(bootCfg.sourceLang || 'auto'),
      targetLang: String(bootCfg.targetLang || '')
    },
    freezes: createStrMap(), // path -> { value }
    freezeTimer: null,
    searchSeq: 1,
    searchSessions: createStrMap(), // searchId -> string[]
    mosaicSeq: 1,
    mosaicEntries: createStrMap(), // id -> entry
    mosaicTargetMap: createObjMap(), // targetObj -> id
    mosaicKeyMap: createStrMap(), // stableKey -> id
    mosaicSwitchUndo: createStrMap(), // String(switchId) -> { id, orig }
    mosaicPictureUndo: createStrMap(), // String(pictureId) -> { id, targetRef, opacity }
    mosaicCleanDom: createObjSet(), // already-inspected non-mosaic DOM nodes (WeakSet when available)
    mosaicDomInitialized: false,
    mosaicDirtyDomSet: createObjSet(),
    mosaicDirtyDomQueue: [],
    mosaicDirtyDomHead: 0,
    mosaicDomObserver: null,
    speedMultiplier: 1.0,
    speedClockInstalled: false,
    speedClock: null,
    translateSeq: 1,
    pendingTranslations: createStrMap(), // reqId -> { resolve, timer, origTexts }
    translationCache: createStrMap(32768), // src -> dst (O(1) bounded LRU)
    translationQueue: [], // { text, callbacks[] }
    translationQueueMap: createStrMap(), // text -> queueItem
    translationInFlight: createStrMap(2048), // text -> { text, callbacks[] }
    translationInFlightBatches: 0,
    translationRetryAfter: createStrMap(2048), // text -> { retryAt, failures }
    pendingRefreshWindows: createObjSet(), // coalesced Window_Base instances awaiting refresh
    pendingRefreshList: [],
    refreshWindowsScheduled: false,
    windowRefreshCallbacks: createObjMap(), // win -> stable refresh scheduler callback
    translationFlushTimer: null,
    inTranslateHook: false,
    rpgHooksInstalled: false,
    rpgConvertHooked: false,
    rpgDrawTextHooked: false,
    rpgCreateObjectsWrapped: false,
    domObserver: null
  };

  // Built-in browser/JS globals skipped during generic-web scans
  var SKIP_GLOBALS = createStrSet([
    'window', 'self', 'globalThis', 'document', 'location', 'history', 'navigator',
    'screen', 'performance', 'console', 'localStorage', 'sessionStorage', 'indexedDB',
    'caches', 'crypto', 'frames', 'parent', 'top', 'opener', 'external', 'chrome',
    'visualViewport', 'customElements', 'styleMedia', 'speechSynthesis', 'clientInformation',
    'menubar', 'personalbar', 'scrollbars', 'statusbar', 'toolbar', 'locationbar',
    'innerWidth', 'innerHeight', 'outerWidth', 'outerHeight', 'scrollX', 'scrollY',
    'pageXOffset', 'pageYOffset', 'screenX', 'screenY', 'screenLeft', 'screenTop',
    'devicePixelRatio', 'length', 'closed', 'name', 'status', 'origin', 'isSecureContext',
    'crossOriginIsolated', 'Math', 'JSON', 'Date', 'Object', 'Array', 'Map', 'Set',
    'WeakMap', 'WeakSet', 'Promise', 'RegExp', 'Error', 'TypeError', 'Number', 'String',
    'Boolean', 'Symbol', 'BigInt', 'Function', 'Reflect', 'Proxy', 'Intl', 'WebAssembly',
    'undefined', 'NaN', 'Infinity', 'process', 'Buffer', 'global', 'nw', 'require'
  ]);

  var STAT_SYNONYMS = [
    ['gold', 'money', 'coin', 'coins', 'yen', 'cash', 'currency', 'okane', 'kane', '所持金', '金钱', '金币', '钱', '資金', 'お金'],
    ['hp', 'health', 'life', 'vitality', 'tairyoku', '体力', '生命', '血量', '生命值'],
    ['mp', 'mana', 'sp', 'magic', 'maryoku', '魔力', '蓝量', '魔法值'],
    ['exp', 'xp', 'experience', 'keiken', '经验', '经验值', '経験', '経験値'],
    ['level', 'lv', 'lvl', 'rank', '等级', 'レベル'],
    ['atk', 'attack', 'str', 'strength', 'power', '攻击', '攻击力', '攻撃'],
    ['def', 'defense', 'vit', 'armor', '防御', '防御力', '守備'],
    ['agi', 'agility', 'speed', 'dex', '敏捷', '速度'],
    ['stamina', 'energy', 'fatigue', 'tiredness', '精力', '耐力', '疲劳'],
    ['stress', 'trauma', 'pain', 'arousal', 'purity', 'lewd', 'corrupt', 'corruption', '压力', '创伤', '纯洁', '淫乱', '堕落'],
    ['affection', 'love', 'trust', 'favor', 'likability', 'intimacy', 'koukando', '好感', '好感度', '亲密', '亲密度', '恋愛'],
    ['day', 'days', 'time', 'hour', 'turn', 'turns', 'date', '天数', '日期', '时间', '回合'],
    ['score', 'point', 'points', 'pts', '分数', '积分', '点数']
  ];

  var MOSAIC_STRONG_RE = /mosaic|mozaic|censor|uncensor|decensor|demosaic|モザイク|無修正|无修正|馬賽克|马赛克|去码|去马|无码/i;
  var UI_BLUR_NOISE_RE = /dialogue_blur|dialog_blur|bg_blur|background_blur|ui_blur|menu_blur|screen_blur|fade_blur|motion_blur|背景ぼかし|shop背景/i;
  var MOSAIC_RE = /mosaic|mozaic|censor(?:ed)?_blur|censor|uncensor|decensor|demosaic|pixelat|blurfilter|モザイク|無修正|无修正|局部修正|局部ぼかし|ぼかし|馬賽克|马赛克|去码|去马|无码|反和谐|圣光|聖光|黒海苔|白消し/i;
  var UNCENSOR_POSITIVE_RE = /uncensor|decensor|demosaic|no[\s_-]?mosaic|no[\s_-]?censor|(?:mosaic|mozaic|censor)[\s_-]?(?:off|disabled?|cut|remove)|(?:disable|remove|cut)[\s_-]?(?:mosaic|mozaic|censor)|(?:^|[\s_-])(?:cut|remove|disable)(?:$|[\s_-])|無修正|无修正|无码|去码|去马|反和谐|緩和|缓解|薄く|無し|カット|(?:モザイク|马赛克|馬賽克)[\s_-]?(?:off|なし|無し|無|消|切|オフ|解除|除去|無効|カット|緩和|缓解|薄く|cut|remove|disable)/i;
  var FILTER_MOSAIC_RE = /pixelat|mosaic|mozaic|censor|blur/i;
  var NUMERIC_ONLY_RE = /^[\d\s.,:%\/+\-()]+$/;

  function isMosaicMatch(text) {
    var s = String(text || '');
    if (!s) return false;
    if (UI_BLUR_NOISE_RE.test(s) && !MOSAIC_STRONG_RE.test(s)) return false;
    return MOSAIC_RE.test(s);
  }

  function detectAdapter() {
    if ((root.$gameParty && root.$gameVariables) ||
        (root.SceneManager && root.DataManager && root.Window_Base)) {
      return 'rpgmaker';
    }
    if (root.SugarCube && root.SugarCube.State) return 'sugarcube';
    if (root.TYRANO && root.TYRANO.kag) return 'tyrano';
    return 'generic-web';
  }

  function okResult(result) {
    return { protocolVersion: '2', ok: true, state: 'executed', result: result };
  }

  function errResult(error) {
    return { protocolVersion: '2', ok: false, state: 'error', error: String(error || 'unknown-error') };
  }

  function isPrimitive(v) {
    var t = typeof v;
    return v === null || t === 'number' || t === 'string' || t === 'boolean';
  }

  function safeValueSummary(v) {
    if (v === null) return null;
    var t = typeof v;
    if (t === 'number') return isFiniteNum(v) ? v : String(v);
    if (t === 'boolean') return v;
    if (t === 'string') return v.length > 200 ? v.slice(0, 200) + '...' : v;
    if (Array.isArray(v)) return '[Array(' + v.length + ')]';
    if (t === 'object') {
      var ctor = v.constructor && v.constructor.name ? v.constructor.name : 'Object';
      return '[' + ctor + ']';
    }
    return '[' + t + ']';
  }

  // Parse path like "$gameActors._data[1]._hp" or "SugarCube.State.variables[\"money\"]"
  function parsePath(pathStr) {
    if (typeof pathStr !== 'string' || !pathStr.trim()) return [];
    var s = pathStr.trim();
    if (strStartsWith(s, 'window.')) s = s.slice(7);
    else if (strStartsWith(s, 'globalThis.')) s = s.slice(11);

    var segments = [];
    var i = 0;
    while (i < s.length) {
      if (s.charAt(i) === '.') {
        i++;
        continue;
      }
      if (s.charAt(i) === '[') {
        i++;
        if (s.charAt(i) === '"' || s.charAt(i) === "'") {
          var quote = s.charAt(i++);
          var key = '';
          while (i < s.length && s.charAt(i) !== quote) {
            if (s.charAt(i) === '\\' && i + 1 < s.length) {
              i++;
            }
            key += s.charAt(i++);
          }
          if (s.charAt(i) === quote) i++;
          if (s.charAt(i) === ']') i++;
          segments.push(key);
        } else {
          var idx = '';
          while (i < s.length && s.charAt(i) !== ']') {
            idx += s.charAt(i++);
          }
          if (s.charAt(i) === ']') i++;
          var trimmed = idx.trim();
          var num = Number(trimmed);
          segments.push(isIntegerNum(num) && String(num) === trimmed ? num : trimmed);
        }
      } else {
        var ident = '';
        while (i < s.length && s.charAt(i) !== '.' && s.charAt(i) !== '[') {
          ident += s.charAt(i++);
        }
        if (ident) segments.push(ident);
      }
    }
    return segments;
  }

  function resolveParentBySegs(segs) {
    if (!segs || segs.length === 0) return { ok: false, error: 'empty-path' };
    var cur = root;
    var i;
    for (i = 0; i < segs.length - 1; i++) {
      if (cur === null || cur === undefined) {
        return { ok: false, error: 'null-parent-at-' + String(segs[i]) };
      }
      cur = cur[segs[i]];
    }
    if (cur === null || cur === undefined) {
      return { ok: false, error: 'null-parent' };
    }
    return { ok: true, parent: cur, key: segs[segs.length - 1], segs: segs };
  }

  function resolveParent(pathStr) {
    return resolveParentBySegs(parsePath(pathStr));
  }

  function readByPath(pathStr) {
    var r = resolveParent(pathStr);
    if (!r.ok) return { exists: false, error: r.error };
    var exists = (typeof r.parent === 'object' || typeof r.parent === 'function')
      ? (r.key in r.parent || r.parent[r.key] !== undefined)
      : false;
    var value = r.parent[r.key];
    return { exists: exists, value: value, type: value === null ? 'null' : typeof value };
  }

  function coerceValue(currentVal, newVal) {
    if (typeof currentVal === 'number' && typeof newVal === 'string' && newVal.trim() !== '') {
      var n = Number(newVal);
      if (isFiniteNum(n)) return n;
    }
    if (typeof currentVal === 'boolean' && typeof newVal === 'string') {
      var low = newVal.trim().toLowerCase();
      if (low === 'true' || low === '1') return true;
      if (low === 'false' || low === '0') return false;
    }
    return newVal;
  }

  function writeBySegs(segs, rawValue, opts) {
    var r = resolveParentBySegs(segs);
    if (!r.ok) return { ok: false, error: r.error };

    var prev = r.parent[r.key];
    var next = coerceValue(prev, rawValue);
    var segsRef = r.segs;

    // Adapter-aware setters so games refresh internal dirty state cleanly
    if (segsRef.length === 3 && segsRef[0] === '$gameVariables' && segsRef[1] === '_data' &&
        root.$gameVariables && typeof root.$gameVariables.setValue === 'function') {
      root.$gameVariables.setValue(Number(segsRef[2]), next);
    } else if (segsRef.length === 3 && segsRef[0] === '$gameSwitches' && segsRef[1] === '_data' &&
        root.$gameSwitches && typeof root.$gameSwitches.setValue === 'function') {
      root.$gameSwitches.setValue(Number(segsRef[2]), !!next);
    } else {
      r.parent[r.key] = next;
    }

    // SugarCube UI refresh
    if (segsRef[0] === 'SugarCube' && root.SugarCube) {
      try {
        if (root.SugarCube.UIBar && typeof root.SugarCube.UIBar.update === 'function') {
          root.SugarCube.UIBar.update();
        }
        if (opts && opts.refresh === true && root.SugarCube.Engine && typeof root.SugarCube.Engine.show === 'function') {
          root.SugarCube.Engine.show();
        }
      } catch (_) {}
    }

    var readback = r.parent[r.key];
    return {
      ok: true,
      previousValue: safeValueSummary(prev),
      value: safeValueSummary(readback),
      verified: readback === next || (isNaNNum(readback) && isNaNNum(next))
    };
  }

  function writeByPath(pathStr, rawValue, opts) {
    return writeBySegs(parsePath(pathStr), rawValue, opts);
  }

  function ensureFreezeTimer() {
    if (state.freezes.size() === 0) {
      if (state.freezeTimer !== null) {
        clearInterval(state.freezeTimer);
        state.freezeTimer = null;
      }
      return;
    }
    if (state.freezeTimer === null) {
      state.freezeTimer = setInterval(function () {
        var entries = state.freezes.values();
        var i;
        for (i = 0; i < entries.length; i++) {
          try {
            writeBySegs(entries[i].segs, entries[i].value, { refresh: false });
          } catch (_) {}
        }
      }, 100);
    }
  }

  function setFreeze(path, value) {
    state.freezes.set(path, { value: value, segs: parsePath(path) });
    ensureFreezeTimer();
  }

  function removeFreeze(path) {
    state.freezes.del(path);
    ensureFreezeTimer();
  }

  function clearAllFreezes() {
    state.freezes.clear();
    ensureFreezeTimer();
  }

