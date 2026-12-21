  function syncHooks() {
    var adapter = detectAdapter();
    if (adapter === 'rpgmaker') {
      ensureRpgCreateObjectsHook();
    }
    if (state.config.demosaicEnabled) {
      ensureMosaicDomObserver();
    } else {
      disconnectMosaicDomObserver();
    }
    if (state.config.translationEnabled) {
      if (adapter === 'rpgmaker') {
        if (state.domObserver) {
          state.domObserver.disconnect();
          state.domObserver = null;
        }
        installRpgTranslationHooks();
      } else if (typeof MutationObserver === 'function' && typeof document !== 'undefined' && document.body && !state.domObserver) {
        var target = (adapter === 'sugarcube' && document.getElementById('passages'))
          || (adapter === 'tyrano' && document.querySelector('.message_inner'))
          || document.body;
        if (target) {
          translateTextNodesIn(target);
          state.domObserver = new MutationObserver(function (mutations) {
            if (!state.config.translationEnabled) return;
            var i, j;
            for (i = 0; i < mutations.length; i++) {
              var m = mutations[i];
              if (m.type === 'childList') {
                for (j = 0; j < m.addedNodes.length; j++) {
                  var n = m.addedNodes[j];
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
    if (cfg.translationEnabled !== undefined) {
      var nextTr = !!cfg.translationEnabled;
      if (!state.config.translationEnabled && nextTr) {
        state.translationRetryAfter.clear();
      }
      state.config.translationEnabled = nextTr;
    }
    if (cfg.demosaicEnabled !== undefined) {
      var nextDemosaic = !!cfg.demosaicEnabled;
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
          var adapter = detectAdapter();
          return okResult({
            adapter: adapter,
            engineHint: state.config.engineHint,
            translationEnabled: state.config.translationEnabled,
            demosaicEnabled: state.config.demosaicEnabled,
            hasTranslateBinding: getTranslateSender() !== null,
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
          return handleMosaicApply(extendObj(extendObj({}, args || {}), { action: 'restore' }));
        case 'speed.set':
          return handleSpeedSet(args || {});
        case 'translation.status':
          return okResult({
            enabled: state.config.translationEnabled,
            cacheSize: state.translationCache.size(),
            pendingCount: state.pendingTranslations.size(),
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
  root.__agtResolveObject = resolveObjectForCdp;
  root.__agtRequestTranslate = requestTranslate;
  root.__agtResolveTranslate = resolveTranslate;

  syncHooks();
  if (detectAdapter() === 'generic-web' &&
      typeof document !== 'undefined' && document &&
      document.readyState !== 'complete') {
    var onLateBootSync = function () {
      try {
        syncHooks();
        if (state.config.demosaicEnabled) {
          handleMosaicApply({ action: 'hide' });
        }
      } catch (_) {}
    };
    if (document.readyState === 'loading' && typeof document.addEventListener === 'function') {
      document.addEventListener('DOMContentLoaded', onLateBootSync, false);
    }
    if (typeof root.addEventListener === 'function') {
      root.addEventListener('load', onLateBootSync, false);
    }
  }
  if (state.config.demosaicEnabled) {
    handleMosaicApply({ action: 'hide' });
  }
})();
