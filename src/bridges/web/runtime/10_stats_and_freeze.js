  function expandQueryTokens(query) {
    var q = String(query || '').trim().toLowerCase();
    var tokens = createStrSet();
    if (!q) return tokens;
    tokens.add(q);
    var parts = q.split(/[\s,;|\/]+/);
    var i, g, w;
    for (i = 0; i < parts.length; i++) {
      if (parts[i]) tokens.add(parts[i]);
    }
    for (g = 0; g < STAT_SYNONYMS.length; g++) {
      var group = STAT_SYNONYMS[g];
      var matched = false;
      for (w = 0; w < group.length; w++) {
        var low = group[w].toLowerCase();
        if (q === low || strContains(q, low) || tokens.has(low)) {
          matched = true;
          break;
        }
      }
      if (matched) {
        for (w = 0; w < group.length; w++) {
          tokens.add(group[w].toLowerCase());
        }
      }
    }
    return tokens;
  }

  function matchesTokens(label, tokens) {
    if (tokens.size() === 0) return true;
    var low = String(label || '').toLowerCase();
    if (!low) return false;
    var list = tokens.values();
    var i;
    for (i = 0; i < list.length; i++) {
      if (strContains(low, list[i])) return true;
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

  function getPropertyDescriptorInChain(obj, key) {
    var cur = obj;
    var depth = 0;
    while (cur !== null && cur !== undefined && depth < 16) {
      var desc;
      try {
        desc = Object.getOwnPropertyDescriptor(cur, key);
      } catch (_) {
        return null;
      }
      if (desc) return desc;
      try {
        cur = Object.getPrototypeOf(cur);
      } catch (_) {
        return null;
      }
      depth += 1;
    }
    return null;
  }

  // T1 Fields-Only (G1): read plain data properties without invoking accessor (get/set) descriptors.
  function readDataPropertySafe(obj, key) {
    var desc = getPropertyDescriptorInChain(obj, key);
    if (!desc) return { ok: false, value: undefined };
    if (typeof desc.get === 'function' || typeof desc.set === 'function') {
      return { ok: false, accessor: true, value: undefined };
    }
    return { ok: true, value: desc.value };
  }

  function readDataValueSafe(obj, key, fallback) {
    if (obj === null || obj === undefined || (typeof obj !== 'object' && typeof obj !== 'function')) {
      return fallback;
    }
    var rd = readDataPropertySafe(obj, key);
    return rd.ok ? rd.value : fallback;
  }

  function isDomNodeSafe(v) {
    if (!v || typeof v !== 'object') return false;
    var nodeCtor = readDataValueSafe(root, 'Node', null);
    if (typeof nodeCtor === 'function') {
      try {
        if (v instanceof nodeCtor) return true;
      } catch (_) {}
    }
    return typeof readDataValueSafe(v, 'nodeType', null) === 'number';
  }

  function walkObjectPrimitives(obj, basePath, maxDepth, maxItems, visitor, visited, depth) {
    if (!obj || typeof obj !== 'object') return;
    if (depth > maxDepth) return;
    if (visited.has(obj)) return;
    visited.add(obj);

    var keys;
    try {
      keys = Object.keys(obj);
    } catch (_) {
      return;
    }
    var i;
    for (i = 0; i < keys.length; i++) {
      if (visitor.count >= maxItems) return;
      var k = keys[i];
      if (strStartsWith(k, '__agt')) continue;
      var rd = readDataPropertySafe(obj, k);
      if (!rd.ok) continue;
      var v = rd.value;
      if (v === undefined || typeof v === 'function') continue;
      var childPath = formatPath(basePath, Array.isArray(obj) ? Number(k) : k);
      if (isPrimitive(v)) {
        visitor.onPrimitive(childPath, k, v);
      } else if (depth < maxDepth && typeof v === 'object' && v !== null) {
        // Skip DOM nodes in generic walk without invoking accessor getters
        if (isDomNodeSafe(v)) continue;
        walkObjectPrimitives(v, childPath, maxDepth, maxItems, visitor, visited, depth + 1);
      }
    }
  }

  function getGenericStateRoots() {
    var roots = [];
    var keys = [];
    try {
      keys = Object.keys(root);
    } catch (_) {}
    var i;
    for (i = 0; i < keys.length; i++) {
      var k = keys[i];
      if (SKIP_GLOBALS.has(k) || strStartsWith(k, '__agt') || strStartsWith(k, 'webkit') || strStartsWith(k, 'on')) {
        continue;
      }
      var rd = readDataPropertySafe(root, k);
      if (!rd.ok) continue;
      var v = rd.value;
      if (v === null || v === undefined || typeof v === 'function') continue;
      if (typeof v === 'object' && isDomNodeSafe(v)) continue;
      roots.push({ name: k, value: v });
    }
    return roots;
  }

  function handleStatsFind(args) {
    var adapter = detectAdapter();
    var query = String((args && args.query) || '');
    var rawOff = Number(args && args.offset);
    var offset = (isFiniteNum(rawOff) && rawOff > 0) ? Math.floor(rawOff) : 0;
    var rawMax = Number(args && args.maxResults);
    var maxResults = Math.min(Math.max((isFiniteNum(rawMax) && rawMax > 0) ? Math.floor(rawMax) : 40, 1), 257);
    var hardCap = 2000;
    var stopTarget = Math.min(offset + maxResults, hardCap + 1);
    var hasCurVal = !!(args && args.currentValue !== undefined && args.currentValue !== null && args.currentValue !== '');
    var curValTarget = hasCurVal ? args.currentValue : undefined;
    var tokens = expandQueryTokens(query);
    var matches = [];
    var seen = createStrSet();
    var totalSeen = 0;
    var truncated = false;

    function addMatch(path, name, value, label) {
      if (seen.has(path)) return false;
      if (!isPrimitive(value)) return false;
      if (hasCurVal && !valueMatches(value, curValTarget, 0.01, false)) {
        if (String(value).toLowerCase() !== String(curValTarget).toLowerCase()) return false;
      }
      seen.add(path);
      if (totalSeen >= hardCap) {
        truncated = true;
        return false;
      }
      totalSeen++;
      if (totalSeen <= offset) return true;
      if (matches.length >= maxResults) return false;
      matches.push({
        path: path,
        name: name,
        label: label || name,
        value: safeValueSummary(value),
        type: value === null ? 'null' : typeof value,
        adapter: adapter,
        writable: true
      });
      return true;
    }

    var i, j;
    if (adapter === 'rpgmaker') {
      var party = readDataValueSafe(root, '$gameParty', null);
      if (party && typeof party === 'object') {
        if (matchesTokens('gold money coin', tokens)) {
          var goldRd = readDataPropertySafe(party, '_gold');
          if (goldRd.ok) {
            addMatch('$gameParty._gold', '_gold', goldRd.value, 'Party Gold');
          }
        }
        if (matchesTokens('steps walk', tokens)) {
          var stepsRd = readDataPropertySafe(party, '_steps');
          if (stepsRd.ok) {
            addMatch('$gameParty._steps', '_steps', stepsRd.value, 'Party Steps');
          }
        }
      }
      var gameActors = readDataValueSafe(root, '$gameActors', null);
      var actors = readDataValueSafe(gameActors, '_data', null);
      if (Array.isArray(actors)) {
        var fields = [
          ['_hp', 'hp health life'],
          ['_mp', 'mp mana sp'],
          ['_tp', 'tp'],
          ['_level', 'level lv']
        ];
        for (i = 1; i < actors.length && matches.length < maxResults && !truncated; i++) {
          var actorRd = readDataPropertySafe(actors, i);
          if (!actorRd.ok || !actorRd.value || typeof actorRd.value !== 'object') continue;
          var a = actorRd.value;
          var nameRd = readDataPropertySafe(a, '_name');
          var actorName = (nameRd.ok && typeof nameRd.value === 'string' && nameRd.value)
            ? nameRd.value
            : ('Actor#' + i);
          for (j = 0; j < fields.length; j++) {
            var f = fields[j][0];
            var alias = fields[j][1];
            var fieldRd = readDataPropertySafe(a, f);
            if (fieldRd.ok && fieldRd.value !== undefined && matchesTokens(actorName + ' ' + f + ' ' + alias, tokens)) {
              addMatch('$gameActors._data[' + i + '].' + f, f, fieldRd.value, actorName + ' ' + f);
            }
          }
        }
      }
      var dataSys = readDataValueSafe(root, '$dataSystem', null);
      var gameVars = readDataValueSafe(root, '$gameVariables', null);
      var vars = readDataValueSafe(gameVars, '_data', null);
      if (Array.isArray(vars)) {
        var sysVarsRaw = readDataValueSafe(dataSys, 'variables', null);
        var sysVars = Array.isArray(sysVarsRaw) ? sysVarsRaw : [];
        for (i = 1; i < vars.length && matches.length < maxResults && !truncated; i++) {
          var valRd = readDataPropertySafe(vars, i);
          if (!valRd.ok || valRd.value === undefined || valRd.value === null) continue;
          var vNameRaw = readDataValueSafe(sysVars, i, '');
          var vName = vNameRaw || ('Variable_' + i);
          if (matchesTokens(vName, tokens)) {
            addMatch('$gameVariables._data[' + i + ']', vName, valRd.value, 'Var[' + i + '] ' + vName);
          }
        }
      }
      var gameSws = readDataValueSafe(root, '$gameSwitches', null);
      var sws = readDataValueSafe(gameSws, '_data', null);
      if (Array.isArray(sws)) {
        var sysSwRaw = readDataValueSafe(dataSys, 'switches', null);
        var sysSw = Array.isArray(sysSwRaw) ? sysSwRaw : [];
        for (i = 1; i < sws.length && matches.length < maxResults && !truncated; i++) {
          var svalRd = readDataPropertySafe(sws, i);
          if (!svalRd.ok || svalRd.value === undefined || svalRd.value === null) continue;
          var sNameRaw = readDataValueSafe(sysSw, i, '');
          var sName = sNameRaw || ('Switch_' + i);
          if (matchesTokens(sName, tokens)) {
            addMatch('$gameSwitches._data[' + i + ']', sName, !!svalRd.value, 'Switch[' + i + '] ' + sName);
          }
        }
      }
    } else if (adapter === 'sugarcube') {
      var visitedSc = createObjSet();
      var visitorSc = {
        count: 0,
        onPrimitive: function (path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count = truncated ? stopTarget : totalSeen;
          }
        }
      };
      var scRoot = readDataValueSafe(root, 'SugarCube', null);
      var scState = readDataValueSafe(scRoot, 'State', null);
      var scVars = readDataValueSafe(scState, 'variables', null);
      var scTemp = readDataValueSafe(scState, 'temporary', null);
      if (scVars) {
        walkObjectPrimitives(scVars, 'SugarCube.State.variables', 3, stopTarget, visitorSc, visitedSc, 0);
      }
      if (scTemp) {
        walkObjectPrimitives(scTemp, 'SugarCube.State.temporary', 2, stopTarget, visitorSc, visitedSc, 0);
      }
    } else if (adapter === 'tyrano') {
      var visitedTy = createObjSet();
      var visitorTy = {
        count: 0,
        onPrimitive: function (path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count = truncated ? stopTarget : totalSeen;
          }
        }
      };
      var tyRoot = readDataValueSafe(root, 'TYRANO', null);
      var kag = readDataValueSafe(tyRoot, 'kag', null);
      var kagStat = readDataValueSafe(kag, 'stat', null);
      var kagVar = readDataValueSafe(kag, 'variable', null);
      var kagF = readDataValueSafe(kagStat, 'f', null);
      var kagSf = readDataValueSafe(kagVar, 'sf', null);
      var kagTf = readDataValueSafe(kagVar, 'tf', null);
      if (kagF) walkObjectPrimitives(kagF, 'TYRANO.kag.stat.f', 3, stopTarget, visitorTy, visitedTy, 0);
      if (kagSf) walkObjectPrimitives(kagSf, 'TYRANO.kag.variable.sf', 3, stopTarget, visitorTy, visitedTy, 0);
      if (kagTf) walkObjectPrimitives(kagTf, 'TYRANO.kag.variable.tf', 2, stopTarget, visitorTy, visitedTy, 0);
    } else {
      var visitedGen = createObjSet();
      var visitorGen = {
        count: 0,
        onPrimitive: function (path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count = truncated ? stopTarget : totalSeen;
          }
        }
      };
      var genericRoots = getGenericStateRoots();
      for (i = 0; i < genericRoots.length && matches.length < maxResults && !truncated; i++) {
        var r = genericRoots[i];
        if (isPrimitive(r.value)) {
          if (matchesTokens(r.name, tokens)) {
            addMatch(r.name, r.name, r.value, r.name);
          }
        } else {
          walkObjectPrimitives(r.value, r.name, 3, stopTarget, visitorGen, visitedGen, 0);
        }
      }
    }

    var outRes = {
      adapter: adapter,
      query: query,
      offset: offset,
      offsetApplied: true,
      totalCandidates: totalSeen,
      count: matches.length,
      matches: matches
    };
    if (truncated) outRes.truncated = true;
    return okResult(outRes);
  }

  function valueMatches(actual, target, tolerance, substring) {
    if (typeof target === 'number') {
      if (typeof actual !== 'number' || !isFiniteNum(actual)) return false;
      return Math.abs(actual - target) <= tolerance;
    }
    if (typeof target === 'boolean') {
      return actual === target;
    }
    if (typeof target === 'string') {
      if (typeof actual !== 'string') return false;
      return substring ? strContains(actual.toLowerCase(), target.toLowerCase()) : actual === target;
    }
    return actual === target;
  }

  function handleValuesSearch(args) {
    var adapter = detectAdapter();
    var target = args ? args.value : undefined;
    var searchId = args && args.searchId ? String(args.searchId) : '';
    var tolerance = args && typeof args.tolerance === 'number' ? args.tolerance : 1e-6;
    var substring = !!(args && args.substring);
    var rawOff = Number(args && args.offset);
    var offset = (isFiniteNum(rawOff) && rawOff > 0) ? Math.floor(rawOff) : 0;
    var rawMax = Number(args && args.maxResults);
    var maxResults = Math.min(Math.max((isFiniteNum(rawMax) && rawMax > 0) ? Math.floor(rawMax) : 50, 1), 257);
    var maxCandidates = 2000;

    var candidates = [];
    var i;
    if (searchId && state.searchSessions.has(searchId)) {
      var sessEntry = state.searchSessions.get(searchId);
      var prevPaths = Array.isArray(sessEntry) ? sessEntry : (sessEntry.paths || []);
      var sessTruncated = !Array.isArray(sessEntry) && !!sessEntry.truncated;
      var hasTarget = (target !== undefined);
      if (!hasTarget) {
        // Pure O(pageSize) cursor paging directly over cached paths (T1 fields-only)
        for (i = offset; i < prevPaths.length && candidates.length < maxResults; i++) {
          var p0 = prevPaths[i];
          var rd0 = readPathFieldsOnly(p0);
          if (rd0.ok) {
            candidates.push({
              path: p0,
              value: safeValueSummary(rd0.value),
              type: rd0.value === null ? 'null' : typeof rd0.value
            });
          }
        }
        var pageOut = {
          adapter: adapter,
          searchId: searchId,
          offset: offset,
          offsetApplied: true,
          totalCandidates: prevPaths.length,
          count: candidates.length,
          matches: candidates
        };
        if (sessTruncated) pageOut.truncated = true;
        return okResult(pageOut);
      }
      for (i = 0; i < prevPaths.length; i++) {
        var p = prevPaths[i];
        var rd = readPathFieldsOnly(p);
        if (rd.ok && valueMatches(rd.value, target, tolerance, substring)) {
          candidates.push({
            path: p,
            value: safeValueSummary(rd.value),
            type: rd.value === null ? 'null' : typeof rd.value
          });
        }
      }
      var nextPaths = [];
      for (i = 0; i < candidates.length; i++) nextPaths.push(candidates[i].path);
      state.searchSessions.set(searchId, { paths: nextPaths, truncated: sessTruncated });
      var narrowedSlice = candidates.slice(offset, offset + maxResults);
      var narrowedOut = {
        adapter: adapter,
        searchId: searchId,
        offset: offset,
        offsetApplied: true,
        totalCandidates: candidates.length,
        count: narrowedSlice.length,
        matches: narrowedSlice
      };
      if (sessTruncated) narrowedOut.truncated = true;
      return okResult(narrowedOut);
    }

    var visited = createObjSet();
    var seenPaths = createStrSet();
    var hitCap = false;
    var visitor = {
      count: 0,
      onPrimitive: function (path, _key, val) {
        if (seenPaths.has(path)) return;
        if (valueMatches(val, target, tolerance, substring)) {
          seenPaths.add(path);
          if (candidates.length >= maxCandidates) {
            hitCap = true;
            this.count = maxCandidates + 1;
            return;
          }
          candidates.push({ path: path, value: safeValueSummary(val), type: val === null ? 'null' : typeof val });
          this.count++;
        }
      }
    };

    var walkLimit = maxCandidates + 1;
    if (adapter === 'rpgmaker') {
      var vsParty = readDataValueSafe(root, '$gameParty', null);
      var vsActors = readDataValueSafe(root, '$gameActors', null);
      var vsVars = readDataValueSafe(root, '$gameVariables', null);
      var vsSws = readDataValueSafe(root, '$gameSwitches', null);
      if (vsParty) walkObjectPrimitives(vsParty, '$gameParty', 3, walkLimit, visitor, visited, 0);
      if (vsActors) walkObjectPrimitives(vsActors, '$gameActors', 3, walkLimit, visitor, visited, 0);
      if (vsVars) walkObjectPrimitives(vsVars, '$gameVariables', 2, walkLimit, visitor, visited, 0);
      if (vsSws) walkObjectPrimitives(vsSws, '$gameSwitches', 2, walkLimit, visitor, visited, 0);
    } else if (adapter === 'sugarcube') {
      var vsSc = readDataValueSafe(root, 'SugarCube', null);
      var vsScState = readDataValueSafe(vsSc, 'State', null);
      var vsScVars = readDataValueSafe(vsScState, 'variables', null);
      var vsScTemp = readDataValueSafe(vsScState, 'temporary', null);
      if (vsScVars) walkObjectPrimitives(vsScVars, 'SugarCube.State.variables', 4, walkLimit, visitor, visited, 0);
      if (vsScTemp) walkObjectPrimitives(vsScTemp, 'SugarCube.State.temporary', 3, walkLimit, visitor, visited, 0);
    } else if (adapter === 'tyrano') {
      var vsTy = readDataValueSafe(root, 'TYRANO', null);
      var vsKag = readDataValueSafe(vsTy, 'kag', null);
      var vsStat = readDataValueSafe(vsKag, 'stat', null);
      var vsVar = readDataValueSafe(vsKag, 'variable', null);
      var vsF = readDataValueSafe(vsStat, 'f', null);
      var vsSf = readDataValueSafe(vsVar, 'sf', null);
      var vsTf = readDataValueSafe(vsVar, 'tf', null);
      if (vsF) walkObjectPrimitives(vsF, 'TYRANO.kag.stat.f', 4, walkLimit, visitor, visited, 0);
      if (vsSf) walkObjectPrimitives(vsSf, 'TYRANO.kag.variable.sf', 4, walkLimit, visitor, visited, 0);
      if (vsTf) walkObjectPrimitives(vsTf, 'TYRANO.kag.variable.tf', 3, walkLimit, visitor, visited, 0);
    } else {
      var genericRoots = getGenericStateRoots();
      for (i = 0; i < genericRoots.length; i++) {
        var r = genericRoots[i];
        if (isPrimitive(r.value)) {
          visitor.onPrimitive(r.name, r.name, r.value);
        } else {
          walkObjectPrimitives(r.value, r.name, 4, walkLimit, visitor, visited, 0);
        }
      }
    }

    var newId = 'ws_' + (state.searchSeq++);
    if (state.searchSessions.size() >= 16) {
      var sessKeys = state.searchSessions.keys();
      if (sessKeys.length > 0) state.searchSessions.del(sessKeys[0]);
    }
    var candPaths = [];
    for (i = 0; i < candidates.length; i++) candPaths.push(candidates[i].path);
    state.searchSessions.set(newId, { paths: candPaths, truncated: hitCap });

    var freshSlice = candidates.slice(offset, offset + maxResults);
    var freshOut = {
      adapter: adapter,
      searchId: newId,
      offset: offset,
      offsetApplied: true,
      totalCandidates: candidates.length,
      count: freshSlice.length,
      matches: freshSlice
    };
    if (hitCap) freshOut.truncated = true;
    return okResult(freshOut);
  }

  // T1 Fields-Only (G1): resolve path hop-by-hop via property descriptors without invoking any getter.
  function readPathFieldsOnly(pathStr) {
    var segs = parsePath(pathStr);
    if (!segs || segs.length === 0) return { ok: true, value: root };
    var cur = root;
    var i;
    for (i = 0; i < segs.length; i++) {
      if (cur === null || cur === undefined || (typeof cur !== 'object' && typeof cur !== 'function')) {
        return { ok: false, error: 'path-not-found: ' + pathStr };
      }
      var rd = readDataPropertySafe(cur, segs[i]);
      if (!rd.ok) {
        return {
          ok: false,
          accessor: !!rd.accessor,
          error: (rd.accessor ? 'accessor-skipped: ' : 'path-not-found: ') + pathStr
        };
      }
      cur = rd.value;
    }
    return { ok: true, value: cur };
  }

  function resolveObjectForCdp(path) {
    if (!path) return root;
    var rd = readPathFieldsOnly(String(path));
    return rd.ok ? rd.value : undefined;
  }

  function parseInspectCursor(cursor, expectedPath, expectedLen) {
    if (!cursor) return { ok: true, index: 0 };
    var s = String(cursor);
    if (!strStartsWith(s, 'v1:')) return { ok: false };
    var body = s.slice(3);
    var lastSep = body.lastIndexOf(':');
    if (lastSep <= 0 || lastSep >= body.length - 1) return { ok: false };
    var prevSep = body.lastIndexOf(':', lastSep - 1);
    if (prevSep < 0) return { ok: false };
    var curPath = body.slice(0, prevSep);
    var curLen = Number(body.slice(prevSep + 1, lastSep));
    var curIdx = Number(body.slice(lastSep + 1));
    if (curPath !== expectedPath || !isIntegerNum(curLen) || curLen !== expectedLen || !isIntegerNum(curIdx) || curIdx < 0) {
      return { ok: false };
    }
    return { ok: true, index: curIdx };
  }

  function handleObjectInspect(args) {
    var path = args && args.path ? String(args.path) : '';
    var rawPageSize = args && args.pageSize !== undefined ? Number(args.pageSize) : 32;
    if (!isFiniteNum(rawPageSize)) rawPageSize = 32;
    var pageSize = Math.min(Math.max(Math.floor(rawPageSize), 1), 256);
    var cursor = args && args.cursor ? String(args.cursor).trim() : '';
    var target = root;
    if (path) {
      var rd = readPathFieldsOnly(path);
      if (!rd.ok) return errResult(rd.error || ('path-not-found: ' + path));
      target = rd.value;
    }
    if (target === null || typeof target !== 'object') {
      return okResult({
        path: path,
        type: target === null ? 'null' : typeof target,
        value: safeValueSummary(target),
        items: [],
        pageInfo: { hasNextPage: false, endCursor: '', totalKnown: 0 }
      });
    }
    var keys = [];
    try {
      keys = Object.keys(target);
    } catch (_) {}
    var parsed = parseInspectCursor(cursor, path, keys.length);
    if (!parsed.ok) return errResult('cursor-stale');
    var startIdx = parsed.index;
    var items = [];
    var hasNextPage = false;
    var nextIdx = keys.length;
    var i;
    for (i = startIdx; i < keys.length; i++) {
      var k = keys[i];
      if (!path && (SKIP_GLOBALS.has(k) || strStartsWith(k, '__agt'))) continue;
      var propRd = readDataPropertySafe(target, k);
      if (!propRd.ok) continue;
      var v = propRd.value;
      if (typeof v === 'function') continue;
      if (items.length >= pageSize) {
        hasNextPage = true;
        nextIdx = i;
        break;
      }
      items.push({
        name: k,
        path: formatPath(path, Array.isArray(target) ? Number(k) : k),
        type: v === null ? 'null' : typeof v,
        value: safeValueSummary(v)
      });
    }
    return okResult({
      path: path,
      type: Array.isArray(target) ? 'array' : 'object',
      items: items,
      pageInfo: {
        hasNextPage: hasNextPage,
        endCursor: hasNextPage ? ('v1:' + path + ':' + keys.length + ':' + nextIdx) : '',
        totalKnown: keys.length
      }
    });
  }

  function handleMemberRead(args) {
    var path = String((args && args.path) || '');
    if (!path) return errResult('missing-path');
    var rd = readByPath(path);
    return okResult({
      path: path,
      exists: rd.exists,
      value: rd.exists ? safeValueSummary(rd.value) : null,
      type: rd.type || 'undefined',
      frozen: state.freezes.has(path)
    });
  }

  function handleMemberWrite(args) {
    var path = String((args && args.path) || '');
    if (!path) return errResult('missing-path');
    var wr = writeByPath(path, args.value, { refresh: !!args.refresh });
    if (!wr.ok) return errResult(wr.error);
    if (args.freeze === true) {
      setFreeze(path, args.value);
    } else if (args.freeze === false) {
      removeFreeze(path);
    }
    return okResult({
      path: path,
      previousValue: wr.previousValue,
      value: wr.value,
      verified: wr.verified,
      frozen: state.freezes.has(path)
    });
  }

  function handleProgressionInspect() {
    var adapter = detectAdapter();
    var i;
    if (adapter === 'rpgmaker') {
      var gameMap = readDataValueSafe(root, '$gameMap', null);
      var mapId = readDataValueSafe(gameMap, '_mapId', 0);
      var dataMapInfos = readDataValueSafe(root, '$dataMapInfos', null);
      var mapInfo = (dataMapInfos && mapId !== undefined && mapId !== null)
        ? readDataValueSafe(dataMapInfos, mapId, null)
        : null;
      var mapName = readDataValueSafe(mapInfo, 'name', '') || '';
      var dataSys = readDataValueSafe(root, '$dataSystem', null);
      var sysSwRaw = readDataValueSafe(dataSys, 'switches', null);
      var sysSw = Array.isArray(sysSwRaw) ? sysSwRaw : [];
      var sysVarRaw = readDataValueSafe(dataSys, 'variables', null);
      var sysVar = Array.isArray(sysVarRaw) ? sysVarRaw : [];
      var switches = [];
      var gameSw = readDataValueSafe(root, '$gameSwitches', null);
      var swData = readDataValueSafe(gameSw, '_data', null);
      if (Array.isArray(swData)) {
        for (i = 1; i < swData.length && switches.length < 60; i++) {
          var swRd = readDataPropertySafe(swData, i);
          if (!swRd.ok) continue;
          var swName = readDataValueSafe(sysSw, i, '') || '';
          if (swRd.value || swName) {
            switches.push({ id: i, name: swName, value: !!swRd.value });
          }
        }
      }
      var variables = [];
      var gameVar = readDataValueSafe(root, '$gameVariables', null);
      var varData = readDataValueSafe(gameVar, '_data', null);
      if (Array.isArray(varData)) {
        for (i = 1; i < varData.length && variables.length < 60; i++) {
          var varRd = readDataPropertySafe(varData, i);
          if (!varRd.ok) continue;
          var val = varRd.value;
          var varName = readDataValueSafe(sysVar, i, '') || '';
          if (val !== undefined && val !== null && (val !== 0 || varName)) {
            variables.push({ id: i, name: varName, value: safeValueSummary(val) });
          }
        }
      }
      var gamePlayer = readDataValueSafe(root, '$gamePlayer', null);
      var playerX = null;
      var playerY = null;
      if (gamePlayer && typeof gamePlayer === 'object') {
        var pxRd = readDataPropertySafe(gamePlayer, 'x');
        if (!pxRd.ok) pxRd = readDataPropertySafe(gamePlayer, '_x');
        if (pxRd.ok && pxRd.value !== undefined) playerX = pxRd.value;
        var pyRd = readDataPropertySafe(gamePlayer, 'y');
        if (!pyRd.ok) pyRd = readDataPropertySafe(gamePlayer, '_y');
        if (pyRd.ok && pyRd.value !== undefined) playerY = pyRd.value;
      }
      var gameParty = readDataValueSafe(root, '$gameParty', null);
      var goldRd = (gameParty && typeof gameParty === 'object')
        ? readDataPropertySafe(gameParty, '_gold')
        : { ok: false, value: null };
      return okResult({
        adapter: adapter,
        mapId: mapId,
        mapName: mapName,
        playerX: playerX,
        playerY: playerY,
        gold: goldRd.ok ? goldRd.value : null,
        switches: switches,
        variables: variables
      });
    }
    if (adapter === 'sugarcube') {
      var scRoot = readDataValueSafe(root, 'SugarCube', null);
      var scState = readDataValueSafe(scRoot, 'State', null);
      var varsRaw = readDataValueSafe(scState, 'variables', null);
      var vars = (varsRaw && typeof varsRaw === 'object') ? varsRaw : {};
      var snapshot = {};
      var allKeys = [];
      try {
        allKeys = Object.keys(vars);
      } catch (_) {}
      var keys = allKeys.slice(0, 60);
      for (i = 0; i < keys.length; i++) {
        var kRd = readDataPropertySafe(vars, keys[i]);
        if (kRd.ok) {
          snapshot[keys[i]] = safeValueSummary(kRd.value);
        }
      }
      return okResult({
        adapter: adapter,
        title: typeof document !== 'undefined' ? document.title : '',
        passage: readDataValueSafe(scState, 'passage', '') || '',
        turns: readDataValueSafe(scState, 'turns', 0) || 0,
        variableCount: allKeys.length,
        variables: snapshot
      });
    }
    if (adapter === 'tyrano') {
      var tyRoot = readDataValueSafe(root, 'TYRANO', null);
      var kag = readDataValueSafe(tyRoot, 'kag', null);
      var kagStat = readDataValueSafe(kag, 'stat', null);
      var kagVar = readDataValueSafe(kag, 'variable', null);
      var fRaw = readDataValueSafe(kagStat, 'f', null);
      var sfRaw = readDataValueSafe(kagVar, 'sf', null);
      var f = (fRaw && typeof fRaw === 'object') ? fRaw : {};
      var sf = (sfRaw && typeof sfRaw === 'object') ? sfRaw : {};
      var fKeys = [];
      try {
        fKeys = Object.keys(f).slice(0, 60);
      } catch (_) {}
      var sfKeys = [];
      try {
        sfKeys = Object.keys(sf).slice(0, 60);
      } catch (_) {}
      return okResult({
        adapter: adapter,
        scenario: readDataValueSafe(kagStat, 'current_scenario', '') || '',
        label: readDataValueSafe(kagStat, 'current_label', '') || '',
        fKeys: fKeys,
        sfKeys: sfKeys
      });
    }
    var gRoots = getGenericStateRoots().slice(0, 40);
    var rootNames = [];
    for (i = 0; i < gRoots.length; i++) rootNames.push(gRoots[i].name);
    return okResult({
      adapter: adapter,
      title: typeof document !== 'undefined' ? document.title : '',
      url: typeof location !== 'undefined' ? location.href : '',
      roots: rootNames
    });
  }

  function findRpgDataItem(list, spec) {
    if (!Array.isArray(list)) return null;
    if (spec.id !== undefined && list[Number(spec.id)]) return list[Number(spec.id)];
    if (spec.name) {
      var needle = String(spec.name).toLowerCase();
      var i;
      for (i = 1; i < list.length; i++) {
        if (list[i] && strContains(String(list[i].name || '').toLowerCase(), needle)) {
          return list[i];
        }
      }
    }
    return null;
  }

  function handleCheatsApply(args) {
    var applied = [];
    var errors = [];
    if (!args || typeof args !== 'object') return errResult('invalid-args');
    var i, j;

    if (args.unfreezeAll) {
      clearAllFreezes();
      applied.push({ action: 'unfreezeAll' });
    }
    if (Array.isArray(args.unfreeze)) {
      for (i = 0; i < args.unfreeze.length; i++) {
        var up = args.unfreeze[i];
        if (up === '*') clearAllFreezes();
        else removeFreeze(String(up));
        applied.push({ action: 'unfreeze', path: String(up) });
      }
    }
    if (Array.isArray(args.batchWrite)) {
      for (i = 0; i < args.batchWrite.length; i++) {
        var item = args.batchWrite[i];
        var p = String(item.path || '');
        var mode = String(item.operation || item.mode || 'set').toLowerCase();
        var writeVal = item.value;
        if (mode === 'add') {
          var cur = readByPath(p);
          var delta = Number(item.value);
          if (!cur.exists || typeof cur.value !== 'number' || !isFiniteNum(cur.value) || !isFiniteNum(delta)) {
            errors.push({ path: p, error: cur.exists ? 'not-numeric-for-add' : (cur.error || 'path-not-found') });
            continue;
          }
          writeVal = cur.value + delta;
        }
        var res = writeByPath(p, writeVal, { refresh: !!item.refresh });
        if (res.ok) {
          if (item.freeze) setFreeze(p, res.value);
          applied.push({
            action: 'write',
            operation: mode,
            path: p,
            previousValue: res.previousValue,
            value: res.value,
            verified: res.verified
          });
        } else {
          errors.push({ path: p, error: res.error });
        }
      }
    }
    if (Array.isArray(args.freeze)) {
      for (i = 0; i < args.freeze.length; i++) {
        var fitem = args.freeze[i];
        var fp = String(fitem.path || '');
        var fres = writeByPath(fp, fitem.value, { refresh: false });
        if (fres.ok) {
          setFreeze(fp, fitem.value);
          applied.push({ action: 'freeze', path: fp, value: fres.value });
        } else {
          errors.push({ path: fp, error: fres.error });
        }
      }
    }

    // RPG Maker shortcuts
    if (args.gold !== undefined && root.$gameParty) {
      root.$gameParty._gold = Number(args.gold);
      applied.push({ action: 'gold', value: root.$gameParty._gold });
    }
    var grantList = [
      ['items', root.$dataItems],
      ['weapons', root.$dataWeapons],
      ['armors', root.$dataArmors]
    ];
    for (i = 0; i < grantList.length; i++) {
      var key = grantList[i][0];
      var dataList = grantList[i][1];
      if (Array.isArray(args[key]) && root.$gameParty && typeof root.$gameParty.gainItem === 'function') {
        for (j = 0; j < args[key].length; j++) {
          var spec = args[key][j];
          var foundItem = findRpgDataItem(dataList, spec);
          if (foundItem) {
            var amt = Number(spec.amount !== undefined ? spec.amount : 1);
            root.$gameParty.gainItem(foundItem, amt);
            applied.push({ action: key, id: foundItem.id, name: foundItem.name, amount: amt });
          } else {
            errors.push({ action: key, error: 'item-not-found', spec: spec });
          }
        }
      }
    }
    if (args.actor && root.$gameActors) {
      var aSpec = args.actor;
      var actor = aSpec.actorId !== undefined && typeof root.$gameActors.actor === 'function'
        ? root.$gameActors.actor(Number(aSpec.actorId))
        : (root.$gameParty && typeof root.$gameParty.leader === 'function' ? root.$gameParty.leader() : null);
      if (actor) {
        if (aSpec.recoverAll && typeof actor.recoverAll === 'function') actor.recoverAll();
        if (aSpec.hp !== undefined) actor._hp = Number(aSpec.hp);
        if (aSpec.mp !== undefined) actor._mp = Number(aSpec.mp);
        if (aSpec.level !== undefined) actor._level = Number(aSpec.level);
        if (aSpec.exp !== undefined && actor._exp && typeof actor._exp === 'object') {
          var cid = actor._classId || 1;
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
      applied: applied,
      errors: errors,
      activeFreezes: state.freezes.keys()
    });
  }

