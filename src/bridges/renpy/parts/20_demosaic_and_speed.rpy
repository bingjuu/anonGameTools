        def _suggest_demosaic_value(name, cur_val):
            positive = bool(_UNCENSOR_POSITIVE_RE.search(_to_text(name)))
            if isinstance(cur_val, _py_builtins.bool):
                return positive
            return 1 if positive else 0

        def _scan_mosaic_var_candidates():
            out = _PY_LIST()
            for path, name, val in _iter_scalar_entries(max_depth=1):
                if not isinstance(val, (_py_builtins.bool,) + _INT_TYPES):
                    continue
                if not _is_mosaic_name(name):
                    continue
                scope = u"persistent" if path.startswith(u"persistent.") else u"store"
                conf = 0.95 if _MOSAIC_HIGH_CONF_RE.search(name) else 0.80
                out.append(_PY_DICT([
                    (u"id", path),
                    (u"kind", u"renpy-switch"),
                    (u"scope", scope),
                    (u"name", name),
                    (u"path", path),
                    (u"currentValue", _json_safe_value(val)),
                    (u"suggestedValue", _suggest_demosaic_value(name, val)),
                    (u"confidence", conf),
                    (u"hidden", path in _state["mosaic_var_undo"]),
                ]))
            out.sort(key=lambda item: (-item[u"confidence"], item[u"path"]))
            return out

        def _toggle_mosaic_var(path_str, raw_value, has_value):
            ok, parent, last_seg, before, canonical = _resolve_path(path_str)
            if not ok or parent is None:
                raise KeyError(u"Mosaic switch not found: %s" % path_str)
            name = _to_text(last_seg)
            if has_value:
                target = _coerce_value(before, raw_value)
            else:
                target = _suggest_demosaic_value(name, before)
            scope = u"persistent" if canonical.startswith(u"persistent.") else u"store"
            in_undo = canonical in _state["mosaic_var_undo"]
            if _values_equal(before, target):
                return _PY_DICT([
                    (u"path", canonical),
                    (u"scope", scope),
                    (u"name", name),
                    (u"previousValue", _json_safe_value(before)),
                    (u"newValue", _json_safe_value(target)),
                    (u"changed", False),
                    (u"alreadyInTargetState", True),
                    (u"affectedCount", 0),
                ])
            if not in_undo:
                _state["mosaic_var_undo"][canonical] = before
            if not _set_child(parent, last_seg, target):
                if not in_undo:
                    _state["mosaic_var_undo"].pop(canonical, None)
                raise RuntimeError(u"Failed to write mosaic switch: %s" % canonical)
            if in_undo and _values_equal(target, _state["mosaic_var_undo"][canonical]):
                _state["mosaic_var_undo"].pop(canonical, None)
            return _PY_DICT([
                (u"path", canonical),
                (u"scope", scope),
                (u"name", name),
                (u"previousValue", _json_safe_value(before)),
                (u"newValue", _json_safe_value(target)),
                (u"changed", True),
                (u"alreadyInTargetState", False),
                (u"affectedCount", 1),
            ])

        def _handle_mosaic_candidates(_body):
            candidates = _PY_LIST()
            seen_keys = _PY_SET()
            for ly, tg, attrs in _iter_showing_images():
                if _is_mosaic_image(tg, attrs):
                    key = u"%s:%s" % (ly, tg)
                    seen_keys.add(key)
                    candidates.append(_PY_DICT([
                        (u"id", key),
                        (u"kind", u"image-layer"),
                        (u"layer", ly),
                        (u"tag", tg),
                        (u"attributes", _PY_LIST(attrs)),
                        (u"hidden", False),
                    ]))
            for key, info in _PY_LIST(_state["hidden_mosaics"].items()):
                if key in seen_keys:
                    continue
                candidates.append(_PY_DICT([
                    (u"id", key),
                    (u"kind", u"image-layer"),
                    (u"layer", info["layer"]),
                    (u"tag", info["tag"]),
                    (u"attributes", _PY_LIST(info["attrs"])),
                    (u"hidden", True),
                ]))
            for var_cand in _scan_mosaic_var_candidates():
                candidates.append(var_cand)
            return _PY_DICT([(u"candidates", candidates), (u"total", len(candidates))])

        def _handle_mosaic_apply(body):
            _state["demosaic_last_showing_sig"] = None
            action = _to_text(body.get(u"action") or u"").strip().lower()
            if not action:
                if u"enable" in body:
                    action = u"hide" if body.get(u"enable") else u"restore"
                else:
                    action = u"hide"

            is_restore = action in (u"restore", u"restoreall")

            # Batch actions array (check !is_restore FIRST so restore never replays stale actions)
            batch_actions = body.get(u"actions")
            if (not is_restore) and isinstance(batch_actions, _PY_LIST) and batch_actions:
                results = _PY_LIST()
                hidden_tags = _PY_LIST()
                toggled_vars = _PY_LIST()
                affected_count = 0
                for item in batch_actions:
                    if not isinstance(item, _PY_DICT):
                        continue
                    sub_act = _to_text(item.get(u"action") or item.get(u"mode") or u"hide").strip().lower()
                    if sub_act in (u"set-var", u"set-switch"):
                        try:
                            raw_path = _to_text(item.get(u"path") or item.get(u"id") or item.get(u"objectId") or u"").strip()
                            if not raw_path:
                                scope = _to_text(item.get(u"scope") or u"store").strip().lower()
                                name = _to_text(item.get(u"name") or item.get(u"member") or u"").strip()
                                if not name:
                                    raise ValueError(u"Missing path or scope+name for set-switch")
                                raw_path = u"%s.%s" % (u"persistent" if scope == u"persistent" else u"store", name)
                            has_val = (u"value" in item) and (item.get(u"value") is not None)
                            info = _toggle_mosaic_var(raw_path, item.get(u"value"), has_val)
                            if info[u"changed"]:
                                toggled_vars.append(info)
                                affected_count += 1
                            results.append(_PY_DICT([
                                (u"ok", True),
                                (u"action", sub_act),
                                (u"path", info[u"path"]),
                                (u"previousValue", info[u"previousValue"]),
                                (u"newValue", info[u"newValue"]),
                                (u"changed", info[u"changed"]),
                                (u"alreadyInTargetState", info[u"alreadyInTargetState"]),
                                (u"affectedCount", info[u"affectedCount"]),
                            ]))
                        except Exception as exc:
                            results.append(_PY_DICT([
                                (u"ok", False),
                                (u"action", sub_act),
                                (u"error", _to_text(exc)),
                            ]))
                    else:
                        oid = _to_text(item.get(u"id") or item.get(u"objectId") or item.get(u"tag") or item.get(u"target") or u"").strip()
                        if oid.startswith(u"store.") or oid.startswith(u"persistent."):
                            try:
                                info = _toggle_mosaic_var(oid, None, False)
                                if info[u"changed"]:
                                    toggled_vars.append(info)
                                    affected_count += 1
                                results.append(_PY_DICT([
                                    (u"ok", True),
                                    (u"action", u"set-switch"),
                                    (u"path", info[u"path"]),
                                    (u"previousValue", info[u"previousValue"]),
                                    (u"newValue", info[u"newValue"]),
                                    (u"changed", info[u"changed"]),
                                    (u"alreadyInTargetState", info[u"alreadyInTargetState"]),
                                    (u"affectedCount", info[u"affectedCount"]),
                                ]))
                            except Exception as exc:
                                results.append(_PY_DICT([(u"ok", False), (u"action", u"hide"), (u"target", oid), (u"error", _to_text(exc))]))
                        else:
                            hid_here = False
                            for ly, tg, attrs in _iter_showing_images():
                                key = u"%s:%s" % (ly, tg)
                                if oid and (tg != oid) and (key != oid):
                                    continue
                                if (not oid) and (not _is_mosaic_image(tg, attrs)):
                                    continue
                                if _hide_image_tag(ly, tg):
                                    _state["hidden_mosaics"][key] = _PY_DICT(layer=ly, tag=tg, attrs=attrs)
                                    _state["restored_mosaics"].discard(key)
                                    hidden_tags.append(tg)
                                    affected_count += 1
                                    hid_here = True
                            if hid_here:
                                results.append(_PY_DICT([(u"ok", True), (u"action", u"hide"), (u"target", oid)]))
                            else:
                                results.append(_PY_DICT([(u"ok", False), (u"action", u"hide"), (u"target", oid), (u"error", u"mosaic-target-not-found")]))
                if affected_count > 0:
                    _safe_restart_interaction()
                all_already = bool(results) and all(
                    isinstance(r, _PY_DICT) and r.get(u"ok") and r.get(u"alreadyInTargetState")
                    for r in results
                )
                return _PY_DICT([
                    (u"action", u"batch"),
                    (u"affectedCount", affected_count),
                    (u"alreadyInTargetState", (affected_count == 0) and all_already),
                    (u"results", results),
                    (u"hiddenTags", hidden_tags),
                    (u"hiddenCount", len(hidden_tags)),
                    (u"toggledVars", toggled_vars),
                    (u"toggledCount", len(toggled_vars)),
                    (u"restoredTags", _PY_LIST()),
                    (u"restoredVars", _PY_LIST()),
                    (u"restoredCount", 0),
                    (u"activeHiddenCount", len(_state["hidden_mosaics"]) + len(_state["mosaic_var_undo"])),
                ])

            if action in (u"set-var", u"set-switch"):
                raw_path = _to_text(body.get(u"path") or body.get(u"id") or u"").strip()
                if not raw_path:
                    scope = _to_text(body.get(u"scope") or u"store").strip().lower()
                    name = _to_text(body.get(u"name") or body.get(u"member") or u"").strip()
                    if not name:
                        raise ValueError(u"Missing path or scope+name for set-switch")
                    raw_path = u"%s.%s" % (u"persistent" if scope == u"persistent" else u"store", name)
                has_val = (u"value" in body) and (body.get(u"value") is not None)
                info = _toggle_mosaic_var(raw_path, body.get(u"value"), has_val)
                if info[u"changed"]:
                    _safe_restart_interaction()
                return _PY_DICT([
                    (u"action", action),
                    (u"affectedCount", info[u"affectedCount"]),
                    (u"changed", info[u"changed"]),
                    (u"alreadyInTargetState", info[u"alreadyInTargetState"]),
                    (u"path", info[u"path"]),
                    (u"scope", info[u"scope"]),
                    (u"name", info[u"name"]),
                    (u"previousValue", info[u"previousValue"]),
                    (u"newValue", info[u"newValue"]),
                    (u"toggledVars", _PY_LIST([info]) if info[u"changed"] else _PY_LIST()),
                    (u"toggledCount", 1 if info[u"changed"] else 0),
                    (u"hiddenTags", _PY_LIST()),
                    (u"hiddenCount", 0),
                    (u"restoredTags", _PY_LIST()),
                    (u"restoredVars", _PY_LIST()),
                    (u"restoredCount", 0),
                    (u"activeHiddenCount", len(_state["hidden_mosaics"]) + len(_state["mosaic_var_undo"])),
                ])

            requested = _PY_SET()
            for key_name in (u"tags", u"ids", u"targets"):
                vals = body.get(key_name)
                if isinstance(vals, _PY_LIST):
                    for item in vals:
                        requested.add(_to_text(item))
            single_target = body.get(u"target") or body.get(u"tag") or body.get(u"id")
            if single_target:
                requested.add(_to_text(single_target))

            hidden_tags = _PY_LIST()
            toggled_vars = _PY_LIST()
            restored_tags = _PY_LIST()
            restored_vars = _PY_LIST()

            if action == u"hide":
                for ly, tg, attrs in _iter_showing_images():
                    key = u"%s:%s" % (ly, tg)
                    if requested:
                        if (tg not in requested) and (key not in requested):
                            continue
                    elif not _is_mosaic_image(tg, attrs):
                        continue
                    if _hide_image_tag(ly, tg):
                        _state["hidden_mosaics"][key] = _PY_DICT(layer=ly, tag=tg, attrs=attrs)
                        _state["restored_mosaics"].discard(key)
                        hidden_tags.append(tg)
                for req_id in _PY_LIST(requested):
                    if req_id.startswith(u"store.") or req_id.startswith(u"persistent."):
                        info = _toggle_mosaic_var(req_id, None, False)
                        if info[u"changed"]:
                            toggled_vars.append(info)
            elif action in (u"restore", u"restoreall"):
                for key, info in _PY_LIST(_state["hidden_mosaics"].items()):
                    if requested and (info["tag"] not in requested) and (key not in requested):
                        continue
                    if _show_image_tag(info["layer"], info["tag"], info["attrs"]):
                        _state["hidden_mosaics"].pop(key, None)
                        _state["restored_mosaics"].add(key)
                        restored_tags.append(info["tag"])
                for var_path, orig_val in _PY_LIST(_state["mosaic_var_undo"].items()):
                    if requested and (var_path not in requested):
                        continue
                    ok, parent, last_seg, _cur, canonical = _resolve_path(var_path)
                    if ok and parent is not None and _set_child(parent, last_seg, orig_val):
                        _state["mosaic_var_undo"].pop(var_path, None)
                        restored_vars.append(_PY_DICT([
                            (u"path", canonical),
                            (u"value", _json_safe_value(orig_val)),
                        ]))
            else:
                raise ValueError(u"Unsupported mosaic action: %s" % action)

            if hidden_tags or toggled_vars or restored_tags or restored_vars:
                _safe_restart_interaction()

            return _PY_DICT([
                (u"action", action),
                (u"hiddenTags", hidden_tags),
                (u"hiddenCount", len(hidden_tags)),
                (u"toggledVars", toggled_vars),
                (u"toggledCount", len(toggled_vars)),
                (u"restoredTags", restored_tags),
                (u"restoredVars", restored_vars),
                (u"restoredCount", len(restored_tags) + len(restored_vars)),
                (u"activeHiddenCount", len(_state["hidden_mosaics"]) + len(_state["mosaic_var_undo"])),
            ])

        def _handle_mosaic_restore(body):
            merged = _PY_DICT(body) if isinstance(body, _PY_DICT) else _PY_DICT()
            merged[u"action"] = u"restore"
            return _handle_mosaic_apply(merged)

        def _handle_database_summary(params):
            p = params if isinstance(params, _PY_DICT) else _PY_DICT()
            mode = _to_text(p.get(u"mode") or u"summary").strip().lower()
            query = _to_text(p.get(u"query") or u"").strip().lower()
            category = _to_text(p.get(u"category") or u"").strip().lower()
            try:
                limit = _py_builtins.int(p.get(u"limit") or 30)
            except Exception:
                limit = 30
            if limit < 1:
                limit = 1
            elif limit > 100:
                limit = 100

            labels_all = _PY_LIST()
            game = getattr(_renpy_pkg, "game", None)
            script = getattr(game, "script", None) if game is not None else None
            namemap = getattr(script, "namemap", None) if script is not None else None
            if isinstance(namemap, _PY_DICT):
                for k in _PY_LIST(namemap.keys()):
                    if isinstance(k, _STRING_TYPES):
                        ks = _to_text(k)
                        if ks and not ks.startswith(u"_"):
                            labels_all.append(ks)
                labels_all.sort()

            store_vars = _PY_LIST()
            persistent_vars = _PY_LIST()
            bool_switches = _PY_LIST()
            all_vars = _PY_LIST()
            hints_all = _PY_LIST()

            scalar_entries = _iter_scalar_entries(max_depth=1, max_store=1500, max_persistent=500)
            for path, name, val in scalar_entries:
                scope = u"persistent" if path.startswith(u"persistent.") else u"store"
                row = _PY_DICT([
                    (u"scope", scope),
                    (u"name", name),
                    (u"path", path),
                    (u"type", _type_name(val)),
                    (u"value", _json_safe_value(val)),
                ])
                if scope == u"persistent":
                    persistent_vars.append(row)
                else:
                    store_vars.append(row)
                all_vars.append(row)
                if isinstance(val, _py_builtins.bool):
                    bool_switches.append(row)
                if isinstance(val, (_py_builtins.bool,) + _INT_TYPES) and _is_mosaic_name(name):
                    conf = 0.95 if _MOSAIC_HIGH_CONF_RE.search(name) else 0.80
                    hints_all.append(_PY_DICT([
                        (u"kind", u"switch" if isinstance(val, _py_builtins.bool) else u"variable"),
                        (u"scope", scope),
                        (u"target", path),
                        (u"name", name),
                        (u"currentValue", _json_safe_value(val)),
                        (u"suggestedValue", _suggest_demosaic_value(name, val)),
                        (u"evidence", u"%s.%s" % (scope, name)),
                        (u"confidence", conf),
                    ]))

            for lbl in labels_all:
                if _is_mosaic_name(lbl) and len(hints_all) < 200:
                    hints_all.append(_PY_DICT([
                        (u"kind", u"label"),
                        (u"target", lbl),
                        (u"name", lbl),
                        (u"evidence", u"namemap label: %s" % lbl),
                        (u"confidence", 0.75),
                    ]))
            hints_all.sort(key=lambda item: (-item[u"confidence"], item[u"target"]))

            def _match_q(text_val):
                if not query:
                    return True
                return query in _to_text(text_val).lower()

            base = _PY_DICT([
                (u"ok", True),
                (u"available", True),
                (u"mode", mode),
                (u"engine", u"Ren'Py"),
            ])

            if mode == u"summary":
                filt_labels = _PY_LIST([l for l in labels_all if _match_q(l)])[:limit]
                filt_store = _PY_LIST([v for v in store_vars if _match_q(v[u"name"]) or _match_q(v[u"path"])])[:limit]
                filt_pers = _PY_LIST([v for v in persistent_vars if _match_q(v[u"name"]) or _match_q(v[u"path"])])[:limit]
                base[u"counts"] = _PY_DICT([
                    (u"labels", len(labels_all)),
                    (u"events", len(labels_all)),
                    (u"storeVariables", len(store_vars)),
                    (u"persistentVariables", len(persistent_vars)),
                    (u"switches", len(bool_switches)),
                    (u"variables", len(all_vars)),
                    (u"demosaicHints", len(hints_all)),
                ])
                base[u"labels"] = filt_labels
                base[u"storeVariables"] = filt_store
                base[u"persistentVariables"] = filt_pers
                base[u"demosaicHints"] = hints_all[:min(limit, 20)]
                return base

            if mode == u"demosaic_hints":
                filt = _PY_LIST([h for h in hints_all if _match_q(h[u"name"]) or _match_q(h[u"target"])])[:limit]
                base[u"total"] = len(hints_all)
                base[u"hints"] = filt
                return base

            if mode == u"events":
                filt = _PY_LIST([l for l in labels_all if _match_q(l)])[:limit]
                events_out = _PY_LIST([_PY_DICT([(u"id", l), (u"name", l), (u"location", u"namemap")]) for l in filt])
                base[u"total"] = len(labels_all)
                base[u"labels"] = filt
                base[u"events"] = events_out
                return base

            if mode == u"switches":
                filt = _PY_LIST([v for v in bool_switches if _match_q(v[u"name"]) or _match_q(v[u"path"])])[:limit]
                base[u"total"] = len(bool_switches)
                base[u"items"] = filt
                return base

            if mode == u"variables":
                filt = _PY_LIST([v for v in all_vars if _match_q(v[u"name"]) or _match_q(v[u"path"])])[:limit]
                base[u"total"] = len(all_vars)
                base[u"items"] = filt
                return base

            if mode == u"items":
                base[u"total"] = 0
                base[u"items"] = _PY_LIST()
                return base

            if mode == u"conditions":
                base[u"refs"] = _PY_LIST()
                return base

            if mode == u"search":
                matches = _PY_LIST()
                if not category or category in (u"variables", u"switches"):
                    src = bool_switches if category == u"switches" else all_vars
                    for v in src:
                        if len(matches) >= limit:
                            break
                        if _match_q(v[u"name"]) or _match_q(v[u"path"]):
                            m = _PY_DICT(v)
                            m[u"category"] = u"switches" if v[u"type"] == u"bool" else u"variables"
                            matches.append(m)
                if len(matches) < limit and (not category or category == u"events"):
                    for l in labels_all:
                        if len(matches) >= limit:
                            break
                        if _match_q(l):
                            matches.append(_PY_DICT([(u"category", u"events"), (u"id", l), (u"name", l), (u"location", u"namemap")]))
                base[u"query"] = query
                base[u"matches"] = matches
                return base

            raise ValueError(u"Unknown database mode: %s" % mode)

        def _handle_config_update(body):
            if u"translationEnabled" in body:
                _state["translation_enabled"] = _py_builtins.bool(body.get(u"translationEnabled"))
            if u"demosaicEnabled" in body:
                _state["demosaic_enabled"] = _py_builtins.bool(body.get(u"demosaicEnabled"))
                if _state["demosaic_enabled"]:
                    _state["restored_mosaics"].clear()
                    _state["demosaic_last_showing_sig"] = None
            return _PY_DICT([
                (u"translationEnabled", _py_builtins.bool(_state["translation_enabled"])),
                (u"demosaicEnabled", _py_builtins.bool(_state["demosaic_enabled"])),
            ])

        def _get_preferences():
            game = getattr(_renpy_pkg, "game", None)
            if game is not None:
                prefs = getattr(game, "preferences", None)
                if prefs is not None:
                    return prefs
            st = _get_store()
            if st is not None:
                prefs = getattr(st, "preferences", None)
                if prefs is not None:
                    return prefs
            return globals().get("preferences")

        def _handle_speed_set(body):
            raw_scale = body.get(u"multiplier")
            if raw_scale is None:
                raw_scale = body.get(u"scale")
            if raw_scale is None:
                raw_scale = 1.0
            try:
                scale = _py_builtins.float(raw_scale)
            except Exception:
                raise ValueError(u"Invalid scale")
            if math.isnan(scale) or math.isinf(scale) or scale <= 0.0:
                raise ValueError(u"Scale must be positive finite")
            if scale < 0.1:
                scale = 0.1
            elif scale > 10.0:
                scale = 10.0

            prefs = _get_preferences()
            if prefs is not None:
                if not _state["speed_saved"]:
                    _state["speed_orig_text_cps"] = getattr(prefs, "text_cps", None)
                    _state["speed_orig_afm_time"] = getattr(prefs, "afm_time", None)
                    _state["speed_saved"] = True

                orig_cps = _state["speed_orig_text_cps"]
                orig_afm = _state["speed_orig_afm_time"]

                if abs(scale - 1.0) < 1e-6:
                    if orig_cps is not None:
                        prefs.text_cps = orig_cps
                    if orig_afm is not None:
                        prefs.afm_time = orig_afm
                    _state["speed_scale"] = 1.0
                else:
                    if orig_cps is not None and isinstance(orig_cps, _INT_TYPES + (_py_builtins.float,)) and orig_cps > 0:
                        prefs.text_cps = max(1, _py_builtins.int(round(_py_builtins.float(orig_cps) * scale)))
                    if orig_afm is not None and isinstance(orig_afm, _INT_TYPES + (_py_builtins.float,)) and orig_afm > 0:
                        prefs.afm_time = max(0.5, round(_py_builtins.float(orig_afm) / scale, 3))
                    _state["speed_scale"] = scale
                _safe_restart_interaction()
            else:
                _state["speed_scale"] = scale

            return _PY_DICT([
                (u"multiplier", _state["speed_scale"]),
                (u"scale", _state["speed_scale"]),
                (u"textCps", _json_safe_value(getattr(prefs, "text_cps", None)) if prefs is not None else None),
                (u"afmTime", _json_safe_value(getattr(prefs, "afm_time", None)) if prefs is not None else None),
            ])

