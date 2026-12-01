// anonGameTools Web CDP Bridge Runtime (ES2020, Apache-2.0)
// Single source of truth embedded into WebCdpBridge via CMake.
(function () {
  'use strict';

  const root = typeof window !== 'undefined' ? window : globalThis;
  const bootCfg = root.__agtBootstrapConfig || {};
  // Capture unscaled host timers before speed.set can wrap root.setTimeout / root.clearTimeout
  const nativeSetTimeout = typeof root.setTimeout === 'function' ? root.setTimeout.bind(root) : null;
  const nativeClearTimeout = typeof root.clearTimeout === 'function' ? root.clearTimeout.bind(root) : null;

  if (root.__agtRuntimeInstalled) {
    if (typeof root.__agtUpdateConfig === 'function') {
      root.__agtUpdateConfig(bootCfg);
    }
    return;
  }

  const state = {
    config: {
      engineHint: String(bootCfg.engineHint || ''),
      translationEnabled: !!bootCfg.translationEnabled,
      demosaicEnabled: !!bootCfg.demosaicEnabled,
      sourceLang: String(bootCfg.sourceLang || 'auto'),
      targetLang: String(bootCfg.targetLang || 'zh')
    },
    freezes: new Map(), // path -> { value }
    freezeTimer: null,
    searchSeq: 1,
    searchSessions: new Map(), // searchId -> string[]
    mosaicSeq: 1,
    mosaicEntries: new Map(), // id -> entry
    mosaicTargetMap: new WeakMap(), // targetObj -> id
    mosaicKeyMap: new Map(), // stableKey -> id
    mosaicSwitchUndo: new Map(), // switchId -> originalBool
    mosaicPictureUndo: new Map(), // pictureId -> originalOpacity
    speedMultiplier: 1.0,
    origSceneUpdateMain: null,
    speedClockInstalled: false,
    speedClock: null,
    translateSeq: 1,
    pendingTranslations: new Map(), // reqId -> { resolve, timer, origTexts }
    translationCache: new Map(), // src -> dst
    translationQueue: [], // { text, callbacks[] }
    translationQueueMap: new Map(), // text -> queueItem
    translationFlushTimer: null,
    inTranslateHook: false,
    rpgHooksInstalled: false,
    domObserver: null
  };

  // Built-in browser/JS globals skipped during generic-web scans
  const SKIP_GLOBALS = new Set([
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
    'undefined', 'NaN', 'Infinity', 'process', 'Buffer', 'global'
  ]);

  const STAT_SYNONYMS = [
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

  const MOSAIC_STRONG_RE = /mosaic|mozaic|censor|uncensor|decensor|demosaic|モザイク|無修正|无修正|馬賽克|马赛克|去码|去马|无码/i;
  const UI_BLUR_NOISE_RE = /dialogue_blur|dialog_blur|bg_blur|background_blur|ui_blur|menu_blur|screen_blur|fade_blur|motion_blur|背景ぼかし|shop背景/i;
  const MOSAIC_RE = /mosaic|mozaic|censor(?:ed)?_blur|censor|uncensor|decensor|demosaic|pixelat|blurfilter|モザイク|無修正|无修正|局部修正|局部ぼかし|ぼかし|馬賽克|马赛克|去码|去马|无码|反和谐|圣光|聖光|黒海苔|白消し/i;
  const UNCENSOR_POSITIVE_RE = /uncensor|decensor|demosaic|no[\s_-]?mosaic|no[\s_-]?censor|(?:mosaic|mozaic|censor)[\s_-]?(?:off|disabled?|cut|remove)|(?:disable|remove|cut)[\s_-]?(?:mosaic|mozaic|censor)|(?:^|[\s_-])(?:cut|remove|disable)(?:$|[\s_-])|無修正|无修正|无码|去码|去马|反和谐|緩和|缓解|薄く|無し|カット|(?:モザイク|马赛克|馬賽克)[\s_-]?(?:off|なし|無し|無|消|切|オフ|解除|除去|無効|カット|緩和|缓解|薄く|cut|remove|disable)/i;
  const FILTER_MOSAIC_RE = /pixelat|mosaic|mozaic|censor|blur/i;

  function isMosaicMatch(text) {
    const s = String(text || '');
    if (!s) return false;
    if (UI_BLUR_NOISE_RE.test(s) && !MOSAIC_STRONG_RE.test(s)) return false;
    return MOSAIC_RE.test(s);
  }

  function detectAdapter() {
    if (root.$gameParty && root.$gameVariables) return 'rpgmaker';
    if (root.SugarCube && root.SugarCube.State) return 'sugarcube';
    if (root.TYRANO && root.TYRANO.kag) return 'tyrano';
    return 'generic-web';
  }

  function okResult(result) {
    return { ok: true, state: 'executed', result };
  }

  function errResult(error) {
    return { ok: false, state: 'error', error: String(error || 'unknown-error') };
  }

  function isPrimitive(v) {
    const t = typeof v;
    return v === null || t === 'number' || t === 'string' || t === 'boolean';
  }

  function safeValueSummary(v) {
    if (v === null) return null;
    const t = typeof v;
    if (t === 'number') return Number.isFinite(v) ? v : String(v);
    if (t === 'boolean') return v;
    if (t === 'string') return v.length > 200 ? v.slice(0, 200) + '...' : v;
    if (Array.isArray(v)) return '[Array(' + v.length + ')]';
    if (t === 'object') {
      const ctor = v.constructor && v.constructor.name ? v.constructor.name : 'Object';
      return '[' + ctor + ']';
    }
    return '[' + t + ']';
  }

  // Parse path like "$gameActors._data[1]._hp" or "SugarCube.State.variables[\"money\"]"
  function parsePath(pathStr) {
    if (typeof pathStr !== 'string' || !pathStr.trim()) return [];
    let s = pathStr.trim();
    if (s.startsWith('window.')) s = s.slice(7);
    else if (s.startsWith('globalThis.')) s = s.slice(11);

    const segments = [];
    let i = 0;
    while (i < s.length) {
      if (s[i] === '.') {
        i++;
        continue;
      }
      if (s[i] === '[') {
        i++;
        if (s[i] === '"' || s[i] === "'") {
          const quote = s[i++];
          let key = '';
          while (i < s.length && s[i] !== quote) {
            if (s[i] === '\\' && i + 1 < s.length) {
              i++;
            }
            key += s[i++];
          }
          if (s[i] === quote) i++;
          if (s[i] === ']') i++;
          segments.push(key);
        } else {
          let idx = '';
          while (i < s.length && s[i] !== ']') {
            idx += s[i++];
          }
          if (s[i] === ']') i++;
          const trimmed = idx.trim();
          const num = Number(trimmed);
          segments.push(Number.isInteger(num) && String(num) === trimmed ? num : trimmed);
        }
      } else {
        let ident = '';
        while (i < s.length && s[i] !== '.' && s[i] !== '[') {
          ident += s[i++];
        }
        if (ident) segments.push(ident);
      }
    }
    return segments;
  }

  function resolveParent(pathStr) {
    const segs = parsePath(pathStr);
    if (segs.length === 0) return { ok: false, error: 'empty-path' };
    let cur = root;
    for (let i = 0; i < segs.length - 1; i++) {
      if (cur === null || cur === undefined) {
        return { ok: false, error: 'null-parent-at-' + String(segs[i]) };
      }
      cur = cur[segs[i]];
    }
    if (cur === null || cur === undefined) {
      return { ok: false, error: 'null-parent' };
    }
    return { ok: true, parent: cur, key: segs[segs.length - 1], segs };
  }

  function readByPath(pathStr) {
    const r = resolveParent(pathStr);
    if (!r.ok) return { exists: false, error: r.error };
    const exists = (typeof r.parent === 'object' || typeof r.parent === 'function')
      ? (r.key in r.parent || r.parent[r.key] !== undefined)
      : false;
    const value = r.parent[r.key];
    return { exists, value, type: value === null ? 'null' : typeof value };
  }

  function coerceValue(currentVal, newVal) {
    if (typeof currentVal === 'number' && typeof newVal === 'string' && newVal.trim() !== '') {
      const n = Number(newVal);
      if (Number.isFinite(n)) return n;
    }
    if (typeof currentVal === 'boolean' && typeof newVal === 'string') {
      const low = newVal.trim().toLowerCase();
      if (low === 'true' || low === '1') return true;
      if (low === 'false' || low === '0') return false;
    }
    return newVal;
  }

  function writeByPath(pathStr, rawValue, opts) {
    const r = resolveParent(pathStr);
    if (!r.ok) return { ok: false, error: r.error };

    const prev = r.parent[r.key];
    const next = coerceValue(prev, rawValue);
    const segs = r.segs;

    // Adapter-aware setters so games refresh internal dirty state cleanly
    if (segs.length === 3 && segs[0] === '$gameVariables' && segs[1] === '_data' &&
        root.$gameVariables && typeof root.$gameVariables.setValue === 'function') {
      root.$gameVariables.setValue(Number(segs[2]), next);
    } else if (segs.length === 3 && segs[0] === '$gameSwitches' && segs[1] === '_data' &&
        root.$gameSwitches && typeof root.$gameSwitches.setValue === 'function') {
      root.$gameSwitches.setValue(Number(segs[2]), !!next);
    } else {
      r.parent[r.key] = next;
    }

    // SugarCube UI refresh
    if (segs[0] === 'SugarCube' && root.SugarCube) {
      try {
        if (root.SugarCube.UIBar && typeof root.SugarCube.UIBar.update === 'function') {
          root.SugarCube.UIBar.update();
        }
        if (opts && opts.refresh === true && root.SugarCube.Engine && typeof root.SugarCube.Engine.show === 'function') {
          root.SugarCube.Engine.show();
        }
      } catch (_) {}
    }

    const readback = r.parent[r.key];
    return {
      ok: true,
      previousValue: safeValueSummary(prev),
      value: safeValueSummary(readback),
      verified: readback === next || (Number.isNaN(readback) && Number.isNaN(next))
    };
  }

  function ensureFreezeTimer() {
    if (state.freezes.size === 0) {
      if (state.freezeTimer !== null) {
        clearInterval(state.freezeTimer);
        state.freezeTimer = null;
      }
      return;
    }
    if (state.freezeTimer === null) {
      state.freezeTimer = setInterval(() => {
        for (const [path, entry] of state.freezes.entries()) {
          try {
            writeByPath(path, entry.value, { refresh: false });
          } catch (_) {}
        }
      }, 100);
    }
  }

  function setFreeze(path, value) {
    state.freezes.set(path, { value });
    ensureFreezeTimer();
  }

  function removeFreeze(path) {
    state.freezes.delete(path);
    ensureFreezeTimer();
  }

  function clearAllFreezes() {
    state.freezes.clear();
    ensureFreezeTimer();
  }

  function expandQueryTokens(query) {
    const q = String(query || '').trim().toLowerCase();
    const tokens = new Set();
    if (!q) return tokens;
    tokens.add(q);
    for (const part of q.split(/[\s,;|/]+/)) {
      if (part) tokens.add(part);
    }
    for (const group of STAT_SYNONYMS) {
      let matched = false;
      for (const word of group) {
        const low = word.toLowerCase();
        if (q === low || q.includes(low) || tokens.has(low)) {
          matched = true;
          break;
        }
      }
      if (matched) {
        for (const word of group) tokens.add(word.toLowerCase());
      }
    }
    return tokens;
  }

  function matchesTokens(label, tokens) {
    if (tokens.size === 0) return true;
    const low = String(label || '').toLowerCase();
    if (!low) return false;
    for (const tok of tokens) {
      if (low.includes(tok)) return true;
    }
    return false;
  }

  function formatPath(base, key) {
    if (typeof key === 'number' || /^\d+$/.test(String(key))) {
      return base + '[' + key + ']';
    }
    if (/^[A-Za-z_$][A-Za-z0-9_$]*$/.test(String(key))) {
      return base ? (base + '.' + key) : String(key);
    }
    return base + '[' + JSON.stringify(String(key)) + ']';
  }

  function walkObjectPrimitives(obj, basePath, maxDepth, maxItems, visitor, visited, depth) {
    if (!obj || typeof obj !== 'object') return;
    if (depth > maxDepth) return;
    if (visited.has(obj)) return;
    visited.add(obj);

    let keys;
    try {
      keys = Object.keys(obj);
    } catch (_) {
      return;
    }
    for (let i = 0; i < keys.length; i++) {
      if (visitor.count >= maxItems) return;
      const k = keys[i];
      if (k.startsWith('__agt')) continue;
      let v;
      try {
        v = obj[k];
      } catch (_) {
        continue;
      }
      if (v === undefined || typeof v === 'function') continue;
      const childPath = formatPath(basePath, Array.isArray(obj) ? Number(k) : k);
      if (isPrimitive(v)) {
        visitor.onPrimitive(childPath, k, v);
      } else if (depth < maxDepth && typeof v === 'object' && v !== null) {
        // Skip DOM nodes in generic walk
        if (typeof v.nodeType === 'number') continue;
        walkObjectPrimitives(v, childPath, maxDepth, maxItems, visitor, visited, depth + 1);
      }
    }
  }

  function getGenericStateRoots() {
    const roots = [];
    let keys = [];
    try {
      keys = Object.keys(root);
    } catch (_) {}
    for (const k of keys) {
      if (SKIP_GLOBALS.has(k) || k.startsWith('__agt') || k.startsWith('webkit') || k.startsWith('on')) continue;
      let v;
      try {
        v = root[k];
      } catch (_) {
        continue;
      }
      if (v === null || v === undefined || typeof v === 'function') continue;
      if (typeof v === 'object' && typeof v.nodeType === 'number') continue;
      roots.push({ name: k, value: v });
    }
    return roots;
  }

  function handleStatsFind(args) {
    const adapter = detectAdapter();
    const query = String((args && args.query) || '');
    const maxResults = Math.min(Math.max(Number((args && args.maxResults) || 40), 1), 200);
    const tokens = expandQueryTokens(query);
    const matches = [];
    const seen = new Set();

    function addMatch(path, name, value, label) {
      if (matches.length >= maxResults || seen.has(path)) return;
      if (!isPrimitive(value)) return;
      seen.add(path);
      matches.push({
        path,
        name,
        label: label || name,
        value: safeValueSummary(value),
        type: value === null ? 'null' : typeof value,
        adapter,
        writable: true
      });
    }

    if (adapter === 'rpgmaker') {
      if (root.$gameParty) {
        if (matchesTokens('gold money coin', tokens)) {
          addMatch('$gameParty._gold', '_gold', root.$gameParty._gold, 'Party Gold');
        }
        if (matchesTokens('steps walk', tokens)) {
          addMatch('$gameParty._steps', '_steps', root.$gameParty._steps, 'Party Steps');
        }
      }
      if (root.$gameActors && Array.isArray(root.$gameActors._data)) {
        const actors = root.$gameActors._data;
        for (let i = 1; i < actors.length && matches.length < maxResults; i++) {
          const a = actors[i];
          if (!a) continue;
          const actorName = typeof a.name === 'function' ? a.name() : (a._name || ('Actor#' + i));
          const fields = [
            ['_hp', 'hp health life'],
            ['_mp', 'mp mana sp'],
            ['_tp', 'tp'],
            ['_level', 'level lv']
          ];
          for (const [f, alias] of fields) {
            if (a[f] !== undefined && matchesTokens(actorName + ' ' + f + ' ' + alias, tokens)) {
              addMatch('$gameActors._data[' + i + '].' + f, f, a[f], actorName + ' ' + f);
            }
          }
        }
      }
      if (root.$gameVariables && Array.isArray(root.$gameVariables._data)) {
        const sysVars = (root.$dataSystem && Array.isArray(root.$dataSystem.variables)) ? root.$dataSystem.variables : [];
        const vars = root.$gameVariables._data;
        for (let i = 1; i < vars.length && matches.length < maxResults; i++) {
          const val = vars[i];
          if (val === undefined || val === null) continue;
          const vName = sysVars[i] || ('Variable_' + i);
          if (matchesTokens(vName, tokens)) {
            addMatch('$gameVariables._data[' + i + ']', vName, val, 'Var[' + i + '] ' + vName);
          }
        }
      }
      if (root.$gameSwitches && Array.isArray(root.$gameSwitches._data)) {
        const sysSw = (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) ? root.$dataSystem.switches : [];
        const sws = root.$gameSwitches._data;
        for (let i = 1; i < sws.length && matches.length < maxResults; i++) {
          const val = sws[i];
          if (val === undefined || val === null) continue;
          const sName = sysSw[i] || ('Switch_' + i);
          if (matchesTokens(sName, tokens)) {
            addMatch('$gameSwitches._data[' + i + ']', sName, !!val, 'Switch[' + i + '] ' + sName);
          }
        }
      }
    } else if (adapter === 'sugarcube') {
      const visited = new WeakSet();
      const visitor = {
        count: 0,
        onPrimitive(path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count++;
          }
        }
      };
      if (root.SugarCube.State.variables) {
        walkObjectPrimitives(root.SugarCube.State.variables, 'SugarCube.State.variables', 3, maxResults, visitor, visited, 0);
      }
      if (root.SugarCube.State.temporary) {
        walkObjectPrimitives(root.SugarCube.State.temporary, 'SugarCube.State.temporary', 2, maxResults, visitor, visited, 0);
      }
    } else if (adapter === 'tyrano') {
      const visited = new WeakSet();
      const visitor = {
        count: 0,
        onPrimitive(path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count++;
          }
        }
      };
      const kag = root.TYRANO.kag;
      if (kag.stat && kag.stat.f) walkObjectPrimitives(kag.stat.f, 'TYRANO.kag.stat.f', 3, maxResults, visitor, visited, 0);
      if (kag.variable && kag.variable.sf) walkObjectPrimitives(kag.variable.sf, 'TYRANO.kag.variable.sf', 3, maxResults, visitor, visited, 0);
      if (kag.variable && kag.variable.tf) walkObjectPrimitives(kag.variable.tf, 'TYRANO.kag.variable.tf', 2, maxResults, visitor, visited, 0);
    } else {
      const visited = new WeakSet();
      const visitor = {
        count: 0,
        onPrimitive(path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count++;
          }
        }
      };
      for (const r of getGenericStateRoots()) {
        if (isPrimitive(r.value)) {
          if (matchesTokens(r.name, tokens)) {
            addMatch(r.name, r.name, r.value, r.name);
          }
        } else {
          walkObjectPrimitives(r.value, r.name, 3, maxResults, visitor, visited, 0);
        }
      }
    }

    return okResult({ adapter, query, count: matches.length, matches });
  }

  function valueMatches(actual, target, tolerance, substring) {
    if (typeof target === 'number') {
      if (typeof actual !== 'number' || !Number.isFinite(actual)) return false;
      return Math.abs(actual - target) <= tolerance;
    }
    if (typeof target === 'boolean') {
      return actual === target;
    }
    if (typeof target === 'string') {
      if (typeof actual !== 'string') return false;
      return substring ? actual.toLowerCase().includes(target.toLowerCase()) : actual === target;
    }
    return actual === target;
  }

  function handleValuesSearch(args) {
    const adapter = detectAdapter();
    const target = args ? args.value : undefined;
    const searchId = args && args.searchId ? String(args.searchId) : '';
    const tolerance = args && typeof args.tolerance === 'number' ? args.tolerance : 1e-6;
    const substring = !!(args && args.substring);
    const maxResults = Math.min(Math.max(Number((args && args.maxResults) || 50), 1), 200);
    const maxCandidates = 2000;

    let candidates = [];
    if (searchId && state.searchSessions.has(searchId)) {
      const prevPaths = state.searchSessions.get(searchId);
      for (const p of prevPaths) {
        const rd = readByPath(p);
        if (rd.exists && valueMatches(rd.value, target, tolerance, substring)) {
          candidates.push({ path: p, value: safeValueSummary(rd.value), type: rd.type });
        }
      }
      state.searchSessions.set(searchId, candidates.map(c => c.path));
      return okResult({
        adapter,
        searchId,
        totalCandidates: candidates.length,
        count: Math.min(candidates.length, maxResults),
        matches: candidates.slice(0, maxResults)
      });
    }

    const visited = new WeakSet();
    const seenPaths = new Set();
    const visitor = {
      count: 0,
      onPrimitive(path, _key, val) {
        if (seenPaths.has(path)) return;
        if (valueMatches(val, target, tolerance, substring)) {
          seenPaths.add(path);
          candidates.push({ path, value: safeValueSummary(val), type: val === null ? 'null' : typeof val });
          this.count++;
        }
      }
    };

    if (adapter === 'rpgmaker') {
      if (root.$gameParty) walkObjectPrimitives(root.$gameParty, '$gameParty', 3, maxCandidates, visitor, visited, 0);
      if (root.$gameActors) walkObjectPrimitives(root.$gameActors, '$gameActors', 3, maxCandidates, visitor, visited, 0);
      if (root.$gameVariables) walkObjectPrimitives(root.$gameVariables, '$gameVariables', 2, maxCandidates, visitor, visited, 0);
      if (root.$gameSwitches) walkObjectPrimitives(root.$gameSwitches, '$gameSwitches', 2, maxCandidates, visitor, visited, 0);
    } else if (adapter === 'sugarcube') {
      if (root.SugarCube.State.variables) walkObjectPrimitives(root.SugarCube.State.variables, 'SugarCube.State.variables', 4, maxCandidates, visitor, visited, 0);
      if (root.SugarCube.State.temporary) walkObjectPrimitives(root.SugarCube.State.temporary, 'SugarCube.State.temporary', 3, maxCandidates, visitor, visited, 0);
    } else if (adapter === 'tyrano') {
      const kag = root.TYRANO.kag;
      if (kag.stat && kag.stat.f) walkObjectPrimitives(kag.stat.f, 'TYRANO.kag.stat.f', 4, maxCandidates, visitor, visited, 0);
      if (kag.variable && kag.variable.sf) walkObjectPrimitives(kag.variable.sf, 'TYRANO.kag.variable.sf', 4, maxCandidates, visitor, visited, 0);
      if (kag.variable && kag.variable.tf) walkObjectPrimitives(kag.variable.tf, 'TYRANO.kag.variable.tf', 3, maxCandidates, visitor, visited, 0);
    } else {
      for (const r of getGenericStateRoots()) {
        if (isPrimitive(r.value)) {
          visitor.onPrimitive(r.name, r.name, r.value);
        } else {
          walkObjectPrimitives(r.value, r.name, 4, maxCandidates, visitor, visited, 0);
        }
      }
    }

    const newId = 'ws_' + (state.searchSeq++);
    if (state.searchSessions.size >= 16) {
      const oldest = state.searchSessions.keys().next().value;
      if (oldest !== undefined) state.searchSessions.delete(oldest);
    }
    state.searchSessions.set(newId, candidates.map(c => c.path));

    return okResult({
      adapter,
      searchId: newId,
      totalCandidates: candidates.length,
      count: Math.min(candidates.length, maxResults),
      matches: candidates.slice(0, maxResults)
    });
  }

  function handleObjectInspect(args) {
    const path = args && args.path ? String(args.path) : '';
    const maxMembers = Math.min(Math.max(Number((args && args.maxMembers) || 60), 1), 300);
    let target = root;
    if (path) {
      const rd = readByPath(path);
      if (!rd.exists) return errResult('path-not-found: ' + path);
      target = rd.value;
    }
    if (target === null || typeof target !== 'object') {
      return okResult({ path, type: target === null ? 'null' : typeof target, value: safeValueSummary(target), members: [] });
    }
    const members = [];
    let keys = [];
    try {
      keys = Object.keys(target);
    } catch (_) {}
    for (let i = 0; i < keys.length && members.length < maxMembers; i++) {
      const k = keys[i];
      if (!path && (SKIP_GLOBALS.has(k) || k.startsWith('__agt'))) continue;
      let v;
      try {
        v = target[k];
      } catch (_) {
        continue;
      }
      if (typeof v === 'function') continue;
      members.push({
        name: k,
        path: formatPath(path, Array.isArray(target) ? Number(k) : k),
        type: v === null ? 'null' : typeof v,
        value: safeValueSummary(v)
      });
    }
    return okResult({
      path,
      type: Array.isArray(target) ? 'array' : 'object',
      totalKeys: keys.length,
      members
    });
  }

  function handleMemberRead(args) {
    const path = String((args && args.path) || '');
    if (!path) return errResult('missing-path');
    const rd = readByPath(path);
    return okResult({
      path,
      exists: rd.exists,
      value: rd.exists ? safeValueSummary(rd.value) : null,
      type: rd.type || 'undefined',
      frozen: state.freezes.has(path)
    });
  }

  function handleMemberWrite(args) {
    const path = String((args && args.path) || '');
    if (!path) return errResult('missing-path');
    const wr = writeByPath(path, args.value, { refresh: !!args.refresh });
    if (!wr.ok) return errResult(wr.error);
    if (args.freeze === true) {
      setFreeze(path, args.value);
    } else if (args.freeze === false) {
      removeFreeze(path);
    }
    return okResult({
      path,
      previousValue: wr.previousValue,
      value: wr.value,
      verified: wr.verified,
      frozen: state.freezes.has(path)
    });
  }

  function handleProgressionInspect() {
    const adapter = detectAdapter();
    if (adapter === 'rpgmaker') {
      const mapId = root.$gameMap ? root.$gameMap._mapId : 0;
      const mapInfo = (root.$dataMapInfos && root.$dataMapInfos[mapId]) ? root.$dataMapInfos[mapId] : null;
      const sysSw = (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) ? root.$dataSystem.switches : [];
      const sysVar = (root.$dataSystem && Array.isArray(root.$dataSystem.variables)) ? root.$dataSystem.variables : [];
      const switches = [];
      if (root.$gameSwitches && Array.isArray(root.$gameSwitches._data)) {
        for (let i = 1; i < root.$gameSwitches._data.length && switches.length < 60; i++) {
          if (root.$gameSwitches._data[i] || sysSw[i]) {
            switches.push({ id: i, name: sysSw[i] || '', value: !!root.$gameSwitches._data[i] });
          }
        }
      }
      const variables = [];
      if (root.$gameVariables && Array.isArray(root.$gameVariables._data)) {
        for (let i = 1; i < root.$gameVariables._data.length && variables.length < 60; i++) {
          const val = root.$gameVariables._data[i];
          if (val !== undefined && val !== null && (val !== 0 || sysVar[i])) {
            variables.push({ id: i, name: sysVar[i] || '', value: safeValueSummary(val) });
          }
        }
      }
      return okResult({
        adapter,
        mapId,
        mapName: mapInfo ? (mapInfo.name || '') : '',
        playerX: root.$gamePlayer ? root.$gamePlayer.x : null,
        playerY: root.$gamePlayer ? root.$gamePlayer.y : null,
        gold: root.$gameParty ? root.$gameParty._gold : null,
        switches,
        variables
      });
    }
    if (adapter === 'sugarcube') {
      const vars = root.SugarCube.State.variables || {};
      const snapshot = {};
      const keys = Object.keys(vars).slice(0, 60);
      for (const k of keys) snapshot[k] = safeValueSummary(vars[k]);
      return okResult({
        adapter,
        title: typeof document !== 'undefined' ? document.title : '',
        passage: root.SugarCube.State.passage || '',
        turns: root.SugarCube.State.turns || 0,
        variableCount: Object.keys(vars).length,
        variables: snapshot
      });
    }
    if (adapter === 'tyrano') {
      const kag = root.TYRANO.kag;
      const f = (kag.stat && kag.stat.f) ? kag.stat.f : {};
      const sf = (kag.variable && kag.variable.sf) ? kag.variable.sf : {};
      return okResult({
        adapter,
        scenario: kag.stat ? (kag.stat.current_scenario || '') : '',
        label: kag.stat ? (kag.stat.current_label || '') : '',
        fKeys: Object.keys(f).slice(0, 60),
        sfKeys: Object.keys(sf).slice(0, 60)
      });
    }
    return okResult({
      adapter,
      title: typeof document !== 'undefined' ? document.title : '',
      url: typeof location !== 'undefined' ? location.href : '',
      roots: getGenericStateRoots().slice(0, 40).map(r => r.name)
    });
  }

  function findRpgDataItem(list, spec) {
    if (!Array.isArray(list)) return null;
    if (spec.id !== undefined && list[Number(spec.id)]) return list[Number(spec.id)];
    if (spec.name) {
      const needle = String(spec.name).toLowerCase();
      for (let i = 1; i < list.length; i++) {
        if (list[i] && String(list[i].name || '').toLowerCase().includes(needle)) {
          return list[i];
        }
      }
    }
    return null;
  }

  function handleCheatsApply(args) {
    const applied = [];
    const errors = [];
    if (!args || typeof args !== 'object') return errResult('invalid-args');

    if (args.unfreezeAll) {
      clearAllFreezes();
      applied.push({ action: 'unfreezeAll' });
    }
    if (Array.isArray(args.unfreeze)) {
      for (const p of args.unfreeze) {
        if (p === '*') clearAllFreezes();
        else removeFreeze(String(p));
        applied.push({ action: 'unfreeze', path: String(p) });
      }
    }
    if (Array.isArray(args.batchWrite)) {
      for (const item of args.batchWrite) {
        const p = String(item.path || '');
        const mode = String(item.operation || item.mode || 'set').toLowerCase();
        let writeVal = item.value;
        if (mode === 'add') {
          const cur = readByPath(p);
          const delta = Number(item.value);
          if (!cur.exists || typeof cur.value !== 'number' || !Number.isFinite(cur.value) || !Number.isFinite(delta)) {
            errors.push({ path: p, error: cur.exists ? 'not-numeric-for-add' : (cur.error || 'path-not-found') });
            continue;
          }
          writeVal = cur.value + delta;
        }
        const res = writeByPath(p, writeVal, { refresh: !!item.refresh });
        if (res.ok) {
          if (item.freeze) setFreeze(p, res.value);
          applied.push({ action: 'write', operation: mode, path: p, previousValue: res.previousValue, value: res.value, verified: res.verified });
        } else {
          errors.push({ path: p, error: res.error });
        }
      }
    }
    if (Array.isArray(args.freeze)) {
      for (const item of args.freeze) {
        const p = String(item.path || '');
        const res = writeByPath(p, item.value, { refresh: false });
        if (res.ok) {
          setFreeze(p, item.value);
          applied.push({ action: 'freeze', path: p, value: res.value });
        } else {
          errors.push({ path: p, error: res.error });
        }
      }
    }

    // RPG Maker shortcuts
    if (args.gold !== undefined && root.$gameParty) {
      root.$gameParty._gold = Number(args.gold);
      applied.push({ action: 'gold', value: root.$gameParty._gold });
    }
    const grantList = [
      ['items', root.$dataItems],
      ['weapons', root.$dataWeapons],
      ['armors', root.$dataArmors]
    ];
    for (const [key, dataList] of grantList) {
      if (Array.isArray(args[key]) && root.$gameParty && typeof root.$gameParty.gainItem === 'function') {
        for (const spec of args[key]) {
          const item = findRpgDataItem(dataList, spec);
          if (item) {
            const amt = Number(spec.amount !== undefined ? spec.amount : 1);
            root.$gameParty.gainItem(item, amt);
            applied.push({ action: key, id: item.id, name: item.name, amount: amt });
          } else {
            errors.push({ action: key, error: 'item-not-found', spec });
          }
        }
      }
    }
    if (args.actor && root.$gameActors) {
      const aSpec = args.actor;
      const actor = aSpec.actorId !== undefined && typeof root.$gameActors.actor === 'function'
        ? root.$gameActors.actor(Number(aSpec.actorId))
        : (root.$gameParty && typeof root.$gameParty.leader === 'function' ? root.$gameParty.leader() : null);
      if (actor) {
        if (aSpec.recoverAll && typeof actor.recoverAll === 'function') actor.recoverAll();
        if (aSpec.hp !== undefined) actor._hp = Number(aSpec.hp);
        if (aSpec.mp !== undefined) actor._mp = Number(aSpec.mp);
        if (aSpec.level !== undefined) actor._level = Number(aSpec.level);
        if (aSpec.exp !== undefined && actor._exp && typeof actor._exp === 'object') {
          const cid = actor._classId || 1;
          actor._exp[cid] = Number(aSpec.exp);
        }
        applied.push({ action: 'actor', actorId: actor._actorId || 1, hp: actor._hp, mp: actor._mp, level: actor._level });
      } else {
        errors.push({ action: 'actor', error: 'actor-not-found' });
      }
    }
    if (args.noclip !== undefined) {
      if (root.$gamePlayer && typeof root.$gamePlayer.setThrough === 'function') {
        root.$gamePlayer.setThrough(!!args.noclip);
        applied.push({ action: 'noclip', value: !!args.noclip });
      } else {
        errors.push({ action: 'noclip', error: 'noclip-unsupported-for-adapter' });
      }
    }
    if (args.moveSpeed !== undefined && root.$gamePlayer && typeof root.$gamePlayer.setMoveSpeed === 'function') {
      root.$gamePlayer.setMoveSpeed(Number(args.moveSpeed));
      applied.push({ action: 'moveSpeed', value: Number(args.moveSpeed) });
    }

    return okResult({
      applied,
      errors,
      activeFreezes: Array.from(state.freezes.keys())
    });
  }

  // ---- Lossless Demosaic (PixiJS + RPG Maker switches/pictures + DOM/CSS, NEVER touches disk files) ----
  function registerMosaicEntry(kind, target, name, extra) {
    if (target && typeof target === 'object') {
      const existingId = state.mosaicTargetMap.get(target);
      if (existingId && state.mosaicEntries.has(existingId)) {
        return state.mosaicEntries.get(existingId);
      }
    }
    const id = 'm_' + (state.mosaicSeq++);
    const entry = Object.assign({
      id,
      kind,
      target,
      name: String(name || kind),
      hidden: false,
      saved: null
    }, extra || {});
    state.mosaicEntries.set(id, entry);
    if (target && typeof target === 'object') {
      state.mosaicTargetMap.set(target, entry.id);
    }
    return entry;
  }

  function registerMosaicEntryByKey(stableKey, kind, target, name, extra) {
    const existingId = state.mosaicKeyMap.get(stableKey);
    if (existingId && state.mosaicEntries.has(existingId)) {
      const existing = state.mosaicEntries.get(existingId);
      existing.target = target;
      existing.name = String(name || kind);
      if (extra) Object.assign(existing, extra);
      return existing;
    }
    const id = 'm_' + (state.mosaicSeq++);
    const entry = Object.assign({
      id,
      kind,
      target,
      name: String(name || kind),
      hidden: false,
      saved: null
    }, extra || {});
    state.mosaicEntries.set(id, entry);
    state.mosaicKeyMap.set(stableKey, id);
    if (target && typeof target === 'object') {
      state.mosaicTargetMap.set(target, id);
    }
    return entry;
  }

  function readRpgSwitchValue(switchId) {
    if (!root.$gameSwitches) return false;
    if (typeof root.$gameSwitches.value === 'function') {
      return !!root.$gameSwitches.value(switchId);
    }
    return !!(Array.isArray(root.$gameSwitches._data) && root.$gameSwitches._data[switchId]);
  }

  function writeRpgSwitchValue(switchId, val) {
    if (!root.$gameSwitches) return false;
    if (typeof root.$gameSwitches.setValue === 'function') {
      root.$gameSwitches.setValue(switchId, !!val);
      return true;
    }
    if (Array.isArray(root.$gameSwitches._data)) {
      root.$gameSwitches._data[switchId] = !!val;
      return true;
    }
    return false;
  }

  function scanPixiNode(node, visited, depth) {
    if (!node || typeof node !== 'object' || depth > 12 || visited.has(node)) return;
    visited.add(node);

    // Check filters on node
    if (Array.isArray(node.filters)) {
      for (let i = 0; i < node.filters.length; i++) {
        const flt = node.filters[i];
        if (!flt || typeof flt !== 'object') continue;
        const fname = (flt.constructor && flt.constructor.name) ? flt.constructor.name : 'Filter';
        if (FILTER_MOSAIC_RE.test(fname)) {
          registerMosaicEntry('pixi-filter', flt, fname, { owner: node });
        }
      }
    }

    // Check sprite / picture name or texture URL
    const parts = [
      node.name || '',
      node._pictureName || '',
      node.bitmap && node.bitmap._url ? node.bitmap._url : '',
      node.texture && node.texture.baseTexture && node.texture.baseTexture.resource && node.texture.baseTexture.resource.url
        ? node.texture.baseTexture.resource.url : ''
    ].filter(Boolean).join(' ');
    if (parts && isMosaicMatch(parts)) {
      registerMosaicEntry('pixi-sprite', node, parts);
    }

    if (Array.isArray(node.children)) {
      for (let i = 0; i < node.children.length; i++) {
        scanPixiNode(node.children[i], visited, depth + 1);
      }
    }
  }

  function scanMosaicCandidates() {
    const visited = new WeakSet();
    if (root.SceneManager && root.SceneManager._scene) {
      scanPixiNode(root.SceneManager._scene, visited, 0);
    }
    if (root.Graphics && root.Graphics._app && root.Graphics._app.stage) {
      scanPixiNode(root.Graphics._app.stage, visited, 0);
    }
    // RPG Maker MV/MZ built-in mosaic/censor/uncensor switches in $dataSystem.switches
    if (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) {
      const swNames = root.$dataSystem.switches;
      for (let i = 1; i < swNames.length; i++) {
        const swName = String(swNames[i] || '').trim();
        if (!swName || !isMosaicMatch(swName)) continue;
        const currentValue = readRpgSwitchValue(i);
        const suggestedValue = UNCENSOR_POSITIVE_RE.test(swName);
        const confidence = MOSAIC_STRONG_RE.test(swName) ? 0.95 : 0.80;
        const entry = registerMosaicEntryByKey('rpgmaker-switch:' + i, 'rpgmaker-switch', null, swName, {
          switchId: i,
          currentValue,
          suggestedValue,
          confidence
        });
        entry.hidden = state.mosaicSwitchUndo.has(i);
      }
    }
    // RPG Maker MV/MZ active pictures in $gameScreen._pictures
    const activePictureIds = new Set();
    if (root.$gameScreen && Array.isArray(root.$gameScreen._pictures)) {
      for (let i = 1; i < root.$gameScreen._pictures.length; i++) {
        const pic = root.$gameScreen._pictures[i];
        if (pic && pic._name && isMosaicMatch(pic._name)) {
          activePictureIds.add(i);
          const opacity = typeof pic._opacity === 'number' ? pic._opacity : 255;
          const undoRec = state.mosaicPictureUndo.get(i);
          const isTrackedHidden = !!(undoRec && undoRec.targetRef === pic);
          const entry = registerMosaicEntryByKey('rpgmaker-picture:' + i, 'rpgmaker-picture', pic, pic._name, {
            pictureId: i,
            opacity,
            visible: opacity > 0
          });
          entry.hidden = isTrackedHidden;
          entry.saved = isTrackedHidden ? { opacity: undoRec.opacity } : null;
        }
      }
    }
    // Prune stale rpgmaker-picture entries whose live picture was erased or replaced
    for (const [id, entry] of Array.from(state.mosaicEntries.entries())) {
      if (entry.kind !== 'rpgmaker-picture') continue;
      const picId = entry.pictureId;
      const livePic = (root.$gameScreen && Array.isArray(root.$gameScreen._pictures)) ? root.$gameScreen._pictures[picId] : null;
      const undoRec = state.mosaicPictureUndo.get(picId);
      const trackedLive = !!(undoRec && livePic && undoRec.targetRef === livePic);
      if (!activePictureIds.has(picId) && !trackedLive) {
        state.mosaicEntries.delete(id);
        state.mosaicKeyMap.delete('rpgmaker-picture:' + picId);
        if (undoRec && (!livePic || undoRec.targetRef !== livePic)) {
          state.mosaicPictureUndo.delete(picId);
        }
      }
    }
    if (typeof document !== 'undefined' && typeof document.querySelectorAll === 'function') {
      let els = [];
      try {
        els = document.querySelectorAll('img, div, canvas, span, svg, video');
      } catch (_) {}
      for (let i = 0; i < els.length; i++) {
        const el = els[i];
        if (!el) continue;
        const desc = [
          el.id || '',
          typeof el.className === 'string' ? el.className : '',
          el.src || '',
          el.alt || '',
          el.dataset ? JSON.stringify(el.dataset) : ''
        ].filter(Boolean).join(' ');
        const inlineFilter = el.style && el.style.filter ? String(el.style.filter) : '';
        let computedFilter = '';
        if (!inlineFilter && typeof root.getComputedStyle === 'function') {
          try {
            const cs = root.getComputedStyle(el);
            if (cs && cs.filter && cs.filter !== 'none') computedFilter = String(cs.filter);
          } catch (_) {}
        }
        const filterStr = inlineFilter || computedFilter;
        if (desc && isMosaicMatch(desc)) {
          registerMosaicEntry('dom-overlay', el, desc.slice(0, 120));
        } else if (filterStr && FILTER_MOSAIC_RE.test(filterStr)) {
          registerMosaicEntry('css-filter', el, (el.tagName || 'EL') + ' filter:' + filterStr);
        }
      }
    }

    const out = [];
    for (const entry of state.mosaicEntries.values()) {
      const row = {
        id: entry.id,
        kind: entry.kind,
        name: entry.name,
        hidden: entry.hidden
      };
      if (entry.kind === 'rpgmaker-switch') {
        row.switchId = entry.switchId;
        row.currentValue = readRpgSwitchValue(entry.switchId);
        row.suggestedValue = !!entry.suggestedValue;
        row.confidence = entry.confidence;
      } else if (entry.kind === 'rpgmaker-picture') {
        const liveOpacity = (entry.target && typeof entry.target._opacity === 'number') ? entry.target._opacity : entry.opacity;
        row.pictureId = entry.pictureId;
        row.opacity = liveOpacity;
        row.visible = liveOpacity > 0;
      }
      out.push(row);
    }
    return out;
  }

  function applyRpgSwitchToggle(switchId, targetVal) {
    const idNum = Number(switchId);
    if (!Number.isInteger(idNum) || idNum <= 0) return { ok: false, error: 'invalid-switch-id' };
    if (!root.$gameSwitches) return { ok: false, error: 'game-switches-unavailable' };
    const previousValue = readRpgSwitchValue(idNum);
    const newValue = !!targetVal;
    const entryId = state.mosaicKeyMap.get('rpgmaker-switch:' + idNum);
    const entry = (entryId && state.mosaicEntries.has(entryId)) ? state.mosaicEntries.get(entryId) : null;

    if (!state.mosaicSwitchUndo.has(idNum)) {
      if (previousValue === newValue) {
        if (entry) {
          entry.currentValue = newValue;
          entry.hidden = false;
        }
        return {
          ok: true,
          switchId: idNum,
          previousValue,
          newValue,
          changed: false,
          alreadyInTargetState: true,
          affectedCount: 0
        };
      }
      state.mosaicSwitchUndo.set(idNum, previousValue);
      writeRpgSwitchValue(idNum, newValue);
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = true;
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue,
        newValue,
        changed: true,
        alreadyInTargetState: false,
        affectedCount: 1
      };
    }

    const origValue = state.mosaicSwitchUndo.get(idNum);
    if (previousValue === newValue) {
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = (newValue !== origValue);
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue,
        newValue,
        changed: false,
        alreadyInTargetState: true,
        affectedCount: 0
      };
    }

    writeRpgSwitchValue(idNum, newValue);
    if (newValue === origValue) {
      state.mosaicSwitchUndo.delete(idNum);
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = false;
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue,
        newValue,
        changed: true,
        alreadyInTargetState: false,
        affectedCount: 1
      };
    }

    if (entry) {
      entry.currentValue = newValue;
      entry.hidden = true;
    }
    return {
      ok: true,
      switchId: idNum,
      previousValue,
      newValue,
      changed: true,
      alreadyInTargetState: false,
      affectedCount: 1
    };
  }

  function applyRpgPictureHide(pictureId) {
    const idNum = Number(pictureId);
    if (!Number.isInteger(idNum) || idNum <= 0) return { ok: false, error: 'invalid-picture-id' };
    if (!root.$gameScreen || !Array.isArray(root.$gameScreen._pictures)) {
      return { ok: false, error: 'game-screen-unavailable' };
    }
    const pic = root.$gameScreen._pictures[idNum];
    if (!pic) return { ok: false, error: 'picture-not-found' };
    const previousOpacity = typeof pic._opacity === 'number' ? pic._opacity : 255;
    const existingUndo = state.mosaicPictureUndo.get(idNum);
    if (!existingUndo || existingUndo.targetRef !== pic) {
      state.mosaicPictureUndo.set(idNum, { targetRef: pic, opacity: previousOpacity });
    }
    pic._opacity = 0;
    const entryId = state.mosaicKeyMap.get('rpgmaker-picture:' + idNum);
    if (entryId && state.mosaicEntries.has(entryId)) {
      const e = state.mosaicEntries.get(entryId);
      e.target = pic;
      e.hidden = true;
      e.opacity = 0;
      e.visible = false;
      e.saved = { opacity: state.mosaicPictureUndo.get(idNum).opacity };
    }
    return { ok: true, pictureId: idNum, previousOpacity, newOpacity: 0 };
  }

  function hideMosaicEntry(entry, explicit) {
    if (entry.kind === 'rpgmaker-switch') {
      if (!explicit) return false; // Never auto-flip switches unless explicitly targeted
      const r = applyRpgSwitchToggle(entry.switchId, entry.suggestedValue);
      return !!(r.ok && r.changed);
    }
    if (entry.hidden) return false;
    const t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      entry.saved = { enabled: t.enabled };
      t.enabled = false;
    } else if (entry.kind === 'pixi-sprite') {
      entry.saved = { visible: t.visible, alpha: t.alpha };
      t.visible = false;
    } else if (entry.kind === 'rpgmaker-picture' || entry.kind === 'rpg-picture') {
      const prevOp = typeof t._opacity === 'number' ? t._opacity : 255;
      if (entry.pictureId) {
        const existingUndo = state.mosaicPictureUndo.get(entry.pictureId);
        if (!existingUndo || existingUndo.targetRef !== t) {
          state.mosaicPictureUndo.set(entry.pictureId, { targetRef: t, opacity: prevOp });
        }
      }
      entry.saved = { opacity: prevOp };
      t._opacity = 0;
      entry.opacity = 0;
      entry.visible = false;
    } else if (entry.kind === 'dom-overlay') {
      entry.saved = { visibility: t.style ? t.style.visibility : '', filter: t.style ? t.style.filter : '' };
      if (t.style) {
        t.style.visibility = 'hidden';
        if (t.style.filter && FILTER_MOSAIC_RE.test(t.style.filter)) {
          t.style.filter = 'none';
        }
      }
    } else if (entry.kind === 'css-filter') {
      entry.saved = { filter: t.style ? t.style.filter : '' };
      if (t.style) t.style.filter = 'none';
    }
    entry.hidden = true;
    return true;
  }

  function restoreMosaicEntry(entry) {
    if (entry.kind === 'rpgmaker-switch') {
      if (!state.mosaicSwitchUndo.has(entry.switchId)) return false;
      const orig = state.mosaicSwitchUndo.get(entry.switchId);
      writeRpgSwitchValue(entry.switchId, orig);
      state.mosaicSwitchUndo.delete(entry.switchId);
      entry.currentValue = orig;
      entry.hidden = false;
      return true;
    }
    if (!entry.hidden || !entry.saved) return false;
    const t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      t.enabled = entry.saved.enabled;
    } else if (entry.kind === 'pixi-sprite') {
      t.visible = entry.saved.visible;
      if (entry.saved.alpha !== undefined) t.alpha = entry.saved.alpha;
    } else if (entry.kind === 'rpgmaker-picture' || entry.kind === 'rpg-picture') {
      const undoRec = entry.pictureId ? state.mosaicPictureUndo.get(entry.pictureId) : null;
      const livePic = (entry.pictureId && root.$gameScreen && Array.isArray(root.$gameScreen._pictures))
        ? root.$gameScreen._pictures[entry.pictureId] : null;
      if (entry.pictureId) state.mosaicPictureUndo.delete(entry.pictureId);
      entry.hidden = false;
      entry.saved = null;
      // Only restore if the exact same picture object is still mounted in this slot
      if (undoRec && livePic && livePic === undoRec.targetRef) {
        livePic._opacity = undoRec.opacity;
        entry.opacity = undoRec.opacity;
        entry.visible = undoRec.opacity > 0;
        return true;
      }
      return false;
    } else if (entry.kind === 'dom-overlay') {
      if (t.style) {
        t.style.visibility = entry.saved.visibility;
        t.style.filter = entry.saved.filter;
      }
    } else if (entry.kind === 'css-filter') {
      if (t.style) t.style.filter = entry.saved.filter;
    }
    entry.hidden = false;
    entry.saved = null;
    return true;
  }

  function countActiveHiddenMosaics() {
    let n = 0;
    for (const entry of state.mosaicEntries.values()) {
      if (entry.hidden && entry.kind !== 'rpgmaker-switch' && entry.kind !== 'rpgmaker-picture') n++;
    }
    n += state.mosaicSwitchUndo.size + state.mosaicPictureUndo.size;
    return n;
  }

  function handleMosaicApply(args) {
    const action = String((args && args.action) || 'hide');
    const isRestore = (action === 'restore' || action === 'restoreAll');

    if (action === 'set-switch') {
      let swId = args && args.switchId !== undefined ? Number(args.switchId) : 0;
      let val = args ? args.value : undefined;
      if ((!Number.isInteger(swId) || swId <= 0) && args && args.id) {
        const e = state.mosaicEntries.get(String(args.id));
        if (e && e.kind === 'rpgmaker-switch') {
          swId = e.switchId;
          if (val === undefined) val = e.suggestedValue;
        }
      }
      if (val === undefined) val = !readRpgSwitchValue(swId);
      const r = applyRpgSwitchToggle(swId, val);
      if (!r.ok) return errResult(r.error);
      return okResult({
        action: 'set-switch',
        switchId: r.switchId,
        previousValue: r.previousValue,
        newValue: r.newValue,
        changed: !!r.changed,
        alreadyInTargetState: !!r.alreadyInTargetState,
        affectedCount: r.affectedCount,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    if (action === 'hide-picture') {
      let picId = args && args.pictureId !== undefined ? Number(args.pictureId) : 0;
      if ((!Number.isInteger(picId) || picId <= 0) && args && args.id) {
        const e = state.mosaicEntries.get(String(args.id));
        if (e && e.kind === 'rpgmaker-picture') picId = e.pictureId;
      }
      const r = applyRpgPictureHide(picId);
      if (!r.ok) return errResult(r.error);
      return okResult({
        action: 'hide-picture',
        pictureId: r.pictureId,
        previousOpacity: r.previousOpacity,
        newOpacity: r.newOpacity,
        affectedCount: 1,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    // Batch actions array (used by AnonAgent apply_demosaic_live for mixed switch/picture/overlay ops)
    // Check !isRestore first so a restore request never executes stale actions!
    if (!isRestore && args && Array.isArray(args.actions) && args.actions.length > 0) {
      const results = [];
      let affectedCount = 0;
      for (const item of args.actions) {
        if (!item || typeof item !== 'object') continue;
        const subAct = String(item.action || item.mode || 'hide').toLowerCase();
        if (subAct === 'set-switch') {
          const r = handleMosaicApply({ action: 'set-switch', id: item.id || item.objectId, switchId: item.switchId, value: item.value });
          results.push(r);
          if (r.ok) affectedCount += (typeof r.result.affectedCount === 'number' ? r.result.affectedCount : 0);
        } else if (subAct === 'hide-picture') {
          const r = handleMosaicApply({ action: 'hide-picture', id: item.id || item.objectId, pictureId: item.pictureId });
          results.push(r);
          if (r.ok) affectedCount += (typeof r.result.affectedCount === 'number' ? r.result.affectedCount : 0);
        } else {
          const oid = String(item.id || item.objectId || '');
          const r = handleMosaicApply({ action: 'hide', ids: oid ? [oid] : [] });
          results.push(r);
          if (r.ok) affectedCount += (typeof r.result.affectedCount === 'number' ? r.result.affectedCount : 0);
        }
      }
      const allAlready = results.length > 0 && results.every(r => r && r.ok && r.result && r.result.alreadyInTargetState === true);
      return okResult({
        action: 'batch',
        affectedCount,
        alreadyInTargetState: affectedCount === 0 && allAlready,
        results,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    if (action === 'hide') {
      scanMosaicCandidates();
    }
    const explicitIds = (args && Array.isArray(args.ids) && args.ids.length > 0);
    const targetIds = explicitIds
      ? args.ids.map(String)
      : Array.from(state.mosaicEntries.keys());

    const affectedIds = [];
    for (const id of targetIds) {
      const entry = state.mosaicEntries.get(id);
      if (!entry) continue;
      const changed = isRestore
        ? restoreMosaicEntry(entry)
        : hideMosaicEntry(entry, explicitIds);
      if (changed) affectedIds.push(id);
    }

    const restoredSwitches = [];
    const restoredPictures = [];
    if (isRestore && !explicitIds) {
      for (const [swId, origVal] of Array.from(state.mosaicSwitchUndo.entries())) {
        writeRpgSwitchValue(swId, origVal);
        state.mosaicSwitchUndo.delete(swId);
        restoredSwitches.push({ switchId: swId, value: origVal });
        const eid = state.mosaicKeyMap.get('rpgmaker-switch:' + swId);
        if (eid && state.mosaicEntries.has(eid)) {
          const e = state.mosaicEntries.get(eid);
          e.currentValue = origVal;
          e.hidden = false;
        }
      }
      for (const [picId, undoRec] of Array.from(state.mosaicPictureUndo.entries())) {
        state.mosaicPictureUndo.delete(picId);
        const livePic = (root.$gameScreen && Array.isArray(root.$gameScreen._pictures))
          ? root.$gameScreen._pictures[picId] : null;
        if (livePic && undoRec && livePic === undoRec.targetRef) {
          livePic._opacity = undoRec.opacity;
          restoredPictures.push({ pictureId: picId, opacity: undoRec.opacity });
          const eid = state.mosaicKeyMap.get('rpgmaker-picture:' + picId);
          if (eid && state.mosaicEntries.has(eid)) {
            const e = state.mosaicEntries.get(eid);
            e.opacity = undoRec.opacity;
            e.visible = undoRec.opacity > 0;
            e.hidden = false;
            e.saved = null;
          }
        }
      }
    }

    const totalAffected = affectedIds.length + restoredSwitches.length + restoredPictures.length;
    return okResult({
      action,
      affectedCount: totalAffected,
      affectedIds,
      restoredSwitches,
      restoredPictures,
      activeHiddenCount: countActiveHiddenMosaics()
    });
  }

  // ---- Speed control (monotonic piecewise-linear JS clocks + optional RPG Maker SceneManager) ----
  function installMonotonicSpeedClocks() {
    if (state.speedClockInstalled) return;
    const origPerfNow = (root.performance && typeof root.performance.now === 'function')
      ? root.performance.now.bind(root.performance)
      : null;
    const origDateNow = (root.Date && typeof root.Date.now === 'function')
      ? root.Date.now.bind(root.Date)
      : null;
    const origRaf = (typeof root.requestAnimationFrame === 'function')
      ? root.requestAnimationFrame.bind(root)
      : null;
    const origSetTimeout = (typeof root.setTimeout === 'function')
      ? root.setTimeout.bind(root)
      : null;
    const origSetInterval = (typeof root.setInterval === 'function')
      ? root.setInterval.bind(root)
      : null;

    const p0 = origPerfNow ? origPerfNow() : 0;
    const d0 = origDateNow ? origDateNow() : 0;

    const clk = {
      origPerfNow,
      origDateNow,
      origRaf,
      origSetTimeout,
      origSetInterval,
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
      const realNow = clk.origPerfNow();
      const delta = Math.max(0, realNow - clk.perfRealBase);
      let virt = clk.perfVirtBase + delta * state.speedMultiplier;
      if (virt < clk.perfLast) virt = clk.perfLast;
      clk.perfLast = virt;
      return virt;
    }

    function computeDateNow() {
      const realNow = clk.origDateNow();
      const delta = Math.max(0, realNow - clk.dateRealBase);
      let virt = Math.floor(clk.dateVirtBase + delta * state.speedMultiplier);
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
      const delta = Math.max(0, realTs - clk.rafRealBase);
      let virt = clk.rafVirtBase + delta * clk.rafSeenMult;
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
        const realP = clk.origPerfNow();
        const virtP = computePerfNow();
        clk.perfRealBase = realP;
        clk.perfVirtBase = virtP;
        clk.perfLast = virtP;
      }
      if (clk.origDateNow) {
        const realD = clk.origDateNow();
        const virtD = computeDateNow();
        clk.dateRealBase = realD;
        clk.dateVirtBase = virtD;
        clk.dateLast = virtD;
      }
      if (clk.rafInitialized && clk.origPerfNow) {
        // Re-anchor rAF smoothly at current real performance timestamp so subsequent frames use nextMult cleanly
        const realNow = clk.origPerfNow();
        const anchorReal = Math.max(realNow, clk.lastRafReal);
        const delta = Math.max(0, anchorReal - clk.rafRealBase);
        let virtR = clk.rafVirtBase + delta * clk.rafSeenMult;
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
          const rest = Array.prototype.slice.call(arguments, 2);
          let scaled = delay;
          if (typeof delay === 'number' && Number.isFinite(delay) && delay > 0 && state.speedMultiplier !== 1.0) {
            scaled = Math.max(1, Math.round(delay / state.speedMultiplier));
          }
          return origSetTimeout.apply(null, [fn, scaled].concat(rest));
        };
      } catch (_) {}
    }
    if (origSetInterval) {
      try {
        root.setInterval = function (fn, delay) {
          const rest = Array.prototype.slice.call(arguments, 2);
          let scaled = delay;
          if (typeof delay === 'number' && Number.isFinite(delay) && delay > 0 && state.speedMultiplier !== 1.0) {
            scaled = Math.max(1, Math.round(delay / state.speedMultiplier));
          }
          return origSetInterval.apply(null, [fn, scaled].concat(rest));
        };
      } catch (_) {}
    }
  }

  function handleSpeedSet(args) {
    const raw = (args && args.multiplier !== undefined)
      ? args.multiplier
      : (args && args.scale !== undefined ? args.scale : 1.0);
    const mult = Number(raw);
    if (!Number.isFinite(mult) || mult <= 0) return errResult('invalid-multiplier');
    const clamped = Math.min(10.0, Math.max(0.1, mult));
    const prev = state.speedMultiplier;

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

    let mode = 'js-monotonic';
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
        const orig = state.origSceneUpdateMain;
        let accum = 0;
        root.SceneManager.updateMain = function () {
          accum += state.speedMultiplier;
          const steps = Math.min(Math.floor(accum), 8);
          accum = Math.min(accum - steps, 8);
          if (steps <= 0) return;
          for (let i = 0; i < steps; i++) {
            orig.apply(this, arguments);
          }
        };
      }
    }

    return okResult({ multiplier: state.speedMultiplier, previousMultiplier: prev, mode });
  }

  // ---- CORS/CSP-immune Translation Bridge via CDP Runtime.addBinding ----
  function requestTranslateWithStatus(texts, sourceLang, targetLang) {
    const list = Array.isArray(texts) ? texts.map(t => String(t)) : [];
    if (list.length === 0) return Promise.resolve({ ok: true, translations: [] });
    if (typeof root.__agtTranslateBatch !== 'function') {
      return Promise.resolve({ ok: false, translations: list.slice() });
    }
    const reqId = 'tr_' + (state.translateSeq++);
    return new Promise((resolve) => {
      const schedTimeout = nativeSetTimeout || setTimeout;
      const cancelTimeout = nativeClearTimeout || clearTimeout;
      const timer = schedTimeout(() => {
        if (state.pendingTranslations.has(reqId)) {
          state.pendingTranslations.delete(reqId);
          resolve({ ok: false, translations: list.slice() });
        }
      }, 10000);
      state.pendingTranslations.set(reqId, { resolve, timer, origTexts: list });
      try {
        root.__agtTranslateBatch(JSON.stringify({
          requestId: reqId,
          texts: list,
          sourceLang: sourceLang || state.config.sourceLang,
          targetLang: targetLang || state.config.targetLang
        }));
      } catch (_) {
        cancelTimeout(timer);
        state.pendingTranslations.delete(reqId);
        resolve({ ok: false, translations: list.slice() });
      }
    });
  }

  function requestTranslate(texts, sourceLang, targetLang) {
    return requestTranslateWithStatus(texts, sourceLang, targetLang).then((r) => r.translations);
  }

  function resolveTranslate(requestId, translations, error) {
    const key = String(requestId || '');
    const pending = state.pendingTranslations.get(key);
    if (!pending) return;
    (nativeClearTimeout || clearTimeout)(pending.timer);
    state.pendingTranslations.delete(key);
    if (!error && Array.isArray(translations) && translations.length === pending.origTexts.length) {
      pending.resolve({ ok: true, translations });
    } else {
      pending.resolve({ ok: false, translations: pending.origTexts.slice() });
    }
  }

  function enqueueTranslation(text, onDone) {
    if (!state.config.translationEnabled) return;
    if (typeof text !== 'string' || !text.trim()) return;
    if (state.translationCache.has(text)) {
      onDone(state.translationCache.get(text));
      return;
    }
    let item = state.translationQueueMap.get(text);
    if (!item) {
      item = { text, callbacks: [] };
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
    const batch = state.translationQueue.splice(0, 20);
    for (const item of batch) state.translationQueueMap.delete(item.text);
    if (state.translationQueue.length > 0) {
      state.translationFlushTimer = (nativeSetTimeout || setTimeout)(flushTranslationQueue, 25);
    }
    const texts = batch.map(i => i.text);
    requestTranslateWithStatus(texts).then((res) => {
      const results = res.translations;
      for (let i = 0; i < batch.length; i++) {
        const translated = typeof results[i] === 'string' ? results[i] : batch[i].text;
        // Only cache confirmed translations; never poison cache on error/timeout fallback
        if (res.ok) {
          state.translationCache.set(batch[i].text, translated);
        }
        for (const cb of batch[i].callbacks) {
          try {
            cb(translated);
          } catch (_) {}
        }
      }
    });
  }

  function installRpgTranslationHooks() {
    if (state.rpgHooksInstalled) return;
    if (root.Window_Base && root.Window_Base.prototype &&
        typeof root.Window_Base.prototype.convertEscapeCharacters === 'function') {
      const origConvert = root.Window_Base.prototype.convertEscapeCharacters;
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
        enqueueTranslation(text, () => {});
        return origConvert.call(this, text);
      };
      state.rpgHooksInstalled = true;
    }
  }

  function translateTextNodesIn(container) {
    if (!state.config.translationEnabled || !container || typeof document === 'undefined' || !document.createTreeWalker) return;
    const walker = document.createTreeWalker(container, 4 /* NodeFilter.SHOW_TEXT */);
    let node;
    while ((node = walker.nextNode())) {
      const parent = node.parentNode;
      if (!parent) continue;
      const tag = parent.nodeName;
      if (tag === 'SCRIPT' || tag === 'STYLE' || tag === 'CODE' || tag === 'NOSCRIPT') continue;
      const raw = node.nodeValue;
      if (!raw || !raw.trim() || raw.trim().length < 2) continue;
      if (node.__agtTranslatedFor === raw) continue;
      const capturedNode = node;
      const capturedRaw = raw;
      enqueueTranslation(capturedRaw, (tr) => {
        if (capturedNode.nodeValue === capturedRaw && tr !== capturedRaw) {
          capturedNode.__agtTranslatedFor = tr;
          capturedNode.nodeValue = tr;
        }
      });
    }
  }

  function syncHooks() {
    const adapter = detectAdapter();
    if (state.config.translationEnabled) {
      if (adapter === 'rpgmaker') {
        installRpgTranslationHooks();
      } else if (typeof MutationObserver === 'function' && typeof document !== 'undefined' && document.body && !state.domObserver) {
        const target = (adapter === 'sugarcube' && document.getElementById('passages'))
          || (adapter === 'tyrano' && document.querySelector('.message_inner'))
          || document.body;
        if (target) {
          translateTextNodesIn(target);
          state.domObserver = new MutationObserver((mutations) => {
            if (!state.config.translationEnabled) return;
            for (const m of mutations) {
              if (m.type === 'childList') {
                for (const n of m.addedNodes) {
                  if (n.nodeType === 1) translateTextNodesIn(n);
                  else if (n.nodeType === 3 && n.parentNode) translateTextNodesIn(n.parentNode);
                }
              }
            }
          });
          state.domObserver.observe(target, { childList: true, subtree: true });
        }
      }
    } else if (state.domObserver) {
      state.domObserver.disconnect();
      state.domObserver = null;
    }
  }

  function updateConfig(cfg) {
    if (!cfg || typeof cfg !== 'object') return;
    if (cfg.engineHint !== undefined) state.config.engineHint = String(cfg.engineHint);
    if (cfg.translationEnabled !== undefined) state.config.translationEnabled = !!cfg.translationEnabled;
    if (cfg.demosaicEnabled !== undefined) {
      const nextDemosaic = !!cfg.demosaicEnabled;
      if (nextDemosaic !== state.config.demosaicEnabled) {
        state.config.demosaicEnabled = nextDemosaic;
        handleMosaicApply({ action: nextDemosaic ? 'hide' : 'restoreAll' });
      }
    }
    if (cfg.sourceLang !== undefined) state.config.sourceLang = String(cfg.sourceLang);
    if (cfg.targetLang !== undefined) state.config.targetLang = String(cfg.targetLang);
    syncHooks();
  }

  function dispatch(action, args) {
    try {
      switch (String(action || '')) {
        case 'capabilities': {
          const adapter = detectAdapter();
          return okResult({
            adapter,
            engineHint: state.config.engineHint,
            translationEnabled: state.config.translationEnabled,
            demosaicEnabled: state.config.demosaicEnabled,
            hasTranslateBinding: typeof root.__agtTranslateBatch === 'function',
            capabilities: [
              'capabilities', 'stats.find', 'values.search', 'object.inspect',
              'member.read', 'member.write', 'progression.inspect', 'cheats.apply',
              'mosaic.candidates', 'mosaic.apply', 'speed.set'
            ]
          });
        }
        case 'stats.find':
          return handleStatsFind(args || {});
        case 'values.search':
          return handleValuesSearch(args || {});
        case 'object.inspect':
          return handleObjectInspect(args || {});
        case 'member.read':
          return handleMemberRead(args || {});
        case 'member.write':
          return handleMemberWrite(args || {});
        case 'progression.inspect':
          return handleProgressionInspect();
        case 'cheats.apply':
          return handleCheatsApply(args || {});
        case 'mosaic.candidates':
          return okResult({ adapter: detectAdapter(), candidates: scanMosaicCandidates() });
        case 'mosaic.apply':
          return handleMosaicApply(args || {});
        case 'mosaic.restore':
          return handleMosaicApply(Object.assign({}, args || {}, { action: 'restore' }));
        case 'speed.set':
          return handleSpeedSet(args || {});
        case 'translation.status':
          return okResult({
            enabled: state.config.translationEnabled,
            cacheSize: state.translationCache.size,
            pendingCount: state.pendingTranslations.size,
            rpgHooksInstalled: state.rpgHooksInstalled,
            domObserverActive: !!state.domObserver
          });
        default:
          return errResult('unknown-action: ' + String(action || ''));
      }
    } catch (e) {
      return errResult(e && e.message ? e.message : String(e));
    }
  }

  root.__agtRuntimeInstalled = true;
  root.__agtUpdateConfig = updateConfig;
  root.__agtDispatch = dispatch;
  root.__agtRequestTranslate = requestTranslate;
  root.__agtResolveTranslate = resolveTranslate;

  syncHooks();
  if (state.config.demosaicEnabled) {
    handleMosaicApply({ action: 'hide' });
  }
})();
