  // ---- Lossless Demosaic (PixiJS + RPG Maker switches/pictures + DOM/CSS, NEVER touches disk files) ----
  function registerMosaicEntry(kind, target, name, extra) {
    if (target && typeof target === 'object') {
      var existingId = state.mosaicTargetMap.get(target);
      if (existingId && state.mosaicEntries.has(existingId)) {
        return state.mosaicEntries.get(existingId);
      }
    }
    var id = 'm_' + (state.mosaicSeq++);
    var entry = extendObj({
      id: id,
      kind: kind,
      target: target,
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
    var existingId = state.mosaicKeyMap.get(stableKey);
    if (existingId && state.mosaicEntries.has(existingId)) {
      var existing = state.mosaicEntries.get(existingId);
      existing.target = target;
      existing.name = String(name || kind);
      if (extra) extendObj(existing, extra);
      return existing;
    }
    var id = 'm_' + (state.mosaicSeq++);
    var entry = extendObj({
      id: id,
      kind: kind,
      target: target,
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

  function joinNonEmpty(arr, sep) {
    var out = [];
    var i;
    for (i = 0; i < arr.length; i++) {
      if (arr[i]) out.push(arr[i]);
    }
    return out.join(sep);
  }

  function scanPixiNode(node, visited, depth) {
    if (!node || typeof node !== 'object' || depth > 12 || visited.has(node)) return;
    visited.add(node);
    var i;

    // Check filters on node
    if (Array.isArray(node.filters)) {
      for (i = 0; i < node.filters.length; i++) {
        var flt = node.filters[i];
        if (!flt || typeof flt !== 'object') continue;
        var fname = (flt.constructor && flt.constructor.name) ? flt.constructor.name : 'Filter';
        if (FILTER_MOSAIC_RE.test(fname)) {
          registerMosaicEntry('pixi-filter', flt, fname, { owner: node });
        }
      }
    }

    // Check sprite / picture name or texture URL
    var parts = joinNonEmpty([
      node.name || '',
      node._pictureName || '',
      node.bitmap && node.bitmap._url ? node.bitmap._url : '',
      node.texture && node.texture.baseTexture && node.texture.baseTexture.resource && node.texture.baseTexture.resource.url
        ? node.texture.baseTexture.resource.url : ''
    ], ' ');
    if (parts && isMosaicMatch(parts)) {
      registerMosaicEntry('pixi-sprite', node, parts);
    }

    if (Array.isArray(node.children)) {
      for (i = 0; i < node.children.length; i++) {
        scanPixiNode(node.children[i], visited, depth + 1);
      }
    }
  }

  var MOSAIC_DOM_SELECTOR = 'img, div, canvas, span, svg, video';
  var MOSAIC_DOM_TAGS = createStrSet(['IMG', 'DIV', 'CANVAS', 'SPAN', 'SVG', 'VIDEO']);

  function isMosaicDomTag(el) {
    if (!el || typeof el !== 'object') return false;
    if (el.nodeType !== undefined && el.nodeType !== 1) return false;
    var tag = el.tagName ? String(el.tagName).toUpperCase() : '';
    return tag ? MOSAIC_DOM_TAGS.has(tag) : true;
  }

  function queueDirtyDomNode(node) {
    if (!node || typeof node !== 'object') return;
    state.mosaicCleanDom.del(node);
    if (isMosaicDomTag(node) && !state.mosaicDirtyDomSet.has(node)) {
      state.mosaicDirtyDomSet.add(node);
      state.mosaicDirtyDomQueue.push(node);
    }
  }

  function queueDirtyDomSubtree(node) {
    if (!node || typeof node !== 'object') return;
    queueDirtyDomNode(node);
    if (typeof node.querySelectorAll === 'function') {
      var children = [];
      try {
        children = node.querySelectorAll(MOSAIC_DOM_SELECTOR);
      } catch (_) {}
      var j;
      for (j = 0; j < children.length; j++) {
        queueDirtyDomNode(children[j]);
      }
    }
  }

  function ensureMosaicDomObserver() {
    if (state.mosaicDomObserver) return true;
    if (typeof MutationObserver !== 'function' || typeof document === 'undefined' || !document) {
      return false;
    }
    var observeTarget = document.documentElement || document.body;
    if (!observeTarget) return false;
    try {
      var observer = new MutationObserver(function (mutations) {
        var mi, ni;
        for (mi = 0; mi < mutations.length; mi++) {
          var m = mutations[mi];
          if (!m) continue;
          if (m.type === 'childList') {
            if (m.addedNodes && m.addedNodes.length) {
              for (ni = 0; ni < m.addedNodes.length; ni++) {
                queueDirtyDomSubtree(m.addedNodes[ni]);
              }
            }
          } else if (m.target) {
            queueDirtyDomNode(m.target);
          }
        }
      });
      observer.observe(observeTarget, { childList: true, subtree: true, attributes: true });
      state.mosaicDomObserver = observer;
      return true;
    } catch (_) {
      return false;
    }
  }

  function disconnectMosaicDomObserver() {
    if (state.mosaicDomObserver) {
      try { state.mosaicDomObserver.disconnect(); } catch (_) {}
      state.mosaicDomObserver = null;
    }
    state.mosaicDirtyDomQueue = [];
    state.mosaicDirtyDomHead = 0;
    state.mosaicDirtyDomSet = createObjSet();
    state.mosaicCleanDom = createObjSet();
    state.mosaicDomInitialized = false;
  }

  function inspectSingleDomElement(el) {
    if (!el || typeof el !== 'object') return;
    if (state.mosaicCleanDom.has(el)) return;
    var existingDomId = state.mosaicTargetMap.get(el);
    if (existingDomId && state.mosaicEntries.has(existingDomId)) return;

    var datasetStr = '';
    if (el.dataset && Object.keys(el.dataset).length > 0) {
      try { datasetStr = JSON.stringify(el.dataset); } catch (_) {}
    }
    var desc = joinNonEmpty([
      el.id || '',
      typeof el.className === 'string' ? el.className : '',
      el.src || '',
      el.alt || '',
      datasetStr
    ], ' ');
    if (desc && isMosaicMatch(desc)) {
      registerMosaicEntry('dom-overlay', el, desc.slice(0, 120));
      return;
    }
    var inlineFilter = el.style && el.style.filter ? String(el.style.filter) : '';
    if (inlineFilter && FILTER_MOSAIC_RE.test(inlineFilter)) {
      registerMosaicEntry('css-filter', el, (el.tagName || 'EL') + ' filter:' + inlineFilter);
      return;
    }
    if (!inlineFilter && typeof root.getComputedStyle === 'function') {
      try {
        var cs = root.getComputedStyle(el);
        if (cs && cs.filter && cs.filter !== 'none' && FILTER_MOSAIC_RE.test(String(cs.filter))) {
          registerMosaicEntry('css-filter', el, (el.tagName || 'EL') + ' filter:' + String(cs.filter));
          return;
        }
      } catch (_) {}
    }
    state.mosaicCleanDom.add(el);
  }

  function drainDirtyDomQueue() {
    while (state.mosaicDirtyDomHead < state.mosaicDirtyDomQueue.length) {
      var el = state.mosaicDirtyDomQueue[state.mosaicDirtyDomHead++];
      state.mosaicDirtyDomSet.del(el);
      inspectSingleDomElement(el);
    }
    state.mosaicDirtyDomQueue = [];
    state.mosaicDirtyDomHead = 0;
  }

  function scanMosaicCandidates() {
    var visited = createObjSet();
    var i;
    if (root.SceneManager && root.SceneManager._scene) {
      scanPixiNode(root.SceneManager._scene, visited, 0);
    }
    if (root.Graphics && root.Graphics._app && root.Graphics._app.stage) {
      scanPixiNode(root.Graphics._app.stage, visited, 0);
    }
    // RPG Maker MV/MZ built-in mosaic/censor/uncensor switches in $dataSystem.switches
    if (root.$dataSystem && Array.isArray(root.$dataSystem.switches)) {
      var swNames = root.$dataSystem.switches;
      for (i = 1; i < swNames.length; i++) {
        var swName = String(swNames[i] || '').trim();
        if (!swName || !isMosaicMatch(swName)) continue;
        var currentValue = readRpgSwitchValue(i);
        var suggestedValue = UNCENSOR_POSITIVE_RE.test(swName);
        var confidence = MOSAIC_STRONG_RE.test(swName) ? 0.95 : 0.80;
        var entry = registerMosaicEntryByKey('rpgmaker-switch:' + i, 'rpgmaker-switch', null, swName, {
          switchId: i,
          currentValue: currentValue,
          suggestedValue: suggestedValue,
          confidence: confidence
        });
        entry.hidden = state.mosaicSwitchUndo.has(String(i));
      }
    }
    // RPG Maker MV/MZ active pictures in $gameScreen._pictures
    var activePictureIds = createStrSet();
    if (root.$gameScreen && Array.isArray(root.$gameScreen._pictures)) {
      for (i = 1; i < root.$gameScreen._pictures.length; i++) {
        var pic = root.$gameScreen._pictures[i];
        if (pic && pic._name && isMosaicMatch(pic._name)) {
          activePictureIds.add(String(i));
          var opacity = typeof pic._opacity === 'number' ? pic._opacity : 255;
          var undoRec = state.mosaicPictureUndo.get(String(i));
          var isTrackedHidden = !!(undoRec && undoRec.targetRef === pic);
          var picEntry = registerMosaicEntryByKey('rpgmaker-picture:' + i, 'rpgmaker-picture', pic, pic._name, {
            pictureId: i,
            opacity: opacity,
            visible: opacity > 0
          });
          picEntry.hidden = isTrackedHidden;
          picEntry.saved = isTrackedHidden ? { opacity: undoRec.opacity } : null;
        }
      }
    }
    // Prune stale rpgmaker-picture entries whose live picture was erased or replaced
    var allPairs = state.mosaicEntries.entries();
    for (i = 0; i < allPairs.length; i++) {
      var mid = allPairs[i][0];
      var mentry = allPairs[i][1];
      if (mentry.kind !== 'rpgmaker-picture') continue;
      var picId = mentry.pictureId;
      var livePic = (root.$gameScreen && Array.isArray(root.$gameScreen._pictures)) ? root.$gameScreen._pictures[picId] : null;
      var uRec = state.mosaicPictureUndo.get(String(picId));
      var trackedLive = !!(uRec && livePic && uRec.targetRef === livePic);
      if (!activePictureIds.has(String(picId)) && !trackedLive) {
        state.mosaicEntries.del(mid);
        state.mosaicKeyMap.del('rpgmaker-picture:' + picId);
        if (uRec && (!livePic || uRec.targetRef !== livePic)) {
          state.mosaicPictureUndo.del(String(picId));
        }
      }
    }
    if (typeof document !== 'undefined' && document && typeof document.querySelectorAll === 'function') {
      var hasObserver = ensureMosaicDomObserver();
      var domRoot = document.documentElement || document.body;
      if (!state.mosaicDomInitialized) {
        var seedEls = [];
        try {
          seedEls = document.querySelectorAll(MOSAIC_DOM_SELECTOR);
        } catch (_) {}
        for (i = 0; i < seedEls.length; i++) {
          inspectSingleDomElement(seedEls[i]);
        }
        if (domRoot || seedEls.length > 0) {
          state.mosaicDomInitialized = true;
        }
        if (state.mosaicDirtyDomHead < state.mosaicDirtyDomQueue.length) {
          drainDirtyDomQueue();
        }
      } else if (hasObserver) {
        drainDirtyDomQueue();
      } else {
        // ES5 / legacy NW.js fallback without MutationObserver: WeakSet/id clean cache skips getComputedStyle on clean nodes.
        var fbEls = [];
        try {
          fbEls = document.querySelectorAll(MOSAIC_DOM_SELECTOR);
        } catch (_) {}
        for (i = 0; i < fbEls.length; i++) {
          inspectSingleDomElement(fbEls[i]);
        }
      }
    }

    var out = [];
    var vals = state.mosaicEntries.values();
    for (i = 0; i < vals.length; i++) {
      var e = vals[i];
      var row = {
        id: e.id,
        kind: e.kind,
        name: e.name,
        hidden: e.hidden
      };
      if (e.kind === 'rpgmaker-switch') {
        row.switchId = e.switchId;
        row.currentValue = readRpgSwitchValue(e.switchId);
        row.suggestedValue = !!e.suggestedValue;
        row.confidence = e.confidence;
      } else if (e.kind === 'rpgmaker-picture') {
        var liveOpacity = (e.target && typeof e.target._opacity === 'number') ? e.target._opacity : e.opacity;
        row.pictureId = e.pictureId;
        row.opacity = liveOpacity;
        row.visible = liveOpacity > 0;
      }
      out.push(row);
    }
    return out;
  }

  function applyRpgSwitchToggle(switchId, targetVal) {
    var idNum = Number(switchId);
    if (!isIntegerNum(idNum) || idNum <= 0) return { ok: false, error: 'invalid-switch-id' };
    if (!root.$gameSwitches) return { ok: false, error: 'game-switches-unavailable' };
    var previousValue = readRpgSwitchValue(idNum);
    var newValue = !!targetVal;
    var keyStr = String(idNum);
    var entryId = state.mosaicKeyMap.get('rpgmaker-switch:' + idNum);
    var entry = (entryId && state.mosaicEntries.has(entryId)) ? state.mosaicEntries.get(entryId) : null;

    if (!state.mosaicSwitchUndo.has(keyStr)) {
      if (previousValue === newValue) {
        if (entry) {
          entry.currentValue = newValue;
          entry.hidden = false;
        }
        return {
          ok: true,
          switchId: idNum,
          previousValue: previousValue,
          newValue: newValue,
          changed: false,
          alreadyInTargetState: true,
          affectedCount: 0
        };
      }
      state.mosaicSwitchUndo.set(keyStr, { id: idNum, orig: previousValue });
      writeRpgSwitchValue(idNum, newValue);
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = true;
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue: previousValue,
        newValue: newValue,
        changed: true,
        alreadyInTargetState: false,
        affectedCount: 1
      };
    }

    var origRec = state.mosaicSwitchUndo.get(keyStr);
    var origValue = origRec.orig;
    if (previousValue === newValue) {
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = (newValue !== origValue);
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue: previousValue,
        newValue: newValue,
        changed: false,
        alreadyInTargetState: true,
        affectedCount: 0
      };
    }

    writeRpgSwitchValue(idNum, newValue);
    if (newValue === origValue) {
      state.mosaicSwitchUndo.del(keyStr);
      if (entry) {
        entry.currentValue = newValue;
        entry.hidden = false;
      }
      return {
        ok: true,
        switchId: idNum,
        previousValue: previousValue,
        newValue: newValue,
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
      previousValue: previousValue,
      newValue: newValue,
      changed: true,
      alreadyInTargetState: false,
      affectedCount: 1
    };
  }

  function applyRpgPictureHide(pictureId) {
    var idNum = Number(pictureId);
    if (!isIntegerNum(idNum) || idNum <= 0) return { ok: false, error: 'invalid-picture-id' };
    if (!root.$gameScreen || !Array.isArray(root.$gameScreen._pictures)) {
      return { ok: false, error: 'game-screen-unavailable' };
    }
    var pic = root.$gameScreen._pictures[idNum];
    if (!pic) return { ok: false, error: 'picture-not-found' };
    var previousOpacity = typeof pic._opacity === 'number' ? pic._opacity : 255;
    var keyStr = String(idNum);
    var existingUndo = state.mosaicPictureUndo.get(keyStr);
    if (!existingUndo || existingUndo.targetRef !== pic) {
      state.mosaicPictureUndo.set(keyStr, { id: idNum, targetRef: pic, opacity: previousOpacity });
    }
    pic._opacity = 0;
    var entryId = state.mosaicKeyMap.get('rpgmaker-picture:' + idNum);
    if (entryId && state.mosaicEntries.has(entryId)) {
      var e = state.mosaicEntries.get(entryId);
      e.target = pic;
      e.hidden = true;
      e.opacity = 0;
      e.visible = false;
      e.saved = { opacity: state.mosaicPictureUndo.get(keyStr).opacity };
    }
    return { ok: true, pictureId: idNum, previousOpacity: previousOpacity, newOpacity: 0 };
  }

  function hideMosaicEntry(entry, explicit) {
    if (entry.kind === 'rpgmaker-switch') {
      if (!explicit) return false; // Never auto-flip switches unless explicitly targeted
      var r = applyRpgSwitchToggle(entry.switchId, entry.suggestedValue);
      return !!(r.ok && r.changed);
    }
    if (entry.hidden) return false;
    var t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      entry.saved = { enabled: t.enabled };
      t.enabled = false;
    } else if (entry.kind === 'pixi-sprite') {
      entry.saved = { visible: t.visible, alpha: t.alpha };
      t.visible = false;
    } else if (entry.kind === 'rpgmaker-picture' || entry.kind === 'rpg-picture') {
      var prevOp = typeof t._opacity === 'number' ? t._opacity : 255;
      if (entry.pictureId) {
        var pKey = String(entry.pictureId);
        var existingUndo = state.mosaicPictureUndo.get(pKey);
        if (!existingUndo || existingUndo.targetRef !== t) {
          state.mosaicPictureUndo.set(pKey, { id: entry.pictureId, targetRef: t, opacity: prevOp });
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
      var sKey = String(entry.switchId);
      if (!state.mosaicSwitchUndo.has(sKey)) return false;
      var origRec = state.mosaicSwitchUndo.get(sKey);
      writeRpgSwitchValue(entry.switchId, origRec.orig);
      state.mosaicSwitchUndo.del(sKey);
      entry.currentValue = origRec.orig;
      entry.hidden = false;
      return true;
    }
    if (!entry.hidden || !entry.saved) return false;
    var t = entry.target;
    if (!t) return false;
    if (entry.kind === 'pixi-filter') {
      t.enabled = entry.saved.enabled;
    } else if (entry.kind === 'pixi-sprite') {
      t.visible = entry.saved.visible;
      if (entry.saved.alpha !== undefined) t.alpha = entry.saved.alpha;
    } else if (entry.kind === 'rpgmaker-picture' || entry.kind === 'rpg-picture') {
      var pKey = entry.pictureId ? String(entry.pictureId) : '';
      var undoRec = pKey ? state.mosaicPictureUndo.get(pKey) : null;
      var livePic = (entry.pictureId && root.$gameScreen && Array.isArray(root.$gameScreen._pictures))
        ? root.$gameScreen._pictures[entry.pictureId] : null;
      if (pKey) state.mosaicPictureUndo.del(pKey);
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
    var n = 0;
    var vals = state.mosaicEntries.values();
    var i;
    for (i = 0; i < vals.length; i++) {
      var entry = vals[i];
      if (entry.hidden && entry.kind !== 'rpgmaker-switch' && entry.kind !== 'rpgmaker-picture') n++;
    }
    n += state.mosaicSwitchUndo.size() + state.mosaicPictureUndo.size();
    return n;
  }

  function handleMosaicApply(args) {
    var action = String((args && args.action) || 'hide');
    var isRestore = (action === 'restore' || action === 'restoreAll');
    var i;

    if (action === 'set-switch') {
      var swId = args && args.switchId !== undefined ? Number(args.switchId) : 0;
      var val = args ? args.value : undefined;
      if ((!isIntegerNum(swId) || swId <= 0) && args && args.id) {
        var se = state.mosaicEntries.get(String(args.id));
        if (se && se.kind === 'rpgmaker-switch') {
          swId = se.switchId;
          if (val === undefined) val = se.suggestedValue;
        }
      }
      if (val === undefined) val = !readRpgSwitchValue(swId);
      var sr = applyRpgSwitchToggle(swId, val);
      if (!sr.ok) return errResult(sr.error);
      return okResult({
        action: 'set-switch',
        switchId: sr.switchId,
        previousValue: sr.previousValue,
        newValue: sr.newValue,
        changed: !!sr.changed,
        alreadyInTargetState: !!sr.alreadyInTargetState,
        affectedCount: sr.affectedCount,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    if (action === 'hide-picture') {
      var picId = args && args.pictureId !== undefined ? Number(args.pictureId) : 0;
      if ((!isIntegerNum(picId) || picId <= 0) && args && args.id) {
        var pe = state.mosaicEntries.get(String(args.id));
        if (pe && pe.kind === 'rpgmaker-picture') picId = pe.pictureId;
      }
      var pr = applyRpgPictureHide(picId);
      if (!pr.ok) return errResult(pr.error);
      return okResult({
        action: 'hide-picture',
        pictureId: pr.pictureId,
        previousOpacity: pr.previousOpacity,
        newOpacity: pr.newOpacity,
        affectedCount: 1,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    // Batch actions array (used by AnonAgent apply_demosaic_live for mixed switch/picture/overlay ops)
    // Check !isRestore first so a restore request never executes stale actions!
    if (!isRestore && args && Array.isArray(args.actions) && args.actions.length > 0) {
      var results = [];
      var affectedCount = 0;
      for (i = 0; i < args.actions.length; i++) {
        var item = args.actions[i];
        if (!item || typeof item !== 'object') continue;
        var subAct = String(item.action || item.mode || 'hide').toLowerCase();
        var subRes;
        if (subAct === 'set-switch') {
          subRes = handleMosaicApply({ action: 'set-switch', id: item.id || item.objectId, switchId: item.switchId, value: item.value });
        } else if (subAct === 'hide-picture') {
          subRes = handleMosaicApply({ action: 'hide-picture', id: item.id || item.objectId, pictureId: item.pictureId });
        } else {
          var oid = String(item.id || item.objectId || '');
          subRes = handleMosaicApply({ action: 'hide', ids: oid ? [oid] : [] });
        }
        results.push(subRes);
        if (subRes.ok) affectedCount += (typeof subRes.result.affectedCount === 'number' ? subRes.result.affectedCount : 0);
      }
      var allAlready = results.length > 0;
      for (i = 0; i < results.length; i++) {
        var rr = results[i];
        if (!(rr && rr.ok && rr.result && rr.result.alreadyInTargetState === true)) {
          allAlready = false;
          break;
        }
      }
      return okResult({
        action: 'batch',
        affectedCount: affectedCount,
        alreadyInTargetState: affectedCount === 0 && allAlready,
        results: results,
        activeHiddenCount: countActiveHiddenMosaics()
      });
    }

    if (action === 'hide') {
      scanMosaicCandidates();
    }
    var explicitIds = (args && Array.isArray(args.ids) && args.ids.length > 0);
    var targetIds = [];
    if (explicitIds) {
      for (i = 0; i < args.ids.length; i++) targetIds.push(String(args.ids[i]));
    } else {
      targetIds = state.mosaicEntries.keys();
    }

    var affectedIds = [];
    for (i = 0; i < targetIds.length; i++) {
      var id = targetIds[i];
      var entry = state.mosaicEntries.get(id);
      if (!entry) continue;
      var changed = isRestore
        ? restoreMosaicEntry(entry)
        : hideMosaicEntry(entry, explicitIds);
      if (changed) affectedIds.push(id);
    }

    var restoredSwitches = [];
    var restoredPictures = [];
    if (isRestore && !explicitIds) {
      var swUndoEntries = state.mosaicSwitchUndo.entries();
      for (i = 0; i < swUndoEntries.length; i++) {
        var swKey = swUndoEntries[i][0];
        var swRec = swUndoEntries[i][1];
        writeRpgSwitchValue(swRec.id, swRec.orig);
        state.mosaicSwitchUndo.del(swKey);
        restoredSwitches.push({ switchId: swRec.id, value: swRec.orig });
        var eid = state.mosaicKeyMap.get('rpgmaker-switch:' + swRec.id);
        if (eid && state.mosaicEntries.has(eid)) {
          var swE = state.mosaicEntries.get(eid);
          swE.currentValue = swRec.orig;
          swE.hidden = false;
        }
      }
      var picUndoEntries = state.mosaicPictureUndo.entries();
      for (i = 0; i < picUndoEntries.length; i++) {
        var pKey = picUndoEntries[i][0];
        var undoRec = picUndoEntries[i][1];
        state.mosaicPictureUndo.del(pKey);
        var livePic = (root.$gameScreen && Array.isArray(root.$gameScreen._pictures))
          ? root.$gameScreen._pictures[undoRec.id] : null;
        if (livePic && undoRec && livePic === undoRec.targetRef) {
          livePic._opacity = undoRec.opacity;
          restoredPictures.push({ pictureId: undoRec.id, opacity: undoRec.opacity });
          var peid = state.mosaicKeyMap.get('rpgmaker-picture:' + undoRec.id);
          if (peid && state.mosaicEntries.has(peid)) {
            var picE = state.mosaicEntries.get(peid);
            picE.opacity = undoRec.opacity;
            picE.visible = undoRec.opacity > 0;
            picE.hidden = false;
            picE.saved = null;
          }
        }
      }
    }

    var totalAffected = affectedIds.length + restoredSwitches.length + restoredPictures.length;
    return okResult({
      action: action,
      affectedCount: totalAffected,
      affectedIds: affectedIds,
      restoredSwitches: restoredSwitches,
      restoredPictures: restoredPictures,
      activeHiddenCount: countActiveHiddenMosaics()
    });
  }

