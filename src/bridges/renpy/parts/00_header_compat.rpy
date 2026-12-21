# -*- coding: utf-8 -*-
# Copyright 2026 anonGameTools contributors
# SPDX-License-Identifier: Apache-2.0
# Lightweight loopback bridge for Ren'Py 7 (Python 2.7) and Ren'Py 8 (Python 3.x).
# Deployed temporarily on launch and removed automatically on game exit.

init -999 python:
    def _anongametools_bridge_boot():
        import collections
        import hmac
        import json
        import math
        import os
        import re
        import socket as _socket
        import sys
        import threading
        import time
        import types

        try:
            import builtins as _py_builtins
        except ImportError:
            import __builtin__ as _py_builtins

        _PY_LIST = _py_builtins.list
        _PY_DICT = _py_builtins.dict
        _PY_SET = _py_builtins.set
        _PY_TUPLE = _py_builtins.tuple

        try:
            from http.server import BaseHTTPRequestHandler, HTTPServer
        except ImportError:
            from BaseHTTPServer import BaseHTTPRequestHandler, HTTPServer

        try:
            from socketserver import ThreadingMixIn
        except ImportError:
            from SocketServer import ThreadingMixIn

        try:
            import urllib.request as _urllib_request
        except ImportError:
            import urllib2 as _urllib_request

        try:
            import http.client as _http_client
        except ImportError:
            import httplib as _http_client

        try:
            from urllib.parse import parse_qs as _parse_qs
            from urllib.parse import urlsplit as _urlsplit
        except ImportError:
            from urlparse import parse_qs as _parse_qs
            from urlparse import urlsplit as _urlsplit

        try:
            import queue as _queue
        except ImportError:
            import Queue as _queue

        try:
            _STRING_TYPES = (_py_builtins.basestring,)
            _INT_TYPES = (_py_builtins.int, _py_builtins.long)
        except AttributeError:
            _STRING_TYPES = (_py_builtins.str,)
            _INT_TYPES = (_py_builtins.int,)

        _CLASS_TYPES = (_py_builtins.type,)
        if hasattr(types, "ClassType"):
            _CLASS_TYPES = (_py_builtins.type, types.ClassType)

        def _env_str(name, default=u""):
            val = os.environ.get(name)
            if val is None:
                return default
            if isinstance(val, _py_builtins.bytes):
                try:
                    return val.decode("utf-8")
                except UnicodeDecodeError:
                    try:
                        return val.decode(sys.getfilesystemencoding() or "mbcs", "replace")
                    except Exception:
                        return val.decode("latin-1", "replace")
            return val

        def _to_text(val):
            if val is None:
                return u""
            if isinstance(val, _py_builtins.bytes):
                try:
                    return val.decode("utf-8")
                except UnicodeDecodeError:
                    return val.decode("latin-1", "replace")
            if isinstance(val, _STRING_TYPES):
                return val
            try:
                return u"%s" % (val,)
            except Exception:
                return u""

        def _to_utf8_bytes(text):
            if isinstance(text, _py_builtins.bytes):
                return text
            return text.encode("utf-8")

        token = _env_str("ANONGAMETOOLS_TOKEN")
        handshake_path = _env_str("ANONGAMETOOLS_HANDSHAKE")
        if not token or not handshake_path:
            return

        try:
            import renpy as _renpy_pkg
        except ImportError:
            _renpy_pkg = globals().get("renpy")
        if _renpy_pkg is None:
            return

        _renpy_api = getattr(_renpy_pkg, "exports", None)
        if _renpy_api is None:
            _renpy_api = globals().get("renpy") or _renpy_pkg

        if getattr(_renpy_pkg, "_anongametools_bridge_active", False):
            return
        setattr(_renpy_pkg, "_anongametools_bridge_active", True)

        session_id = _env_str("ANONGAMETOOLS_SESSION_ID")
        translation_url = _env_str("ANONGAMETOOLS_TRANSLATION_URL")
        translation_session = _env_str("ANONGAMETOOLS_TRANSLATION_SESSION")
        translation_token = _env_str("ANONGAMETOOLS_TRANSLATION_TOKEN")
        translation_enabled = (_env_str("ANONGAMETOOLS_TRANSLATION_ENABLED", u"0") == u"1")
        demosaic_enabled = (_env_str("ANONGAMETOOLS_DEMOSAIC_ENABLED", u"0") == u"1")

        # _STAT_SYNONYMS & _MOSAIC_* regexes are generated into 05_vocab.g.py from resources/vocab/game_vocab.json.

        _SKIP_STORE_KEYS = _PY_SET([
            u"renpy", u"config", u"store", u"persistent", u"gui", u"style", u"build",
            u"preferences", u"theme", u"ui", u"im", u"layout", u"adv", u"nvl",
            u"narrator", u"define", u"default", u"layeredimage", u"menu", u"main_menu",
            u"quick_menu", u"save_name", u"mouse_visible", u"suppress_overlay",
            u"default_mouse", u"extend", u"centered", u"vcentered", u"name_only",
            u"voice_can_replay", u"voice_replay", u"voice_sustain", u"anim",
            u"absolute", u"position", u"Color", u"Solid", u"Text", u"Image",
            u"Frame", u"Null", u"Fixed", u"HBox", u"VBox", u"Grid", u"Window",
            u"Transform", u"Animation", u"DynamicDisplayable", u"ConditionSwitch",
            u"ShowingSwitch", u"Dissolve", u"Fade", u"CropMove", u"ImageDissolve",
            u"AlphaDissolve", u"MoveTransition", u"Pixellate", u"MultipleTransition",
            u"ComposeTransition", u"Pause", u"SubTransition", u"ADVSpeaker",
            u"ADVCharacter", u"NVLCharacter", u"Character", u"DynamicCharacter",
            u"Action", u"BarValue", u"FieldValue", u"VariableValue", u"DictValue",
            u"ScreenVariableValue", u"ToggleField", u"ToggleVariable", u"SetField",
            u"SetVariable", u"Return", u"Jump", u"Call", u"Show", u"Hide",
            u"ShowMenu", u"Start", u"Quit", u"MainMenu", u"Rollback", u"Skip",
            u"Preference", u"Play", u"Stop", u"Queue", u"Function", u"NullAction",
            u"FileLoad", u"FileSave", u"FileDelete", u"FilePage", u"QuickSave",
            u"QuickLoad", u"Tooltip", u"Notify", u"Confirm", u"Help", u"OpenURL",
            u"ShowTransient", u"ToggleScreen", u"SelectedIf", u"SensitiveIf",
            u"With", u"AudioData", u"Matrix", u"OffsetMatrix", u"RotateMatrix",
            u"ScaleMatrix", u"IdentityMatrix", u"ColorMatrix", u"InvertMatrix",
            u"ContrastMatrix", u"SaturationMatrix", u"BrightnessMatrix", u"HueMatrix",
            u"TintMatrix", u"OpacityMatrix", u"SepiaMatrix", u"NoRollback",
            u"RevertableList", u"RevertableDict", u"RevertableSet", u"RevertableObject",
            u"list", u"dict", u"set", u"object",
        ])

        _TAG_INTERP_RE = re.compile(u"(\\{\\{|\\[\\[|\\{[^{}]*\\}|\\[[^\\[\\]]*\\])")
        _NO_TEXT_RE = re.compile(u"^[\\s\\W_]*$", re.UNICODE)

        _CAPABILITIES = [
            u"stats.find",
            u"values.search",
            u"object.inspect",
            u"member.read",
            u"member.write",
            u"progression.inspect",
            u"cheats.apply",
            u"mosaic.candidates",
            u"mosaic.apply",
            u"speed.set",
            u"database.summary",
        ]

        _state = _PY_DICT(
            session_id=session_id,
            token=token,
            translation_url=translation_url,
            translation_session=translation_session,
            translation_token=translation_token,
            translation_enabled=translation_enabled,
            demosaic_enabled=demosaic_enabled,
            freezes=_PY_DICT(),
            search_seq=0,
            search_sessions=_PY_DICT(),
            search_order=_PY_LIST(),
            inspect_cursor_seq=0,
            inspect_cursors=collections.OrderedDict(),
            hidden_mosaics=_PY_DICT(),
            restored_mosaics=_PY_SET(),
            mosaic_var_undo=_PY_DICT(),
            demosaic_last_showing_sig=None,
            translation_cache=collections.OrderedDict(),
            wrapped_text_filter=None,
            speed_scale=1.0,
            speed_saved=False,
            speed_orig_text_cps=None,
            speed_orig_afm_time=None,
        )

        _TRANSLATION_CACHE_CAP = 16384
        _main_queue = _queue.Queue()
        _cache_lock = threading.Lock()
        _tr_conn_lock = threading.Lock()
        _tr_conn_state = _PY_DICT(conn=None, key=None)
        _no_proxy_opener = _urllib_request.build_opener(_urllib_request.ProxyHandler(_PY_DICT()))

        def _get_config():
            cfg = getattr(_renpy_pkg, "config", None)
            if cfg is None:
                cfg = globals().get("config")
            return cfg

        def _get_store():
            st = getattr(_renpy_pkg, "store", None)
            if st is None:
                st = globals().get("store")
            return st

        def _get_persistent():
            st = _get_store()
            if st is not None:
                p = getattr(st, "persistent", None)
                if p is not None:
                    return p
            game = getattr(_renpy_pkg, "game", None)
            if game is not None:
                p = getattr(game, "persistent", None)
                if p is not None:
                    return p
            p = getattr(_renpy_pkg, "persistent", None)
            if p is not None:
                return p
            return globals().get("persistent")

        def _is_scalar(val):
            return val is None or isinstance(val, (_py_builtins.bool, _py_builtins.float) + _INT_TYPES + _STRING_TYPES)

        def _iter_dict_items(d):
            it = getattr(d, "iteritems", None)
            if callable(it):
                return it()
            return d.items()

        def _is_skippable_value(val):
            if val is None:
                return False
            if isinstance(val, (types.ModuleType, types.FunctionType, types.BuiltinFunctionType, types.MethodType)):
                return True
            if isinstance(val, _CLASS_TYPES):
                return True
            if callable(val):
                return True
            return False

        def _type_name(val):
            if val is None:
                return u"null"
            if isinstance(val, _py_builtins.bool):
                return u"bool"
            if isinstance(val, _INT_TYPES):
                return u"int"
            if isinstance(val, _py_builtins.float):
                return u"float"
            if isinstance(val, _STRING_TYPES):
                return u"str"
            if isinstance(val, _PY_DICT):
                return u"dict"
            if isinstance(val, (_PY_LIST, _PY_TUPLE)):
                return u"list"
            return _to_text(type(val).__name__)

        def _json_safe_value(val):
            if val is None or isinstance(val, _py_builtins.bool):
                return val
            if isinstance(val, _INT_TYPES):
                return _py_builtins.int(val)
            if isinstance(val, _py_builtins.float):
                fv = _py_builtins.float(val)
                if math.isnan(fv) or math.isinf(fv):
                    return _to_text(fv)
                return fv
            if isinstance(val, _STRING_TYPES):
                t = _to_text(val)
                if len(t) > 256:
                    return t[:256] + u"..."
                return t
            if isinstance(val, _PY_DICT):
                return u"[dict(%d)]" % len(val)
            if isinstance(val, (_PY_LIST, _PY_TUPLE)):
                return u"[%s(%d)]" % (_to_text(type(val).__name__), len(val))
            return u"[%s]" % _to_text(type(val).__name__)

        def _values_equal(a, b):
            if isinstance(a, _py_builtins.bool) or isinstance(b, _py_builtins.bool):
                return isinstance(a, _py_builtins.bool) and isinstance(b, _py_builtins.bool) and (a == b)
            if isinstance(a, _INT_TYPES + (_py_builtins.float,)) and isinstance(b, _INT_TYPES + (_py_builtins.float,)):
                try:
                    return abs(_py_builtins.float(a) - _py_builtins.float(b)) <= 1e-6
                except Exception:
                    return False
            if isinstance(a, _STRING_TYPES) and isinstance(b, _STRING_TYPES):
                return _to_text(a) == _to_text(b)
            return a == b

        def _coerce_value(existing, incoming):
            if existing is None or incoming is None:
                return incoming
            if isinstance(existing, _py_builtins.bool):
                if isinstance(incoming, _py_builtins.bool):
                    return incoming
                if isinstance(incoming, _INT_TYPES + (_py_builtins.float,)):
                    return _py_builtins.bool(incoming)
                if isinstance(incoming, _STRING_TYPES):
                    low = _to_text(incoming).strip().lower()
                    if low in (u"true", u"1", u"yes", u"on"):
                        return True
                    if low in (u"false", u"0", u"no", u"off"):
                        return False
                return _py_builtins.bool(incoming)
            if isinstance(existing, _INT_TYPES) and not isinstance(existing, _py_builtins.bool):
                if isinstance(incoming, _py_builtins.bool):
                    return _py_builtins.int(incoming)
                if isinstance(incoming, _INT_TYPES):
                    return _py_builtins.int(incoming)
                if isinstance(incoming, _py_builtins.float):
                    if _py_builtins.float(_py_builtins.int(incoming)) == incoming:
                        return _py_builtins.int(incoming)
                    return incoming
                if isinstance(incoming, _STRING_TYPES):
                    s = _to_text(incoming).strip()
                    try:
                        return _py_builtins.int(s)
                    except ValueError:
                        try:
                            return _py_builtins.float(s)
                        except ValueError:
                            return incoming
            if isinstance(existing, _py_builtins.float):
                if isinstance(incoming, _INT_TYPES + (_py_builtins.float,)) and not isinstance(incoming, _py_builtins.bool):
                    return _py_builtins.float(incoming)
                if isinstance(incoming, _STRING_TYPES):
                    try:
                        return _py_builtins.float(_to_text(incoming).strip())
                    except ValueError:
                        return incoming
            return incoming

        def _parse_path(path_str):
            s = _to_text(path_str).strip()
            if not s:
                return u"store", _PY_LIST()
            segments = _PY_LIST()
            i = 0
            n = len(s)
            while i < n:
                ch = s[i]
                if ch == u".":
                    i += 1
                    continue
                if ch == u"[":
                    i += 1
                    if i < n and s[i] in (u"'", u'"'):
                        quote = s[i]
                        i += 1
                        buf = _PY_LIST()
                        while i < n and s[i] != quote:
                            if s[i] == u"\\" and i + 1 < n:
                                i += 1
                            buf.append(s[i])
                            i += 1
                        if i < n and s[i] == quote:
                            i += 1
                        if i < n and s[i] == u"]":
                            i += 1
                        segments.append(u"".join(buf))
                    else:
                        buf = _PY_LIST()
                        while i < n and s[i] != u"]":
                            buf.append(s[i])
                            i += 1
                        if i < n and s[i] == u"]":
                            i += 1
                        raw = u"".join(buf).strip()
                        try:
                            segments.append(_py_builtins.int(raw))
                        except ValueError:
                            segments.append(raw)
                else:
                    buf = _PY_LIST()
                    while i < n and s[i] not in (u".", u"["):
                        buf.append(s[i])
                        i += 1
                    if buf:
                        segments.append(u"".join(buf))
            if not segments:
                return u"store", _PY_LIST()
            first = segments[0]
            if first in (u"store", u"renpy.store"):
                return u"store", segments[1:]
            if first == u"persistent":
                return u"persistent", segments[1:]
            return u"store", segments

        def _format_path(root_name, segments):
            out = _PY_LIST([root_name])
            for seg in segments:
                if isinstance(seg, _INT_TYPES):
                    out.append(u"[%d]" % seg)
                else:
                    s = _to_text(seg)
                    if re.match(u"^[A-Za-z_][A-Za-z0-9_]*$", s):
                        out.append(u"." + s)
                    else:
                        escaped = s.replace(u"\\", u"\\\\").replace(u"'", u"\\'")
                        out.append(u"['%s']" % escaped)
            return u"".join(out)

        def _read_instance_dict(obj):
            classic_inst_type = getattr(types, "InstanceType", None)
            if classic_inst_type is not None and isinstance(obj, classic_inst_type):
                try:
                    return obj.__dict__
                except Exception:
                    return None
            try:
                return object.__getattribute__(obj, "__dict__")
            except Exception:
                return None

        def _iter_object_data_fields(obj):
            out = _PY_LIST()
            seen = _PY_SET()
            d = _read_instance_dict(obj)
            if isinstance(d, _PY_DICT):
                try:
                    for k, v in _iter_dict_items(d):
                        ks = _to_text(k)
                        seen.add(ks)
                        out.append((ks, v))
                except Exception:
                    pass
            try:
                cls = type(obj)
                mro = getattr(cls, "__mro__", (cls,))
            except Exception:
                cls = None
                mro = ()
            for base in mro:
                try:
                    cdict = getattr(base, "__dict__", None)
                    if cdict is None:
                        continue
                    slots = cdict.get("__slots__")
                except Exception:
                    continue
                if not slots:
                    continue
                if isinstance(slots, _STRING_TYPES):
                    slot_names = (slots,)
                else:
                    try:
                        slot_names = _PY_TUPLE(slots)
                    except Exception:
                        continue
                for sname in slot_names:
                    ks = _to_text(sname)
                    if not ks or ks in seen or ks == u"__dict__" or ks == u"__weakref__":
                        continue
                    try:
                        desc = cdict.get(sname)
                        if desc is None and sys.version_info[0] < 3:
                            desc = cdict.get(_to_utf8_bytes(ks))
                        if desc is None or type(desc).__name__ != "member_descriptor":
                            continue
                        val = desc.__get__(obj, cls)
                        seen.add(ks)
                        out.append((ks, val))
                    except Exception:
                        continue
            return out

        def _get_child(parent, seg, fields_only=False):
            if isinstance(parent, _PY_DICT):
                if seg in parent:
                    return True, parent[seg]
                if isinstance(seg, _STRING_TYPES):
                    s_utf8 = _to_utf8_bytes(seg)
                    if s_utf8 in parent:
                        return True, parent[s_utf8]
                return False, None
            if isinstance(parent, (_PY_LIST, _PY_TUPLE)) and isinstance(seg, _INT_TYPES):
                if -len(parent) <= seg < len(parent):
                    return True, parent[seg]
                return False, None
            if isinstance(seg, _STRING_TYPES):
                attr = _to_text(seg)
                if attr.startswith(u"__") and attr.endswith(u"__"):
                    return False, None
                if fields_only:
                    d = _read_instance_dict(parent)
                    if isinstance(d, _PY_DICT):
                        if attr in d:
                            return True, d[attr]
                        if sys.version_info[0] < 3:
                            attr_b = _to_utf8_bytes(attr)
                            if attr_b in d:
                                return True, d[attr_b]
                    try:
                        cls = type(parent)
                        mro = getattr(cls, "__mro__", (cls,))
                    except Exception:
                        cls = None
                        mro = ()
                    for base in mro:
                        try:
                            cdict = getattr(base, "__dict__", None)
                            if cdict is None:
                                continue
                            desc = cdict.get(attr)
                            if desc is None and sys.version_info[0] < 3:
                                desc = cdict.get(_to_utf8_bytes(attr))
                            if desc is not None:
                                if type(desc).__name__ == "member_descriptor":
                                    return True, desc.__get__(parent, cls)
                                return False, None
                        except Exception:
                            return False, None
                    return False, None
                _missing = _py_builtins.object()
                _val = getattr(parent, attr, _missing)
                if _val is not _missing:
                    return True, _val
                if sys.version_info[0] < 3:
                    attr_b = _to_utf8_bytes(attr)
                    _val_b = getattr(parent, attr_b, _missing)
                    if _val_b is not _missing:
                        return True, _val_b
            return False, None

        def _set_child(parent, seg, value):
            if isinstance(parent, _PY_DICT):
                if seg in parent or not isinstance(seg, _STRING_TYPES):
                    parent[seg] = value
                    return True
                s_utf8 = _to_utf8_bytes(seg)
                if s_utf8 in parent:
                    parent[s_utf8] = value
                    return True
                parent[seg] = value
                return True
            if isinstance(parent, _PY_LIST) and isinstance(seg, _INT_TYPES):
                if -len(parent) <= seg < len(parent):
                    parent[seg] = value
                    return True
                return False
            if isinstance(seg, _STRING_TYPES):
                attr = _to_text(seg)
                if attr.startswith(u"__") and attr.endswith(u"__"):
                    return False
                if sys.version_info[0] < 3:
                    try:
                        setattr(parent, _py_builtins.str(attr), value)
                        return True
                    except UnicodeEncodeError:
                        pass
                setattr(parent, attr, value)
                return True
            return False

        def _resolve_root(root_name):
            if root_name == u"persistent":
                return _get_persistent()
            return _get_store()

        def _resolve_parsed_path(root_name, segments, fields_only=False):
            cur = _resolve_root(root_name)
            if cur is None:
                return False, None, None, None
            if not segments:
                return True, None, None, cur
            parent = cur
            for seg in segments[:-1]:
                ok, nxt = _get_child(parent, seg, fields_only=fields_only)
                if not ok:
                    return False, None, None, None
                parent = nxt
            last = segments[-1]
            ok, val = _get_child(parent, last, fields_only=fields_only)
            return ok, parent, last, val

        def _resolve_path(path_str, fields_only=False):
            root_name, segments = _parse_path(path_str)
            canonical = _format_path(root_name, segments)
            ok, parent, last, val = _resolve_parsed_path(root_name, segments, fields_only=fields_only)
            return ok, parent, last, val, canonical

        def _set_freeze_entry(canonical, target, root_name=None, segments=None):
            if root_name is None or segments is None:
                root_name, segments = _parse_path(canonical)
            _state["freezes"][canonical] = _PY_DICT(
                target=target,
                root=root_name,
                segments=_PY_TUPLE(segments),
            )

