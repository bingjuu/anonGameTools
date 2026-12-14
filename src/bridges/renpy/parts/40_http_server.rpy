        def _run_on_main_thread(fn, timeout=5.0):
            ev = threading.Event()
            box = _PY_DICT(ok=False, result=None, error=None, cancelled=False)
            _main_queue.put((fn, ev, box))
            invoke_fn = getattr(_renpy_api, "invoke_in_main_thread", None)
            if callable(invoke_fn):
                try:
                    invoke_fn(_periodic_tick)
                except Exception:
                    pass
            if not ev.wait(timeout):
                box["cancelled"] = True
                return False, None, u"main-thread-timeout"
            return box["ok"], box["result"], box["error"]

        def _envelope_ok(result):
            return _PY_DICT([
                (u"protocolVersion", u"2"),
                (u"ok", True),
                (u"state", u"executed"),
                (u"sessionId", _state["session_id"]),
                (u"pid", os.getpid()),
                (u"runtime", u"renpy"),
                (u"result", result),
            ])

        def _envelope_err(message):
            return _PY_DICT([
                (u"protocolVersion", u"2"),
                (u"ok", False),
                (u"state", u"error"),
                (u"sessionId", _state["session_id"]),
                (u"pid", os.getpid()),
                (u"runtime", u"renpy"),
                (u"error", _to_text(message)),
            ])

        _POST_ROUTES = _PY_DICT([
            (u"/stats/find", _handle_stats_find),
            (u"/values/search", _handle_values_search),
            (u"/objects/inspect", _handle_objects_inspect),
            (u"/members/read", _handle_members_read),
            (u"/members/write", _write_single_member),
            (u"/progression/inspect", _handle_progression_inspect),
            (u"/cheats/apply", _handle_cheats_apply),
            (u"/mosaic/candidates", _handle_mosaic_candidates),
            (u"/mosaic/apply", _handle_mosaic_apply),
            (u"/mosaic/restore", _handle_mosaic_restore),
            (u"/config/update", _handle_config_update),
            (u"/speed/set", _handle_speed_set),
            (u"/database/summary", _handle_database_summary),
            (u"/database/query", _handle_database_summary),
        ])

        def _parse_query_params(raw_path):
            if "?" not in raw_path:
                return _to_text(raw_path), _PY_DICT()
            path_part, qs = raw_path.split("?", 1)
            parsed = _parse_qs(qs, keep_blank_values=False)
            out = _PY_DICT()
            for k, vals in _PY_LIST(parsed.items()):
                if vals:
                    out[_to_text(k)] = _to_text(vals[0])
            return _to_text(path_part), out

        _MAX_BODY_BYTES = 2 * 1024 * 1024
        _SOCKET_TIMEOUT_SEC = 15.0
        _CONN_SEMAPHORE = threading.BoundedSemaphore(16)

        def _acquire_conn_slot(timeout=2.0):
            deadline = time.time() + timeout
            while True:
                if _CONN_SEMAPHORE.acquire(False):
                    return True
                if time.time() >= deadline:
                    return False
                time.sleep(0.02)

        def _is_valid_loopback_host(host_header):
            h = _to_text(host_header).strip()
            if not h:
                return False
            for ch in h:
                code = _py_builtins.ord(ch)
                if code <= 32 or code >= 127 or ch == u",":
                    return False
            if h.startswith(u"["):
                end_idx = h.find(u"]")
                if end_idx <= 1:
                    return False
                if h[1:end_idx] != u"::1":
                    return False
                rest = h[end_idx + 1:]
                if not rest:
                    return True
                if not rest.startswith(u":"):
                    return False
                port_s = rest[1:]
            else:
                if u":" in h:
                    parts = h.split(u":")
                    if len(parts) != 2:
                        return False
                    host_part, port_s = parts[0], parts[1]
                else:
                    host_part, port_s = h, u""
                if host_part.lower() not in (u"127.0.0.1", u"localhost"):
                    return False
            if not port_s:
                return True
            if len(port_s) > 5 or not port_s.isdigit():
                return False
            p = _py_builtins.int(port_s)
            return 1 <= p <= 65535

        class _PayloadTooLargeError(Exception):
            pass

        class _InvalidContentLengthError(Exception):
            pass

        def _constant_time_equals(a, b):
            ba = _to_utf8_bytes(_to_text(a))
            bb = _to_utf8_bytes(_to_text(b))
            compare_fn = getattr(hmac, "compare_digest", None)
            if compare_fn is not None:
                return _py_builtins.bool(compare_fn(ba, bb))
            la = len(ba)
            lb = len(bb)
            max_len = la if la > lb else lb
            diff = la ^ lb
            for idx in range(max_len):
                ca = ord(ba[idx:idx + 1]) if idx < la else 0
                cb = ord(bb[idx:idx + 1]) if idx < lb else 0
                diff |= ca ^ cb
            return diff == 0

        class _BridgeHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"
            timeout = _SOCKET_TIMEOUT_SEC

            def setup(self):
                BaseHTTPRequestHandler.setup(self)
                try:
                    self.connection.settimeout(_SOCKET_TIMEOUT_SEC)
                except Exception:
                    pass

            def log_message(self, fmt, *args):
                return

            def _header_values(self, name):
                if hasattr(self.headers, "get_all"):
                    vals = self.headers.get_all(name)
                    return vals if vals else _PY_LIST()
                if hasattr(self.headers, "getheaders"):
                    return self.headers.getheaders(name)
                v = self.headers.get(name)
                return _PY_LIST([v]) if v is not None else _PY_LIST()

            def _send_json(self, status_code, payload_obj):
                raw = _to_utf8_bytes(json.dumps(payload_obj, ensure_ascii=False))
                self.close_connection = True
                self.send_response(status_code)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", _py_builtins.str(len(raw)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(raw)

            def _check_auth(self):
                if self._header_values("Origin"):
                    self._send_json(403, _envelope_err(u"cross-origin-forbidden"))
                    return False
                fetch_sites = self._header_values("Sec-Fetch-Site")
                if fetch_sites and (len(fetch_sites) != 1 or _to_text(fetch_sites[0]).strip().lower() != u"none"):
                    self._send_json(403, _envelope_err(u"cross-origin-forbidden"))
                    return False
                hosts = self._header_values("Host")
                if hosts and (len(hosts) != 1 or not _is_valid_loopback_host(hosts[0])):
                    self._send_json(403, _envelope_err(u"invalid-host"))
                    return False
                req_tok = _to_text(self.headers.get("X-UnityTools-Token", ""))
                if not _constant_time_equals(req_tok, _state["token"]):
                    self._send_json(401, _envelope_err(u"unauthorized"))
                    return False
                req_sess = _to_text(self.headers.get("X-UnityTools-Session", ""))
                if req_sess and _state["session_id"] and not _constant_time_equals(req_sess, _state["session_id"]):
                    self._send_json(401, _envelope_err(u"session-mismatch"))
                    return False
                return True

            def _read_json_body(self):
                raw_len = self.headers.get("Content-Length")
                if raw_len is None:
                    return _PY_DICT()
                try:
                    length = _py_builtins.int(_to_text(raw_len).strip())
                except (ValueError, TypeError):
                    raise _InvalidContentLengthError(u"invalid-content-length")
                if length < 0:
                    raise _InvalidContentLengthError(u"invalid-content-length")
                if length > _MAX_BODY_BYTES:
                    raise _PayloadTooLargeError(u"payload-too-large")
                if length == 0:
                    return _PY_DICT()
                raw = self.rfile.read(length)
                if not raw:
                    return _PY_DICT()
                parsed = json.loads(_to_text(raw))
                return parsed if isinstance(parsed, _PY_DICT) else _PY_DICT()

            def do_GET(self):
                try:
                    if not self._check_auth():
                        return
                    path, qparams = _parse_query_params(self.path)
                    if path == u"/capabilities":
                        result = _PY_DICT([
                            (u"runtime", u"renpy"),
                            (u"adapter", u"renpy"),
                            (u"pythonVersion", u"%d.%d.%d" % sys.version_info[:3]),
                            (u"translationEnabled", _py_builtins.bool(_state["translation_enabled"])),
                            (u"demosaicEnabled", _py_builtins.bool(_state["demosaic_enabled"])),
                            (u"capabilities", _PY_LIST(_CAPABILITIES)),
                        ])
                        self._send_json(200, _envelope_ok(result))
                        return
                    if path == u"/database/summary":
                        ok, res, err = _run_on_main_thread(lambda: _handle_database_summary(qparams), timeout=6.0)
                        if ok:
                            self._send_json(200, _envelope_ok(res))
                        else:
                            code = 504 if err == u"main-thread-timeout" else 400
                            self._send_json(code, _envelope_err(err or u"execution-failed"))
                        return
                    self._send_json(404, _envelope_err(u"not-found: %s" % path))
                except Exception as exc:
                    try:
                        self._send_json(500, _envelope_err(_to_text(exc)))
                    except Exception:
                        pass

            def do_POST(self):
                try:
                    if not self._check_auth():
                        return
                    path = _to_text(self.path.split("?", 1)[0])
                    handler = _POST_ROUTES.get(path)
                    if handler is None:
                        self._send_json(404, _envelope_err(u"not-found: %s" % path))
                        return
                    try:
                        body = self._read_json_body()
                    except _PayloadTooLargeError as exc:
                        self._send_json(413, _envelope_err(_to_text(exc) or u"payload-too-large"))
                        return
                    except _InvalidContentLengthError as exc:
                        self._send_json(400, _envelope_err(_to_text(exc) or u"invalid-content-length"))
                        return
                    except Exception as exc:
                        self._send_json(400, _envelope_err(u"invalid-json: %s" % _to_text(exc)))
                        return
                    ok, res, err = _run_on_main_thread(lambda: handler(body), timeout=6.0)
                    if ok:
                        self._send_json(200, _envelope_ok(res))
                    else:
                        code = 504 if err == u"main-thread-timeout" else 400
                        self._send_json(code, _envelope_err(err or u"execution-failed"))
                except Exception as exc:
                    try:
                        self._send_json(500, _envelope_err(_to_text(exc)))
                    except Exception:
                        pass

        class _ThreadingHTTPServer(ThreadingMixIn, HTTPServer):
            daemon_threads = True
            allow_reuse_address = False

            def process_request(self, request, client_address):
                if not _acquire_conn_slot(2.0):
                    try:
                        request.settimeout(2.0)
                        body = _to_utf8_bytes(json.dumps(_envelope_err(u"too-many-requests"), ensure_ascii=False))
                        hdr = _to_utf8_bytes(
                            u"HTTP/1.1 429 Too Many Requests\r\n"
                            u"Content-Type: application/json; charset=utf-8\r\n"
                            u"Content-Length: %d\r\n"
                            u"Connection: close\r\n\r\n" % len(body)
                        )
                        request.sendall(hdr + body)
                    except Exception:
                        pass
                    try:
                        self.shutdown_request(request)
                    except Exception:
                        pass
                    return
                try:
                    ThreadingMixIn.process_request(self, request, client_address)
                except Exception:
                    _CONN_SEMAPHORE.release()
                    raise

            def process_request_thread(self, request, client_address):
                try:
                    ThreadingMixIn.process_request_thread(self, request, client_address)
                finally:
                    _CONN_SEMAPHORE.release()

        def _atomic_write_json(path, obj):
            payload = _to_utf8_bytes(json.dumps(obj, ensure_ascii=False))
            parent = os.path.dirname(path)
            if parent and not os.path.isdir(parent):
                try:
                    os.makedirs(parent)
                except OSError:
                    pass
            tmp_path = u"%s.%d.tmp" % (path, os.getpid())
            f = open(tmp_path, "wb")
            try:
                f.write(payload)
                f.flush()
            finally:
                f.close()
            if hasattr(os, "replace"):
                os.replace(tmp_path, path)
            else:
                try:
                    if os.path.exists(path):
                        os.remove(path)
                except OSError:
                    pass
                os.rename(tmp_path, path)

        # Register periodic callback & optional translation filter before exposing HTTP server
        cfg = _get_config()
        if cfg is not None:
            cbs = getattr(cfg, "periodic_callbacks", None)
            if isinstance(cbs, _PY_LIST):
                cbs.append(_periodic_tick)
        if _state["translation_enabled"] and _state["translation_url"]:
            _ensure_text_filter_installed()

        try:
            server = _ThreadingHTTPServer(("127.0.0.1", 0), _BridgeHandler)
        except Exception:
            return

        port = _py_builtins.int(server.server_address[1])
        handshake_obj = _PY_DICT([
            (u"protocolVersion", u"1"),
            (u"sessionId", _state["session_id"]),
            (u"runtime", u"renpy"),
            (u"pid", os.getpid()),
            (u"port", port),
        ])
        try:
            _atomic_write_json(handshake_path, handshake_obj)
        except Exception:
            try:
                server.server_close()
            except Exception:
                pass
            return

        t = threading.Thread(target=server.serve_forever, args=(0.2,))
        t.daemon = True
        t.start()
        setattr(_renpy_pkg, "_anongametools_bridge_server", server)

    _anongametools_bridge_boot()
