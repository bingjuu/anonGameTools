# -*- coding: utf-8 -*-
# Copyright 2026 anonGameTools contributors
# SPDX-License-Identifier: Apache-2.0
# Lightweight loopback bridge for Ren'Py 7 (Python 2.7) and Ren'Py 8 (Python 3.x).
# Deployed temporarily on launch and removed automatically on game exit.

init -999 python:
    def _anongametools_bridge_boot():
        import json
        import math
        import os
        import re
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
            from urllib.parse import parse_qs as _parse_qs
        except ImportError:
            from urlparse import parse_qs as _parse_qs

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

        _STAT_SYNONYMS = [
            [u"gold", u"money", u"coin", u"coins", u"yen", u"cash", u"currency", u"okane", u"kane", u"所持金", u"金钱", u"金币", u"钱", u"資金", u"お金"],
            [u"hp", u"health", u"life", u"vitality", u"tairyoku", u"体力", u"生命", u"血量", u"生命值"],
            [u"mp", u"mana", u"sp", u"magic", u"maryoku", u"魔力", u"蓝量", u"魔法值"],
            [u"exp", u"xp", u"experience", u"keiken", u"经验", u"经验值", u"経験", u"経験値"],
            [u"level", u"lv", u"lvl", u"rank", u"等级", u"レベル"],
            [u"atk", u"attack", u"str", u"strength", u"power", u"攻击", u"攻击力", u"攻撃"],
            [u"def", u"defense", u"vit", u"armor", u"防御", u"防御力", u"守備"],
            [u"agi", u"agility", u"speed", u"dex", u"敏捷", u"速度"],
            [u"stamina", u"energy", u"fatigue", u"tiredness", u"精力", u"耐力", u"疲劳"],
            [u"stress", u"trauma", u"pain", u"arousal", u"purity", u"lewd", u"corrupt", u"corruption", u"压力", u"创伤", u"纯洁", u"淫乱", u"堕落"],
            [u"affection", u"love", u"trust", u"favor", u"likability", u"intimacy", u"koukando", u"好感", u"好感度", u"亲密", u"亲密度", u"恋愛"],
            [u"day", u"days", u"time", u"hour", u"turn", u"turns", u"date", u"天数", u"日期", u"时间", u"回合"],
            [u"score", u"point", u"points", u"pts", u"分数", u"积分", u"点数"],
        ]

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

        _MOSAIC_STRONG_RE = re.compile(u"mosaic|mozaic|censor|uncensor|decensor|demosaic|モザイク|無修正|无修正|馬賽克|马赛克|去码|去马|无码", re.IGNORECASE)
        _UI_BLUR_NOISE_RE = re.compile(u"dialogue_blur|dialog_blur|bg_blur|background_blur|ui_blur|menu_blur|screen_blur|fade_blur|motion_blur|背景ぼかし|shop背景", re.IGNORECASE)
        _MOSAIC_RE = re.compile(u"mosaic|mozaic|censor(?:ed)?_blur|censor|uncensor|decensor|demosaic|pixelat|blurfilter|モザイク|無修正|无修正|局部修正|局部ぼかし|ぼかし|馬賽克|马赛克|去码|去马|无码|反和谐|圣光|聖光|黒海苔|白消し", re.IGNORECASE)
        _UNCENSOR_POSITIVE_RE = re.compile(
            u"uncensor|decensor|demosaic|no[\\s_\\-]?mosaic|no[\\s_\\-]?censor|"
            u"(?:mosaic|mozaic|censor)[\\s_\\-]?(?:off|disabled?|cut|remove)|"
            u"(?:disable|remove|cut)[\\s_\\-]?(?:mosaic|mozaic|censor)|"
            u"(?:^|[\\s_\\-])(?:cut|remove|disable)(?:$|[\\s_\\-])|"
            u"無修正|无修正|无码|去码|去马|反和谐|緩和|缓解|薄く|無し|カット|"
            u"(?:モザイク|马赛克|馬賽克)[\\s_\\-]?(?:off|なし|無し|無|消|切|オフ|解除|除去|無効|カット|緩和|缓解|薄く|cut|remove|disable)",
            re.IGNORECASE,
        )
        _MOSAIC_HIGH_CONF_RE = _MOSAIC_STRONG_RE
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
            hidden_mosaics=_PY_DICT(),
            restored_mosaics=_PY_SET(),
            mosaic_var_undo=_PY_DICT(),
            translation_cache=_PY_DICT(),
            wrapped_text_filter=None,
            speed_scale=1.0,
            speed_saved=False,
            speed_orig_text_cps=None,
            speed_orig_afm_time=None,
        )

        _main_queue = _queue.Queue()
        _cache_lock = threading.Lock()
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

        def _get_child(parent, seg):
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
                if hasattr(parent, attr):
                    return True, getattr(parent, attr)
                if sys.version_info[0] < 3:
                    attr_b = _to_utf8_bytes(attr)
                    if hasattr(parent, attr_b):
                        return True, getattr(parent, attr_b)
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

        def _resolve_path(path_str):
            root_name, segments = _parse_path(path_str)
            cur = _resolve_root(root_name)
            if cur is None:
                return False, None, None, None, _format_path(root_name, segments)
            if not segments:
                return True, None, None, cur, root_name
            parent = cur
            for seg in segments[:-1]:
                ok, nxt = _get_child(parent, seg)
                if not ok:
                    return False, None, None, None, _format_path(root_name, segments)
                parent = nxt
            last = segments[-1]
            ok, val = _get_child(parent, last)
            return ok, parent, last, val, _format_path(root_name, segments)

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
                    _state["freezes"][canonical] = target
                else:
                    _state["freezes"].pop(canonical, None)
            elif canonical in _state["freezes"]:
                _state["freezes"][canonical] = target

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
            raw_scale = body.get(u"scale")
            if raw_scale is None:
                raw_scale = body.get(u"multiplier")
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
                (u"scale", _state["speed_scale"]),
                (u"textCps", _json_safe_value(getattr(prefs, "text_cps", None)) if prefs is not None else None),
                (u"afmTime", _json_safe_value(getattr(prefs, "afm_time", None)) if prefs is not None else None),
            ])

        def _translate_single_text(raw_text):
            if not _state["translation_enabled"] or not _state["translation_url"]:
                return raw_text
            if not raw_text or not isinstance(raw_text, _STRING_TYPES):
                return raw_text
            text = _to_text(raw_text)
            if not text.strip():
                return raw_text

            with _cache_lock:
                cached = _state["translation_cache"].get(text)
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
            url = _to_utf8_bytes(_state["translation_url"]) if sys.version_info[0] < 3 else _state["translation_url"]
            try:
                req = _urllib_request.Request(url, data=payload)
                req.add_header("Content-Type", "application/json; charset=utf-8")
                if _state["translation_session"]:
                    req.headers["X-UnityTools-Translation-Session"] = _to_utf8_bytes(_state["translation_session"]) if sys.version_info[0] < 3 else _state["translation_session"]
                if _state["translation_token"]:
                    req.headers["X-UnityTools-Translation-Token"] = _to_utf8_bytes(_state["translation_token"]) if sys.version_info[0] < 3 else _state["translation_token"]
                resp = _no_proxy_opener.open(req, timeout=3.0)
                try:
                    status = getattr(resp, "status", None)
                    if status is None and hasattr(resp, "getcode"):
                        status = resp.getcode()
                    if status != 200:
                        return raw_text
                    raw_resp = resp.read()
                finally:
                    resp.close()
                parsed = json.loads(_to_text(raw_resp))
                translations = parsed.get(u"translations") if isinstance(parsed, _PY_DICT) else None
                if not isinstance(translations, _PY_LIST) or not translations:
                    return raw_text
                translated = _to_text(translations[0])
                for idx, orig_tok in enumerate(tokens):
                    translated = translated.replace(u"__AGT_TAG_%d__" % idx, orig_tok)
                with _cache_lock:
                    if len(_state["translation_cache"]) >= 4096:
                        _state["translation_cache"].clear()
                    _state["translation_cache"][text] = translated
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

            # 2. Enforce frozen values
            if _state["freezes"]:
                changed = False
                for canonical, target in _PY_LIST(_state["freezes"].items()):
                    try:
                        ok, parent, seg, cur_val, _c = _resolve_path(canonical)
                        if ok and not _values_equal(cur_val, target):
                            if _set_child(parent, seg, target):
                                changed = True
                    except Exception:
                        pass
                if changed:
                    _safe_restart_interaction()

            # 3. Optional auto-demosaic for newly shown mosaic tags
            if _state["demosaic_enabled"]:
                auto_hid = False
                for ly, tg, attrs in _iter_showing_images():
                    key = u"%s:%s" % (ly, tg)
                    if key in _state["restored_mosaics"] or key in _state["hidden_mosaics"]:
                        continue
                    if _is_mosaic_image(tg, attrs):
                        if _hide_image_tag(ly, tg):
                            _state["hidden_mosaics"][key] = _PY_DICT(layer=ly, tag=tg, attrs=attrs)
                            auto_hid = True
                if auto_hid:
                    _safe_restart_interaction()

            # 4. Keep translation filter chained even if game scripts set say_menu_text_filter later
            if _state["translation_enabled"] and _state["translation_url"]:
                _ensure_text_filter_installed()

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
                (u"ok", True),
                (u"state", u"executed"),
                (u"sessionId", _state["session_id"]),
                (u"pid", os.getpid()),
                (u"runtime", u"renpy"),
                (u"result", result),
            ])

        def _envelope_err(message):
            return _PY_DICT([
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

        class _BridgeHandler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, fmt, *args):
                return

            def _send_json(self, status_code, payload_obj):
                raw = _to_utf8_bytes(json.dumps(payload_obj, ensure_ascii=False))
                self.send_response(status_code)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", _py_builtins.str(len(raw)))
                self.send_header("Connection", "close")
                self.end_headers()
                self.wfile.write(raw)

            def _check_auth(self):
                req_tok = _to_text(self.headers.get("X-UnityTools-Token", ""))
                if req_tok != _state["token"]:
                    self._send_json(401, _envelope_err(u"unauthorized"))
                    return False
                req_sess = _to_text(self.headers.get("X-UnityTools-Session", ""))
                if req_sess and _state["session_id"] and req_sess != _state["session_id"]:
                    self._send_json(401, _envelope_err(u"session-mismatch"))
                    return False
                return True

            def _read_json_body(self):
                length_str = self.headers.get("Content-Length", "0")
                try:
                    length = _py_builtins.int(length_str)
                except ValueError:
                    length = 0
                if length <= 0:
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
