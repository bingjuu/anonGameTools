        def _cache_get(text):
            with _cache_lock:
                cache = _state["translation_cache"]
                cached = cache.get(text)
                if cached is not None:
                    if hasattr(cache, "move_to_end"):
                        cache.move_to_end(text)
                    else:
                        del cache[text]
                        cache[text] = cached
                return cached

        def _cache_put(text, translated):
            with _cache_lock:
                cache = _state["translation_cache"]
                if text in cache:
                    cache[text] = translated
                    if hasattr(cache, "move_to_end"):
                        cache.move_to_end(text)
                    else:
                        del cache[text]
                        cache[text] = translated
                else:
                    while len(cache) >= _TRANSLATION_CACHE_CAP:
                        cache.popitem(last=False)
                    cache[text] = translated

        def _close_tr_conn():
            conn = _tr_conn_state.get("conn")
            _tr_conn_state["conn"] = None
            _tr_conn_state["key"] = None
            if conn is not None:
                try:
                    conn.close()
                except Exception:
                    pass

        def _post_translation_keepalive(url_str, payload, headers):
            parts = _urlsplit(url_str)
            scheme = (parts.scheme or u"http").lower()
            host = parts.hostname or u"127.0.0.1"
            port = parts.port or (443 if scheme == u"https" else 80)
            req_path = parts.path or u"/"
            if parts.query:
                req_path = req_path + u"?" + parts.query
            if sys.version_info[0] < 3:
                host_arg = _to_utf8_bytes(host)
                req_path_arg = _to_utf8_bytes(req_path)
            else:
                host_arg = host
                req_path_arg = req_path
            conn_key = (scheme, host_arg, _py_builtins.int(port))

            with _tr_conn_lock:
                for attempt in (0, 1):
                    if _tr_conn_state["conn"] is None or _tr_conn_state["key"] != conn_key:
                        _close_tr_conn()
                        if scheme == u"https":
                            conn = _http_client.HTTPSConnection(host_arg, _py_builtins.int(port), timeout=3.0)
                        else:
                            conn = _http_client.HTTPConnection(host_arg, _py_builtins.int(port), timeout=3.0)
                        _tr_conn_state["conn"] = conn
                        _tr_conn_state["key"] = conn_key
                    else:
                        conn = _tr_conn_state["conn"]
                    try:
                        conn.request("POST", req_path_arg, body=payload, headers=headers)
                        resp = conn.getresponse()
                        status = _py_builtins.int(getattr(resp, "status", 0))
                        raw_resp = resp.read()
                        conn_hdr = _to_text(resp.getheader("connection") or "").strip().lower()
                        if getattr(resp, "will_close", False) or conn_hdr == u"close":
                            _close_tr_conn()
                        return status, raw_resp
                    except (_http_client.HTTPException, _socket.error, OSError, IOError) as exc:
                        _close_tr_conn()
                        if attempt == 0 and not isinstance(exc, _socket.timeout):
                            continue
                        raise

        def _translate_single_text(raw_text):
            if not _state["translation_enabled"] or not _state["translation_url"]:
                return raw_text
            if not raw_text or not isinstance(raw_text, _STRING_TYPES):
                return raw_text
            text = _to_text(raw_text)
            if not text.strip():
                return raw_text

            cached = _cache_get(text)
            if cached is not None:
                return cached

            tokens = _PY_LIST()

            def _repl(match):
                idx = len(tokens)
                tokens.append(match.group(0))
                return u"__AGT_TAG_%d__" % idx

            masked = _TAG_INTERP_RE.sub(_repl, text)
            stripped_for_check = re.sub(u"__AGT_TAG_\\d+__", u"", masked)
            if not stripped_for_check.strip() or _NO_TEXT_RE.match(stripped_for_check):
                return raw_text

            payload = _to_utf8_bytes(json.dumps(_PY_DICT([(u"texts", _PY_LIST([masked]))]), ensure_ascii=False))
            headers = _PY_DICT([
                ("Content-Type", "application/json; charset=utf-8"),
                ("Connection", "keep-alive"),
            ])
            if _state["translation_session"]:
                headers["X-UnityTools-Translation-Session"] = _to_utf8_bytes(_state["translation_session"]) if sys.version_info[0] < 3 else _state["translation_session"]
            if _state["translation_token"]:
                headers["X-UnityTools-Translation-Token"] = _to_utf8_bytes(_state["translation_token"]) if sys.version_info[0] < 3 else _state["translation_token"]
            try:
                status, raw_resp = _post_translation_keepalive(_state["translation_url"], payload, headers)
                if status != 200:
                    return raw_text
                parsed = json.loads(_to_text(raw_resp))
                translations = parsed.get(u"translations") if isinstance(parsed, _PY_DICT) else None
                if not isinstance(translations, _PY_LIST) or not translations:
                    return raw_text
                translated = _to_text(translations[0])
                for idx, orig_tok in enumerate(tokens):
                    translated = translated.replace(u"__AGT_TAG_%d__" % idx, orig_tok)
                _cache_put(text, translated)
                return translated
            except Exception:
                # Never cache transient errors or timeouts!
                return raw_text

        def _make_text_filter(prev_filter):
            def _wrapped_filter(text):
                if callable(prev_filter):
                    try:
                        text = prev_filter(text)
                    except Exception:
                        pass
                return _translate_single_text(text)
            return _wrapped_filter

        def _ensure_text_filter_installed():
            cfg = _get_config()
            if cfg is None:
                return
            current = getattr(cfg, "say_menu_text_filter", None)
            if current is _state["wrapped_text_filter"] and current is not None:
                return
            if not _state["translation_enabled"] or not _state["translation_url"]:
                return
            wrapped = _make_text_filter(current)
            _state["wrapped_text_filter"] = wrapped
            cfg.say_menu_text_filter = wrapped

        def _periodic_tick():
            # 1. Drain main-thread RPC queue
            processed = 0
            while processed < 16:
                try:
                    fn, ev, box = _main_queue.get_nowait()
                except _queue.Empty:
                    break
                processed += 1
                if box.get("cancelled"):
                    continue
                try:
                    box["result"] = fn()
                    box["ok"] = True
                except Exception as exc:
                    box["error"] = _to_text(exc)
                    box["ok"] = False
                finally:
                    ev.set()

            # 2. Enforce frozen values (using pre-parsed path tokens)
            if _state["freezes"]:
                changed = False
                for canonical, entry in _PY_LIST(_state["freezes"].items()):
                    try:
                        if isinstance(entry, _PY_DICT) and u"segments" in entry:
                            root_name = entry[u"root"]
                            segments = entry[u"segments"]
                            target = entry[u"target"]
                        else:
                            root_name, segments = _parse_path(canonical)
                            target = entry
                        ok, parent, seg, cur_val = _resolve_parsed_path(root_name, segments)
                        if ok and not _values_equal(cur_val, target):
                            if _set_child(parent, seg, target):
                                changed = True
                    except Exception:
                        pass
                if changed:
                    _safe_restart_interaction()

            # 3. Optional auto-demosaic for newly shown mosaic tags (dirty-checked)
            if _state["demosaic_enabled"]:
                showing = _iter_showing_images()
                sig = _py_builtins.frozenset(showing)
                if sig != _state["demosaic_last_showing_sig"]:
                    _state["demosaic_last_showing_sig"] = sig
                    auto_hid = False
                    for ly, tg, attrs in showing:
                        key = u"%s:%s" % (ly, tg)
                        if key in _state["restored_mosaics"] or key in _state["hidden_mosaics"]:
                            continue
                        if _is_mosaic_image(tg, attrs):
                            if _hide_image_tag(ly, tg):
                                _state["hidden_mosaics"][key] = _PY_DICT(layer=ly, tag=tg, attrs=attrs)
                                auto_hid = True
                    if auto_hid:
                        _state["demosaic_last_showing_sig"] = None
                        _safe_restart_interaction()

            # 4. Keep translation filter chained even if game scripts set say_menu_text_filter later
            if _state["translation_enabled"] and _state["translation_url"]:
                _ensure_text_filter_installed()

