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
      var v;
      try {
        v = obj[k];
      } catch (_) {
        continue;
      }
      if (v === undefined || typeof v === 'function') continue;
      var childPath = formatPath(basePath, Array.isArray(obj) ? Number(k) : k);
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
      var v;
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
    var adapter = detectAdapter();
    var query = String((args && args.query) || '');
    var maxResults = Math.min(Math.max(Number((args && args.maxResults) || 40), 1), 200);
    var tokens = expandQueryTokens(query);
    var matches = [];
    var seen = createStrSet();

    function addMatch(path, name, value, label) {
      if (matches.length >= maxResults || seen.has(path)) return;
      if (!isPrimitive(value)) return;
      seen.add(path);
      matches.push({
        path: path,
        name: name,
        label: label || name,
        value: safeValueSummary(value),
        type: value === null ? 'null' : typeof value,
        adapter: adapter,
        writable: true
      });
    }

    var i, j;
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
        var actors = root.$gameActors._data;
        var fields = [
          ['_hp', 'hp health life'],
          ['_mp', 'mp mana sp'],
          ['_tp', 'tp'],
          ['_level', 'level lv']
        ];
        for (i = 1; i < actors.length && matches.length < maxResults; i++) {
          var a = actors[i];
          if (!a) continue;
          var actorName = typeof a.name === 'function' ? a.name() : (a._name || ('Actor#' + i));
          for (j = 0; j < fields.length; j++) {
            var f = fields[j][0];
            var alias = fields[j][1];
            if (a[f] !== undefined && matchesTokens(actorName + ' ' + f + ' ' + alias, tokens)) {
              addMatch('$gameActors._data[' + i + '].' + f, f, a[f], actorName + ' ' + f);
            }
          }
        }
      }
      if (root.$gameVariables && Array.isArray(root.$gameVariables._data)) {
        var sysVars = (root.$dataSystem && Array.isArray(root.$dataSystem.variables)) ? root.$dataSystem.variables : [];
        var vars = root.$gameVariables._data;
        for (i = 1; i < vars.length && matches.length < maxResults; i++) {
          var val = vars[i];
          if (val === undefined || val === null) continue;
          var vName = sysVars[i] || ('Variable_' + i);
          if (matchesTokens(vName, tokens)) {
            addMatch('$gameVariables._data[' + i + ']', vName, val, 'Var[' + i + '] ' + vName);
          }
        }
      }
      if (root.$gameSwitches && Array.isArray(root.$gameSwitches._data)) {
        var sysSw = (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) ? root.$dataSystem.switches : [];
        var sws = root.$gameSwitches._data;
        for (i = 1; i < sws.length && matches.length < maxResults; i++) {
          var sval = sws[i];
          if (sval === undefined || sval === null) continue;
          var sName = sysSw[i] || ('Switch_' + i);
          if (matchesTokens(sName, tokens)) {
            addMatch('$gameSwitches._data[' + i + ']', sName, !!sval, 'Switch[' + i + '] ' + sName);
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
            this.count++;
          }
        }
      };
      if (root.SugarCube.State.variables) {
        walkObjectPrimitives(root.SugarCube.State.variables, 'SugarCube.State.variables', 3, maxResults, visitorSc, visitedSc, 0);
      }
      if (root.SugarCube.State.temporary) {
        walkObjectPrimitives(root.SugarCube.State.temporary, 'SugarCube.State.temporary', 2, maxResults, visitorSc, visitedSc, 0);
      }
    } else if (adapter === 'tyrano') {
      var visitedTy = createObjSet();
      var visitorTy = {
        count: 0,
        onPrimitive: function (path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count++;
          }
        }
      };
      var kag = root.TYRANO.kag;
      if (kag.stat && kag.stat.f) walkObjectPrimitives(kag.stat.f, 'TYRANO.kag.stat.f', 3, maxResults, visitorTy, visitedTy, 0);
      if (kag.variable && kag.variable.sf) walkObjectPrimitives(kag.variable.sf, 'TYRANO.kag.variable.sf', 3, maxResults, visitorTy, visitedTy, 0);
      if (kag.variable && kag.variable.tf) walkObjectPrimitives(kag.variable.tf, 'TYRANO.kag.variable.tf', 2, maxResults, visitorTy, visitedTy, 0);
    } else {
      var visitedGen = createObjSet();
      var visitorGen = {
        count: 0,
        onPrimitive: function (path, key, val) {
          if (matchesTokens(key + ' ' + path, tokens)) {
            addMatch(path, key, val, key);
            this.count++;
          }
        }
      };
      var genericRoots = getGenericStateRoots();
      for (i = 0; i < genericRoots.length; i++) {
        var r = genericRoots[i];
        if (isPrimitive(r.value)) {
          if (matchesTokens(r.name, tokens)) {
            addMatch(r.name, r.name, r.value, r.name);
          }
        } else {
          walkObjectPrimitives(r.value, r.name, 3, maxResults, visitorGen, visitedGen, 0);
        }
      }
    }

    return okResult({ adapter: adapter, query: query, count: matches.length, matches: matches });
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
    var maxResults = Math.min(Math.max(Number((args && args.maxResults) || 50), 1), 200);
    var maxCandidates = 2000;

    var candidates = [];
    var i;
    if (searchId && state.searchSessions.has(searchId)) {
      var prevPaths = state.searchSessions.get(searchId);
      for (i = 0; i < prevPaths.length; i++) {
        var p = prevPaths[i];
        var rd = readByPath(p);
        if (rd.exists && valueMatches(rd.value, target, tolerance, substring)) {
          candidates.push({ path: p, value: safeValueSummary(rd.value), type: rd.type });
        }
      }
      var nextPaths = [];
      for (i = 0; i < candidates.length; i++) nextPaths.push(candidates[i].path);
      state.searchSessions.set(searchId, nextPaths);
      return okResult({
        adapter: adapter,
        searchId: searchId,
        totalCandidates: candidates.length,
        count: Math.min(candidates.length, maxResults),
        matches: candidates.slice(0, maxResults)
      });
    }

    var visited = createObjSet();
    var seenPaths = createStrSet();
    var visitor = {
      count: 0,
      onPrimitive: function (path, _key, val) {
        if (seenPaths.has(path)) return;
        if (valueMatches(val, target, tolerance, substring)) {
          seenPaths.add(path);
          candidates.push({ path: path, value: safeValueSummary(val), type: val === null ? 'null' : typeof val });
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
      var kag = root.TYRANO.kag;
      if (kag.stat && kag.stat.f) walkObjectPrimitives(kag.stat.f, 'TYRANO.kag.stat.f', 4, maxCandidates, visitor, visited, 0);
      if (kag.variable && kag.variable.sf) walkObjectPrimitives(kag.variable.sf, 'TYRANO.kag.variable.sf', 4, maxCandidates, visitor, visited, 0);
      if (kag.variable && kag.variable.tf) walkObjectPrimitives(kag.variable.tf, 'TYRANO.kag.variable.tf', 3, maxCandidates, visitor, visited, 0);
    } else {
      var genericRoots = getGenericStateRoots();
      for (i = 0; i < genericRoots.length; i++) {
        var r = genericRoots[i];
        if (isPrimitive(r.value)) {
          visitor.onPrimitive(r.name, r.name, r.value);
        } else {
          walkObjectPrimitives(r.value, r.name, 4, maxCandidates, visitor, visited, 0);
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
    state.searchSessions.set(newId, candPaths);

    return okResult({
      adapter: adapter,
      searchId: newId,
      totalCandidates: candidates.length,
      count: Math.min(candidates.length, maxResults),
      matches: candidates.slice(0, maxResults)
    });
  }

  function handleObjectInspect(args) {
    var path = args && args.path ? String(args.path) : '';
    var maxMembers = Math.min(Math.max(Number((args && args.maxMembers) || 60), 1), 300);
    var target = root;
    if (path) {
      var rd = readByPath(path);
      if (!rd.exists) return errResult('path-not-found: ' + path);
      target = rd.value;
    }
    if (target === null || typeof target !== 'object') {
      return okResult({ path: path, type: target === null ? 'null' : typeof target, value: safeValueSummary(target), members: [] });
    }
    var members = [];
    var keys = [];
    try {
      keys = Object.keys(target);
    } catch (_) {}
    var i;
    for (i = 0; i < keys.length && members.length < maxMembers; i++) {
      var k = keys[i];
      if (!path && (SKIP_GLOBALS.has(k) || strStartsWith(k, '__agt'))) continue;
      var v;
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
      path: path,
      type: Array.isArray(target) ? 'array' : 'object',
      totalKeys: keys.length,
      members: members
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
      var mapId = root.$gameMap ? root.$gameMap._mapId : 0;
      var mapInfo = (root.$dataMapInfos && root.$dataMapInfos[mapId]) ? root.$dataMapInfos[mapId] : null;
      var sysSw = (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) ? root.$dataSystem.switches : [];
      var sysVar = (root.$dataSystem && Array.isArray(root.$dataSystem.variables)) ? root.$dataSystem.variables : [];
      var switches = [];
      if (root.$gameSwitches && Array.isArray(root.$gameSwitches._data)) {
        for (i = 1; i < root.$gameSwitches._data.length && switches.length < 60; i++) {
          if (root.$gameSwitches._data[i] || sysSw[i]) {
            switches.push({ id: i, name: sysSw[i] || '', value: !!root.$gameSwitches._data[i] });
          }
        }
      }
      var variables = [];
      if (root.$gameVariables && Array.isArray(root.$gameVariables._data)) {
        for (i = 1; i < root.$gameVariables._data.length && variables.length < 60; i++) {
          var val = root.$gameVariables._data[i];
          if (val !== undefined && val !== null && (val !== 0 || sysVar[i])) {
            variables.push({ id: i, name: sysVar[i] || '', value: safeValueSummary(val) });
          }
        }
      }
      return okResult({
        adapter: adapter,
        mapId: mapId,
        mapName: mapInfo ? (mapInfo.name || '') : '',
        playerX: root.$gamePlayer ? root.$gamePlayer.x : null,
        playerY: root.$gamePlayer ? root.$gamePlayer.y : null,
        gold: root.$gameParty ? root.$gameParty._gold : null,
        switches: switches,
        variables: variables
      });
    }
    if (adapter === 'sugarcube') {
      var vars = root.SugarCube.State.variables || {};
      var snapshot = {};
      var keys = Object.keys(vars).slice(0, 60);
      for (i = 0; i < keys.length; i++) snapshot[keys[i]] = safeValueSummary(vars[keys[i]]);
      return okResult({
        adapter: adapter,
        title: typeof document !== 'undefined' ? document.title : '',
        passage: root.SugarCube.State.passage || '',
        turns: root.SugarCube.State.turns || 0,
        variableCount: Object.keys(vars).length,
        variables: snapshot
      });
    }
    if (adapter === 'tyrano') {
      var kag = root.TYRANO.kag;
      var f = (kag.stat && kag.stat.f) ? kag.stat.f : {};
      var sf = (kag.variable && kag.variable.sf) ? kag.variable.sf : {};
      return okResult({
        adapter: adapter,
        scenario: kag.stat ? (kag.stat.current_scenario || '') : '',
        label: kag.stat ? (kag.stat.current_label || '') : '',
        fKeys: Object.keys(f).slice(0, 60),
        sfKeys: Object.keys(sf).slice(0, 60)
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

