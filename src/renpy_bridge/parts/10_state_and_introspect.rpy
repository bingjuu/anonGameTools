        def _iter_scalar_entries(max_depth=2, max_store=None, max_persistent=None):
            results = _PY_LIST()
            visited = _PY_SET()
            counts = _PY_DICT(store=0, persistent=0)

            def _at_cap(root_name):
                cap = max_persistent if root_name == u"persistent" else max_store
                return cap is not None and counts[root_name] >= cap

            def _append_entry(root_name, path, ks, v):
                if _at_cap(root_name):
                    return False
                results.append((path, ks, v))
                counts[root_name] += 1
                return True

            def _walk_container(obj, root_name, segs, depth):
                if obj is None or depth > max_depth or _at_cap(root_name):
                    return
                oid = id(obj)
                if oid in visited:
                    return
                visited.add(oid)
                try:
                    if isinstance(obj, _PY_DICT):
                        try:
                            items = _PY_LIST(obj.items())
                        except Exception:
                            return
                        for k, v in items:
                            if _at_cap(root_name):
                                return
                            try:
                                if not isinstance(k, _STRING_TYPES + _INT_TYPES):
                                    continue
                                ks = _to_text(k)
                                if ks.startswith(u"_"):
                                    continue
                                if _is_skippable_value(v):
                                    continue
                                child_segs = segs + _PY_LIST([k])
                                if _is_scalar(v):
                                    _append_entry(root_name, _format_path(root_name, child_segs), ks, v)
                                elif depth < max_depth:
                                    _walk_container(v, root_name, child_segs, depth + 1)
                            except Exception:
                                continue
                    elif isinstance(obj, (_PY_LIST, _PY_TUPLE)):
                        try:
                            limit = min(len(obj), 64)
                        except Exception:
                            return
                        for idx in range(limit):
                            if _at_cap(root_name):
                                return
                            try:
                                v = obj[idx]
                                if _is_skippable_value(v):
                                    continue
                                child_segs = segs + _PY_LIST([idx])
                                if _is_scalar(v):
                                    _append_entry(root_name, _format_path(root_name, child_segs), u"[%d]" % idx, v)
                                elif depth < max_depth:
                                    _walk_container(v, root_name, child_segs, depth + 1)
                            except Exception:
                                continue
                    else:
                        try:
                            d = getattr(obj, "__dict__", None)
                        except Exception:
                            return
                        if isinstance(d, _PY_DICT):
                            try:
                                items = _PY_LIST(d.items())
                            except Exception:
                                return
                            for k, v in items:
                                if _at_cap(root_name):
                                    return
                                try:
                                    ks = _to_text(k)
                                    if ks.startswith(u"_"):
                                        continue
                                    if _is_skippable_value(v):
                                        continue
                                    child_segs = segs + _PY_LIST([ks])
                                    if _is_scalar(v):
                                        _append_entry(root_name, _format_path(root_name, child_segs), ks, v)
                                    elif depth < max_depth:
                                        _walk_container(v, root_name, child_segs, depth + 1)
                                except Exception:
                                    continue
                except Exception:
                    pass
                finally:
                    visited.discard(oid)

            # Scan persistent FIRST so large store namespaces can never starve persistent.* variables/flags.
            # Within each namespace, emit ALL top-level scalars before walking nested containers so large
            # dicts/objects never starve top-level switches or flags (especially in Python 2.7 unordered dicts).
            pers = _get_persistent()
            if pers is not None:
                try:
                    pd = getattr(pers, "__dict__", None)
                except Exception:
                    pd = None
                if isinstance(pd, _PY_DICT):
                    visited.add(id(pers))
                    visited.add(id(pd))
                    try:
                        p_items = _PY_LIST(pd.items())
                    except Exception:
                        p_items = _PY_LIST()
                    p_nested = _PY_LIST()
                    for k, v in p_items:
                        try:
                            ks = _to_text(k)
                            if ks.startswith(u"_"):
                                continue
                            if _is_skippable_value(v):
                                continue
                            if _is_scalar(v):
                                results.append((_format_path(u"persistent", _PY_LIST([ks])), ks, v))
                                counts[u"persistent"] += 1
                            elif max_depth >= 1:
                                p_nested.append((ks, v))
                        except Exception:
                            continue
                    for ks, v in p_nested:
                        if _at_cap(u"persistent"):
                            break
                        try:
                            _walk_container(v, u"persistent", _PY_LIST([ks]), 1)
                        except Exception:
                            continue

            st = _get_store()
            if st is not None:
                try:
                    sd = getattr(st, "__dict__", None)
                except Exception:
                    sd = None
                if isinstance(sd, _PY_DICT):
                    visited.add(id(st))
                    visited.add(id(sd))
                    try:
                        s_items = _PY_LIST(sd.items())
                    except Exception:
                        s_items = _PY_LIST()
                    s_nested = _PY_LIST()
                    for k, v in s_items:
                        try:
                            ks = _to_text(k)
                            if ks.startswith(u"_") or ks in _SKIP_STORE_KEYS:
                                continue
                            if _is_skippable_value(v):
                                continue
                            if _is_scalar(v):
                                results.append((_format_path(u"store", _PY_LIST([ks])), ks, v))
                                counts[u"store"] += 1
                            elif max_depth >= 1:
                                s_nested.append((ks, v))
                        except Exception:
                            continue
                    for ks, v in s_nested:
                        if _at_cap(u"store"):
                            break
                        try:
                            _walk_container(v, u"store", _PY_LIST([ks]), 1)
                        except Exception:
                            continue
            return results

        def _expand_keywords(raw_terms):
            tokens = _PY_SET()
            for item in raw_terms:
                if not item:
                    continue
                low = _to_text(item).strip().lower()
                if not low:
                    continue
                tokens.add(low)
                for part in re.split(u"[\\s,;/]+", low):
                    if part:
                        tokens.add(part)
            expanded = _PY_SET(tokens)
            for group in _STAT_SYNONYMS:
                for tok in tokens:
                    if tok in group or any((tok in g or g in tok) for g in group if len(tok) >= 2 and len(g) >= 2):
                        for g in group:
                            expanded.add(g)
                        break
            return expanded

        def _safe_restart_interaction():
            fn = getattr(_renpy_api, "restart_interaction", None)
            if callable(fn):
                try:
                    fn()
                except Exception:
                    pass

        def _iter_showing_images():
            found = _PY_LIST()
            seen = _PY_SET()

            def _add(layer, tag, attrs):
                ly = _to_text(layer or u"master")
                tg = _to_text(tag)
                if not tg:
                    return
                key = (ly, tg)
                if key in seen:
                    return
                seen.add(key)
                attr_tuple = _PY_TUPLE(_to_text(a) for a in (attrs or ()))
                found.append((ly, tg, attr_tuple))

            game = getattr(_renpy_pkg, "game", None)
            ctx = None
            if game is not None and callable(getattr(game, "context", None)):
                try:
                    ctx = game.context()
                except Exception:
                    ctx = None
            images = getattr(ctx, "images", None) if ctx is not None else None

            if images is not None:
                shown = getattr(images, "shown", None)
                attrs_map = getattr(images, "attributes", None)
                if isinstance(shown, (_PY_DICT, _PY_SET, _PY_LIST, _PY_TUPLE)):
                    for item in _PY_LIST(shown):
                        if isinstance(item, (_PY_TUPLE, _PY_LIST)) and len(item) >= 2:
                            ly, tg = item[0], item[1]
                            attrs = ()
                            if isinstance(attrs_map, _PY_DICT):
                                attrs = attrs_map.get((ly, tg), ())
                            _add(ly, tg, attrs)

                showing = getattr(images, "showing", None)
                if isinstance(showing, _PY_DICT):
                    for k, v in _PY_LIST(showing.items()):
                        if isinstance(k, (_PY_TUPLE, _PY_LIST)) and len(k) >= 2:
                            _add(k[0], k[1], v if isinstance(v, (_PY_TUPLE, _PY_LIST)) else ())
                        elif isinstance(v, _PY_DICT):
                            for tg, attrs in _PY_LIST(v.items()):
                                _add(k, tg, attrs if isinstance(attrs, (_PY_TUPLE, _PY_LIST)) else ())

            get_tags = getattr(_renpy_api, "get_showing_tags", None)
            get_attrs = getattr(_renpy_api, "get_attributes", None)
            if callable(get_tags):
                for ly in (u"master", u"screens", u"overlay"):
                    try:
                        tags = get_tags(ly)
                    except Exception:
                        continue
                    for tg in _PY_LIST(tags or ()):
                        attrs = ()
                        if callable(get_attrs):
                            try:
                                a = get_attrs(tg, layer=ly)
                                if a:
                                    attrs = a
                            except Exception:
                                pass
                        _add(ly, tg, attrs)
            return found

        def _is_mosaic_name(text):
            s = _to_text(text)
            if not s:
                return False
            if _UI_BLUR_NOISE_RE.search(s) and (not _MOSAIC_STRONG_RE.search(s)):
                return False
            return bool(_MOSAIC_RE.search(s))

        def _is_mosaic_image(tag, attrs):
            full_name = u" ".join(_PY_LIST([_to_text(tag)]) + _PY_LIST([_to_text(a) for a in (attrs or ())]))
            return _is_mosaic_name(full_name)

        def _hide_image_tag(layer, tag):
            fn = getattr(_renpy_api, "hide", None)
            if not callable(fn):
                return False
            try:
                fn(tag, layer=layer)
                return True
            except TypeError:
                try:
                    fn(tag)
                    return True
                except Exception:
                    return False
            except Exception:
                return False

        def _show_image_tag(layer, tag, attrs):
            fn = getattr(_renpy_api, "show", None)
            if not callable(fn):
                return False
            name_tuple = (tag,) + _PY_TUPLE(attrs or ())
            try:
                fn(name_tuple, layer=layer)
                return True
            except TypeError:
                try:
                    fn(name_tuple)
                    return True
                except Exception:
                    return False
            except Exception:
                return False

        def _store_search_session(search_id, paths):
            sessions = _state["search_sessions"]
            order = _state["search_order"]
            sessions[search_id] = paths
            order.append(search_id)
            while len(order) > 16:
                oldest = order.pop(0)
                sessions.pop(oldest, None)

        def _handle_stats_find(body):
            raw_terms = _PY_LIST()
            for field in (u"category", u"keyword", u"query"):
                v = body.get(field)
                if v:
                    raw_terms.append(v)
            kws = body.get(u"keywords")
            if isinstance(kws, _PY_LIST):
                raw_terms.extend(kws)
            terms = _expand_keywords(raw_terms)
            has_cur_val = (u"currentValue" in body and body.get(u"currentValue") is not None)
            cur_val = body.get(u"currentValue")
            prev_id = _to_text(body.get(u"previousSearchId") or u"")
            max_results = _py_builtins.int(body.get(u"maxResults") or 50)

            candidates = _PY_LIST()
            if prev_id and prev_id in _state["search_sessions"]:
                for p in _state["search_sessions"][prev_id]:
                    ok, _par, _seg, val, canonical = _resolve_path(p)
                    if ok and _is_scalar(val):
                        candidates.append((canonical, canonical.split(u".")[-1], val))
            else:
                candidates = _iter_scalar_entries(max_depth=2)

            scored = _PY_LIST()
            for path, name, val in candidates:
                if has_cur_val and not _values_equal(val, cur_val):
                    continue
                score = 0
                low_name = name.lower()
                low_path = path.lower()
                if terms:
                    for tok in terms:
                        if low_name == tok:
                            score = max(score, 100)
                        elif tok in low_name:
                            score = max(score, 70)
                        elif tok in low_path:
                            score = max(score, 40)
                    if score == 0:
                        continue
                else:
                    score = 50
                scored.append((score, path, name, val))

            scored.sort(key=lambda item: (-item[0], item[1]))
            _state["search_seq"] += 1
            search_id = u"renpy_stat_%d" % _state["search_seq"]
            _store_search_session(search_id, _PY_LIST([item[1] for item in scored[:max_results * 4]]))

            matches = _PY_LIST()
            for score, path, name, val in scored[:max_results]:
                matches.append(_PY_DICT([
                    (u"path", path),
                    (u"name", name),
                    (u"value", _json_safe_value(val)),
                    (u"type", _type_name(val)),
                    (u"score", score),
                    (u"frozen", path in _state["freezes"]),
                ]))
            return _PY_DICT([(u"searchId", search_id), (u"matches", matches), (u"total", len(scored))])

        def _handle_values_search(body):
            has_val = (u"value" in body) or (u"currentValue" in body)
            target = body.get(u"value") if u"value" in body else body.get(u"currentValue")
            val_type = _to_text(body.get(u"type") or u"").strip().lower()
            prev_id = _to_text(body.get(u"previousSearchId") or u"")
            max_results = _py_builtins.int(body.get(u"maxResults") or 100)

            candidates = _PY_LIST()
            if prev_id and prev_id in _state["search_sessions"]:
                for p in _state["search_sessions"][prev_id]:
                    ok, _par, _seg, val, canonical = _resolve_path(p)
                    if ok and _is_scalar(val):
                        candidates.append((canonical, canonical.split(u".")[-1], val))
            else:
                candidates = _iter_scalar_entries(max_depth=2)

            matched = _PY_LIST()
            for path, name, val in candidates:
                tname = _type_name(val)
                if val_type:
                    if val_type == u"number" and tname not in (u"int", u"float"):
                        continue
                    elif val_type != u"number" and tname != val_type:
                        continue
                if has_val and target is not None:
                    if not _values_equal(val, target):
                        continue
                matched.append((path, name, val))

            _state["search_seq"] += 1
            search_id = u"renpy_val_%d" % _state["search_seq"]
            _store_search_session(search_id, _PY_LIST([item[0] for item in matched[:max_results * 4]]))

            out = _PY_LIST()
            for path, name, val in matched[:max_results]:
                out.append(_PY_DICT([
                    (u"path", path),
                    (u"name", name),
                    (u"value", _json_safe_value(val)),
                    (u"type", _type_name(val)),
                    (u"frozen", path in _state["freezes"]),
                ]))
            return _PY_DICT([(u"searchId", search_id), (u"matches", out), (u"total", len(matched))])

        def _handle_objects_inspect(body):
            path_str = _to_text(body.get(u"path") or u"store")
            max_entries = _py_builtins.int(body.get(u"maxEntries") or 100)
            ok, _par, _seg, obj, canonical = _resolve_path(path_str)
            if not ok:
                raise KeyError(u"Path not found: %s" % path_str)

            entries = _PY_LIST()
            if isinstance(obj, _PY_DICT):
                root_name, segs = _parse_path(canonical)
                for k, v in _PY_LIST(obj.items())[:max_entries]:
                    ks = _to_text(k)
                    if ks.startswith(u"_") or _is_skippable_value(v):
                        continue
                    entries.append(_PY_DICT([
                        (u"name", ks),
                        (u"path", _format_path(root_name, segs + _PY_LIST([k]))),
                        (u"type", _type_name(v)),
                        (u"value", _json_safe_value(v)),
                    ]))
            elif isinstance(obj, (_PY_LIST, _PY_TUPLE)):
                root_name, segs = _parse_path(canonical)
                for idx in range(min(len(obj), max_entries)):
                    v = obj[idx]
                    entries.append(_PY_DICT([
                        (u"name", u"[%d]" % idx),
                        (u"path", _format_path(root_name, segs + _PY_LIST([idx]))),
                        (u"type", _type_name(v)),
                        (u"value", _json_safe_value(v)),
                    ]))
            else:
                d = getattr(obj, "__dict__", None)
                if isinstance(d, _PY_DICT):
                    root_name, segs = _parse_path(canonical)
                    is_store_root = (canonical == u"store")
                    for k, v in _PY_LIST(d.items()):
                        ks = _to_text(k)
                        if ks.startswith(u"_") or _is_skippable_value(v):
                            continue
                        if is_store_root and ks in _SKIP_STORE_KEYS:
                            continue
                        entries.append(_PY_DICT([
                            (u"name", ks),
                            (u"path", _format_path(root_name, segs + _PY_LIST([ks]))),
                            (u"type", _type_name(v)),
                            (u"value", _json_safe_value(v)),
                        ]))
                        if len(entries) >= max_entries:
                            break
            return _PY_DICT([
                (u"path", canonical),
                (u"type", _type_name(obj)),
                (u"value", _json_safe_value(obj)),
                (u"entries", entries),
                (u"total", len(entries)),
            ])

        def _handle_members_read(body):
            path_str = _to_text(body.get(u"path") or body.get(u"member") or body.get(u"name") or u"")
            if not path_str:
                raise ValueError(u"Missing path")
            ok, _par, _seg, val, canonical = _resolve_path(path_str)
            if not ok:
                raise KeyError(u"Member not found: %s" % path_str)
            return _PY_DICT([
                (u"path", canonical),
                (u"value", _json_safe_value(val)),
                (u"type", _type_name(val)),
                (u"frozen", canonical in _state["freezes"]),
            ])

        def _write_single_member(body, restart=True):
            path_str = _to_text(body.get(u"path") or body.get(u"member") or body.get(u"name") or u"")
            if not path_str:
                raise ValueError(u"Missing path")
            mode = _to_text(body.get(u"mode") or u"set").strip().lower()
            raw_val = body.get(u"value")
            has_freeze = (u"freeze" in body and body.get(u"freeze") is not None)
            freeze_flag = _py_builtins.bool(body.get(u"freeze")) if has_freeze else None

            root_name, segments = _parse_path(path_str)
            if not segments:
                raise ValueError(u"Cannot overwrite root object")

            ok, parent, last_seg, before, canonical = _resolve_path(path_str)
            if not ok:
                cur = _resolve_root(root_name)
                if cur is None:
                    raise KeyError(u"Root not found: %s" % root_name)
                parent = cur
                for seg in segments[:-1]:
                    step_ok, nxt = _get_child(parent, seg)
                    if not step_ok:
                        raise KeyError(u"Parent path not found: %s" % path_str)
                    parent = nxt
                last_seg = segments[-1]
                before = None
                canonical = _format_path(root_name, segments)

            if mode == u"add":
                if not isinstance(before, _INT_TYPES + (_py_builtins.float,)) or isinstance(before, _py_builtins.bool):
                    raise ValueError(u"Target is not numeric for add mode: %s" % canonical)
                delta = _coerce_value(before, raw_val)
                if isinstance(before, _INT_TYPES) and isinstance(delta, _INT_TYPES):
                    target = _py_builtins.int(before) + _py_builtins.int(delta)
                else:
                    target = _py_builtins.float(before) + _py_builtins.float(delta)
            else:
                target = _coerce_value(before, raw_val)

            if not _set_child(parent, last_seg, target):
                raise RuntimeError(u"Failed to write member: %s" % canonical)

            if has_freeze:
                if freeze_flag:
                    _set_freeze_entry(canonical, target, root_name, segments)
                else:
                    _state["freezes"].pop(canonical, None)
            elif canonical in _state["freezes"]:
                _set_freeze_entry(canonical, target, root_name, segments)

            _ok_after, _p2, _s2, after, _c2 = _resolve_path(canonical)
            if restart:
                _safe_restart_interaction()

            return _PY_DICT([
                (u"path", canonical),
                (u"before", _json_safe_value(before)),
                (u"target", _json_safe_value(target)),
                (u"after", _json_safe_value(after)),
                (u"verified", _py_builtins.bool(_ok_after and _values_equal(after, target))),
                (u"frozen", canonical in _state["freezes"]),
            ])

        def _handle_progression_inspect(_body):
            filename, line = u"unknown", 0
            get_fl = getattr(_renpy_api, "get_filename_line", None)
            if callable(get_fl):
                try:
                    fl = get_fl()
                    if isinstance(fl, (_PY_TUPLE, _PY_LIST)) and len(fl) >= 2:
                        filename = _to_text(fl[0])
                        line = _py_builtins.int(fl[1])
                except Exception:
                    pass

            screen_name = u""
            cur_scr = getattr(_renpy_api, "current_screen", None)
            if callable(cur_scr):
                try:
                    scr = cur_scr()
                    if scr is not None:
                        sn = getattr(scr, "screen_name", None)
                        if isinstance(sn, (_PY_TUPLE, _PY_LIST)) and sn:
                            screen_name = _to_text(sn[0])
                        elif sn:
                            screen_name = _to_text(sn)
                except Exception:
                    pass

            showing_tags = sorted(_PY_LIST(_PY_SET(tg for _ly, tg, _attrs in _iter_showing_images())))

            store_flags = _PY_DICT()
            persistent_flags = _PY_DICT()
            for path, name, val in _iter_scalar_entries(max_depth=1):
                if path.startswith(u"store."):
                    if len(store_flags) < 60:
                        store_flags[name] = _json_safe_value(val)
                elif path.startswith(u"persistent."):
                    if len(persistent_flags) < 60:
                        persistent_flags[name] = _json_safe_value(val)

            return _PY_DICT([
                (u"filename", filename),
                (u"line", line),
                (u"currentScreen", screen_name),
                (u"showingTags", showing_tags),
                (u"storeFlags", store_flags),
                (u"persistentFlags", persistent_flags),
                (u"frozenCount", len(_state["freezes"])),
            ])

        def _handle_cheats_apply(body):
            applied = _PY_LIST()
            errors = _PY_LIST()
            if body.get(u"unfreezeAll"):
                cleared = len(_state["freezes"])
                _state["freezes"].clear()
                applied.append(_PY_DICT([(u"action", u"unfreezeAll"), (u"cleared", cleared)]))
            unfreeze_list = body.get(u"unfreeze")
            if isinstance(unfreeze_list, _PY_LIST):
                for raw_target in unfreeze_list:
                    target_str = _to_text(raw_target).strip()
                    if not target_str:
                        continue
                    if target_str == u"*":
                        cleared = len(_state["freezes"])
                        _state["freezes"].clear()
                        applied.append(_PY_DICT([(u"action", u"unfreezeAll"), (u"cleared", cleared)]))
                    else:
                        root_name, segments = _parse_path(target_str)
                        canonical = _format_path(root_name, segments) if segments else target_str
                        removed = (_state["freezes"].pop(canonical, None) is not None) or (_state["freezes"].pop(target_str, None) is not None)
                        applied.append(_PY_DICT([(u"action", u"unfreeze"), (u"path", canonical), (u"removed", removed)]))
            ops = body.get(u"operations") or body.get(u"cheats") or body.get(u"writes") or _PY_LIST()
            wrote_any = False
            for op in ops:
                if isinstance(op, _PY_DICT):
                    applied.append(_write_single_member(op, restart=False))
                    wrote_any = True
            if wrote_any:
                _safe_restart_interaction()
            return _PY_DICT([
                (u"applied", applied),
                (u"errors", errors),
                (u"count", len(applied)),
                (u"freezesCount", len(_state["freezes"])),
            ])

