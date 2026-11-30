// anonGameTools Web CDP Bridge Runtime (ES2020, Apache-2.0)
// Single source of truth embedded into WebCdpBridge via CMake.
(function () {
  'use strict';

  const root = typeof window !== 'undefined' ? window : globalThis;
  const bootCfg = root.__agtBootstrapConfig || {};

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
    speedMultiplier: 1.0,
    origSceneUpdateMain: null,
    origRaf: null,
    rafAccum: 0,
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

  const MOSAIC_RE = /mosaic|censor|pixelat|モザイク|修正|馬賽克|马赛克|censored/i;
  const FILTER_MOSAIC_RE = /pixelat|mosaic|censor|blur/i;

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

  // ---- Lossless Demosaic (PixiJS + DOM/CSS, NEVER touches disk files) ----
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
    if (parts && MOSAIC_RE.test(parts)) {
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
    if (root.$gameScreen && Array.isArray(root.$gameScreen._pictures)) {
      for (let i = 1; i < root.$gameScreen._pictures.length; i++) {
        const pic = root.$gameScreen._pictures[i];
        if (pic && pic._name && MOSAIC_RE.test(pic._name)) {
          registerMosaicEntry('rpg-picture', pic, 'Picture[' + i + ']:' + pic._name);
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
        if (desc && MOSAIC_RE.test(desc)) {
          registerMosaicEntry('dom-overlay', el, desc.slice(0, 120));
        } else if (filterStr && FILTER_MOSAIC_RE.test(filterStr)) {
          registerMosaicEntry('css-filter', el, (el.tagName || 'EL') + ' filter:' + filterStr);
        }
      }
    }

    const out = [];
    for (const entry of state.mosaicEntries.values()) {
      out.push({
        id: entry.id,
        kind: entry.kind,
        name: entry.name,
        hidden: entry.hidden
      });
    }
    return out;
  }

  function hideMosaicEntry(entry) {
    if (entry.hidden) return false;
    const t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      entry.saved = { enabled: t.enabled };
      t.enabled = false;
    } else if (entry.kind === 'pixi-sprite') {
      entry.saved = { visible: t.visible, alpha: t.alpha };
      t.visible = false;
    } else if (entry.kind === 'rpg-picture') {
      entry.saved = { opacity: t._opacity };
      t._opacity = 0;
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
    if (!entry.hidden || !entry.saved) return false;
    const t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      t.enabled = entry.saved.enabled;
    } else if (entry.kind === 'pixi-sprite') {
      t.visible = entry.saved.visible;
      if (entry.saved.alpha !== undefined) t.alpha = entry.saved.alpha;
    } else if (entry.kind === 'rpg-picture') {
      t._opacity = entry.saved.opacity;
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

  function handleMosaicApply(args) {
    const action = String((args && args.action) || 'hide');
    if (action === 'hide') {
      scanMosaicCandidates();
    }
    const targetIds = (args && Array.isArray(args.ids) && args.ids.length > 0)
      ? args.ids.map(String)
      : Array.from(state.mosaicEntries.keys());

    const affectedIds = [];
    for (const id of targetIds) {
      const entry = state.mosaicEntries.get(id);
      if (!entry) continue;
      const changed = (action === 'restore' || action === 'restoreAll')
        ? restoreMosaicEntry(entry)
        : hideMosaicEntry(entry);
      if (changed) affectedIds.push(id);
    }

    let activeHiddenCount = 0;
    for (const entry of state.mosaicEntries.values()) {
      if (entry.hidden) activeHiddenCount++;
    }
    return okResult({ action, affectedCount: affectedIds.length, affectedIds, activeHiddenCount });
  }

  // ---- Speed control ----
  function handleSpeedSet(args) {
    const mult = Number(args && args.multiplier !== undefined ? args.multiplier : 1.0);
    if (!Number.isFinite(mult) || mult <= 0) return errResult('invalid-multiplier');
    const prev = state.speedMultiplier;
    state.speedMultiplier = mult;
    let mode = 'noop';

    if (root.SceneManager && typeof root.SceneManager.updateMain === 'function') {
      mode = 'rpgmaker-scene';
      if (mult === 1.0) {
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
          accum -= steps;
          if (steps <= 0) return;
          for (let i = 0; i < steps; i++) {
            orig.apply(this, arguments);
          }
        };
      }
    } else if (typeof root.requestAnimationFrame === 'function') {
      mode = 'raf';
      if (mult === 1.0) {
        if (state.origRaf) {
          root.requestAnimationFrame = state.origRaf;
          state.origRaf = null;
        }
      } else {
        if (!state.origRaf) {
          state.origRaf = root.requestAnimationFrame.bind(root);
        }
        const orig = state.origRaf;
        root.requestAnimationFrame = function (cb) {
          return orig(function (ts) {
            cb(ts * state.speedMultiplier);
          });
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
      const timer = setTimeout(() => {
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
        clearTimeout(timer);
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
    clearTimeout(pending.timer);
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
      state.translationFlushTimer = setTimeout(flushTranslationQueue, 25);
    }
  }

  function flushTranslationQueue() {
    state.translationFlushTimer = null;
    if (state.translationQueue.length === 0) return;
    const batch = state.translationQueue.splice(0, 20);
    for (const item of batch) state.translationQueueMap.delete(item.text);
    if (state.translationQueue.length > 0) {
      state.translationFlushTimer = setTimeout(flushTranslationQueue, 25);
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
