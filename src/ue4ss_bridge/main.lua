-- Copyright 2026 anonGameTools contributors
-- SPDX-License-Identifier: Apache-2.0
-- Cooperative in-place UMG text translation mod for UE4SS v2.5 - v3.0+.
-- Strictly in-place: modifies existing TextBlock / RichTextBlock text and
-- EditableTextBox HintText directly; creates ZERO external windows, HUDs, or overlays.
-- Zero LuaSocket dependency: communicates with host anonGameTools via atomic file-queue IPC
-- strictly on the LoopAsync background thread (ZERO file/network I/O on the UE game thread).

local MAX_CACHE_ENTRIES = 65536
local MAX_BATCH_SIZE = 32
local MAX_PENDING_QUEUE = 512
local MAX_INFLIGHT_TICKS = 120 -- ~30s safety timeout if host drops a response

local state = {
    ipcDir = os.getenv("ANONGAMETOOLS_UE4SS_IPC_DIR") or "",
    enabled = (os.getenv("ANONGAMETOOLS_ENABLED") ~= "0"),
    pollIntervalMs = 250,
    dictPath = os.getenv("ANONGAMETOOLS_DICT_PATH") or "",
    configPath = "",
    cache = {},
    cacheNodes = {},
    cacheHead = nil,
    cacheTail = nil,
    cacheCount = 0,
    appliedSet = {},
    appliedCounts = {},
    pendingQueue = {},
    pendingHead = 1,
    pendingTail = 0,
    pendingSet = {},
    lastConfigRaw = nil,
    inFlightSeq = nil,
    inFlightTexts = nil,
    inFlightSet = {},
    inFlightTicks = 0,
    nextSeq = 0,
    dictLoadedPath = "",
    tickCount = 0,
    gamePassScheduled = false,
    running = false,
}

-- Resolve <Mods>/AnonGameToolsTranslate/config.json relative to Scripts/main.lua
local function resolveConfigPath()
    local ok, info = pcall(function() return debug.getinfo(1, "S") end)
    if not ok or type(info) ~= "table" or type(info.source) ~= "string" then
        return ""
    end
    local src = info.source
    if src:sub(1, 1) == "@" then
        src = src:sub(2)
    end
    src = src:gsub("\\", "/")
    local scriptsDir = src:match("^(.*)/[^/]+$")
    if not scriptsDir then return "" end
    local modDir = scriptsDir:match("^(.*)/[^/]+$")
    if not modDir then return "" end
    return modDir .. "/config.json"
end

-- Minimal clean-room UTF-8 helper for \uXXXX escapes
local function codepointToUtf8(cp)
    if cp <= 0x7F then
        return string.char(cp)
    elseif cp <= 0x7FF then
        return string.char(
            0xC0 + math.floor(cp / 0x40),
            0x80 + (cp % 0x40)
        )
    elseif cp <= 0xFFFF then
        return string.char(
            0xE0 + math.floor(cp / 0x1000),
            0x80 + (math.floor(cp / 0x40) % 0x40),
            0x80 + (cp % 0x40)
        )
    elseif cp <= 0x10FFFF then
        return string.char(
            0xF0 + math.floor(cp / 0x40000),
            0x80 + (math.floor(cp / 0x1000) % 0x40),
            0x80 + (math.floor(cp / 0x40) % 0x40),
            0x80 + (cp % 0x40)
        )
    end
    return ""
end

local function jsonEscapeString(s)
    local out = s:gsub("\\", "\\\\")
                 :gsub("\"", "\\\"")
                 :gsub("\b", "\\b")
                 :gsub("\f", "\\f")
                 :gsub("\n", "\\n")
                 :gsub("\r", "\\r")
                 :gsub("\t", "\\t")
    out = out:gsub("[%z\1-\31]", function(c)
        return string.format("\\u%04x", string.byte(c))
    end)
    return "\"" .. out .. "\""
end

-- Minimal clean-room recursive-descent JSON decoder
local function decodeJson(str)
    if type(str) ~= "string" or #str == 0 then return nil end
    local pos = 1
    local len = #str

    local function skipWs()
        while pos <= len do
            local b = str:byte(pos)
            if b == 32 or b == 9 or b == 10 or b == 13 then
                pos = pos + 1
            else
                break
            end
        end
    end

    local parseValue

    local function parseString()
        if str:byte(pos) ~= 34 then return nil end
        pos = pos + 1
        local buf = {}
        while pos <= len do
            local c = str:sub(pos, pos)
            if c == "\"" then
                pos = pos + 1
                return table.concat(buf)
            elseif c == "\\" then
                pos = pos + 1
                local esc = str:sub(pos, pos)
                pos = pos + 1
                if esc == "\"" or esc == "\\" or esc == "/" then
                    buf[#buf + 1] = esc
                elseif esc == "b" then buf[#buf + 1] = "\b"
                elseif esc == "f" then buf[#buf + 1] = "\f"
                elseif esc == "n" then buf[#buf + 1] = "\n"
                elseif esc == "r" then buf[#buf + 1] = "\r"
                elseif esc == "t" then buf[#buf + 1] = "\t"
                elseif esc == "u" then
                    local hex = str:sub(pos, pos + 3)
                    local cp = tonumber(hex, 16)
                    if cp then
                        pos = pos + 4
                        if cp >= 0xD800 and cp <= 0xDBFF and str:sub(pos, pos + 1) == "\\u" then
                            local low = tonumber(str:sub(pos + 2, pos + 5), 16)
                            if low and low >= 0xDC00 and low <= 0xDFFF then
                                pos = pos + 6
                                cp = 0x10000 + ((cp - 0xD800) * 0x400) + (low - 0xDC00)
                            end
                        end
                        buf[#buf + 1] = codepointToUtf8(cp)
                    end
                end
            else
                local nextSpecial = str:find("[\"\\]", pos)
                if not nextSpecial then return nil end
                buf[#buf + 1] = str:sub(pos, nextSpecial - 1)
                pos = nextSpecial
            end
        end
        return nil
    end

    local function parseArray()
        pos = pos + 1
        local arr = {}
        skipWs()
        if str:byte(pos) == 93 then pos = pos + 1; return arr end
        while pos <= len do
            local v = parseValue()
            arr[#arr + 1] = v
            skipWs()
            local b = str:byte(pos)
            if b == 44 then
                pos = pos + 1
            elseif b == 93 then
                pos = pos + 1
                return arr
            else
                return nil
            end
        end
        return nil
    end

    local function parseObject()
        pos = pos + 1
        local obj = {}
        skipWs()
        if str:byte(pos) == 125 then pos = pos + 1; return obj end
        while pos <= len do
            skipWs()
            local k = parseString()
            if k == nil then return nil end
            skipWs()
            if str:byte(pos) ~= 58 then return nil end
            pos = pos + 1
            local v = parseValue()
            obj[k] = v
            skipWs()
            local b = str:byte(pos)
            if b == 44 then
                pos = pos + 1
            elseif b == 125 then
                pos = pos + 1
                return obj
            else
                return nil
            end
        end
        return nil
    end

    parseValue = function()
        skipWs()
        if pos > len then return nil end
        local b = str:byte(pos)
        if b == 34 then return parseString()
        elseif b == 123 then return parseObject()
        elseif b == 91 then return parseArray()
        elseif str:sub(pos, pos + 3) == "true" then pos = pos + 4; return true
        elseif str:sub(pos, pos + 4) == "false" then pos = pos + 5; return false
        elseif str:sub(pos, pos + 3) == "null" then pos = pos + 4; return nil
        else
            local numStr = str:match("^%-?%d+%.?%d*[eE]?[%+%-]?%d*", pos)
            if numStr and #numStr > 0 then
                pos = pos + #numStr
                return tonumber(numStr)
            end
        end
        return nil
    end

    -- Skip optional UTF-8 BOM
    if str:sub(1, 3) == "\239\187\191" then pos = 4 end
    return parseValue()
end

local function readFileText(path)
    if type(path) ~= "string" or #path == 0 then return nil end
    local f = io.open(path, "rb")
    if not f then return nil end
    local data = f:read("*a")
    f:close()
    return data
end

local function writeFileAtomic(finalPath, content)
    local tmpPath = finalPath .. ".tmp"
    local f = io.open(tmpPath, "wb")
    if not f then return false end
    local ok = f:write(content)
    f:close()
    if not ok then
        pcall(os.remove, tmpPath)
        return false
    end
    pcall(os.remove, finalPath)
    local renamed = os.rename(tmpPath, finalPath)
    if not renamed then
        pcall(os.remove, tmpPath)
        return false
    end
    return true
end

local function touchCacheNode(node)
    if not node or node == state.cacheTail then return end
    if node.prev then node.prev.next = node.next else state.cacheHead = node.next end
    if node.next then node.next.prev = node.prev else state.cacheTail = node.prev end
    node.prev = state.cacheTail
    node.next = nil
    if state.cacheTail then state.cacheTail.next = node else state.cacheHead = node end
    state.cacheTail = node
end

local function decAppliedCount(tr)
    if not tr then return end
    local cnt = (state.appliedCounts[tr] or 1) - 1
    if cnt <= 0 then
        state.appliedCounts[tr] = nil
        state.appliedSet[tr] = nil
    else
        state.appliedCounts[tr] = cnt
    end
end

local function incAppliedCount(tr)
    state.appliedCounts[tr] = (state.appliedCounts[tr] or 0) + 1
    state.appliedSet[tr] = true
end

local function getCache(orig)
    local val = state.cache[orig]
    if val ~= nil then
        touchCacheNode(state.cacheNodes[orig])
    end
    return val
end

local function putCache(orig, translated)
    if type(orig) ~= "string" or type(translated) ~= "string" or #orig == 0 or #translated == 0 then
        return
    end
    local existing = state.cacheNodes[orig]
    if existing then
        if existing.val ~= translated then
            decAppliedCount(existing.val)
            incAppliedCount(translated)
            existing.val = translated
            state.cache[orig] = translated
        end
        touchCacheNode(existing)
        return
    end
    while state.cacheCount >= MAX_CACHE_ENTRIES and state.cacheHead do
        local oldest = state.cacheHead
        state.cacheHead = oldest.next
        if state.cacheHead then state.cacheHead.prev = nil else state.cacheTail = nil end
        oldest.prev = nil
        oldest.next = nil
        state.cacheNodes[oldest.key] = nil
        state.cache[oldest.key] = nil
        decAppliedCount(oldest.val)
        state.cacheCount = state.cacheCount - 1
    end
    local node = { key = orig, val = translated, prev = state.cacheTail, next = nil }
    if state.cacheTail then state.cacheTail.next = node else state.cacheHead = node end
    state.cacheTail = node
    state.cacheNodes[orig] = node
    state.cache[orig] = translated
    state.cacheCount = state.cacheCount + 1
    incAppliedCount(translated)
end

local function loadOptionalMToolDict(path)
    if type(path) ~= "string" or #path == 0 or path == state.dictLoadedPath then
        return
    end
    local raw = readFileText(path)
    if not raw then return end
    local parsed = decodeJson(raw)
    if type(parsed) == "table" then
        for k, v in pairs(parsed) do
            if type(k) == "string" and type(v) == "string" and #k > 0 and #v > 0 then
                putCache(k, v)
            end
        end
        state.dictLoadedPath = path
    end
end

local function decodeHexBytes(hex)
    if type(hex) ~= "string" or #hex == 0 or (#hex % 2) ~= 0 then return nil end
    return (hex:gsub("(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end))
end

-- Background-thread only: reload config.json from disk (skip JSON decode when raw content unchanged)
local function reloadConfigBg()
    if #state.configPath == 0 then
        state.configPath = resolveConfigPath()
    end
    local raw = readFileText(state.configPath)
    if not raw or raw == state.lastConfigRaw then return end
    local cfg = decodeJson(raw)
    if type(cfg) ~= "table" then return end
    state.lastConfigRaw = raw
    if type(cfg.ipcDirAcpHex) == "string" and #cfg.ipcDirAcpHex > 0 then
        local acp = decodeHexBytes(cfg.ipcDirAcpHex)
        if acp and #acp > 0 then
            state.ipcDir = acp:gsub("/+$", "")
        end
    elseif type(cfg.ipcDir) == "string" and #cfg.ipcDir > 0 then
        state.ipcDir = cfg.ipcDir:gsub("\\", "/"):gsub("/+$", "")
    end
    if type(cfg.enabled) == "boolean" then state.enabled = cfg.enabled end
    if type(cfg.pollIntervalMs) == "number" and cfg.pollIntervalMs >= 50 then
        state.pollIntervalMs = math.floor(cfg.pollIntervalMs)
    end
    if type(cfg.dictPath) == "string" and #cfg.dictPath > 0 then
        state.dictPath = cfg.dictPath
        loadOptionalMToolDict(state.dictPath)
    end
end

local function clearInFlight()
    state.inFlightSeq = nil
    state.inFlightTexts = nil
    state.inFlightSet = {}
    state.inFlightTicks = 0
end

-- Background-thread only: poll IPC response file & submit next pending batch via atomic file queue
local function pumpFileQueueBg()
    if #state.ipcDir == 0 then return end

    -- 1. Check in-flight response res_<seq>.json
    if state.inFlightSeq ~= nil then
        local resPath = string.format("%s/res_%d.json", state.ipcDir, state.inFlightSeq)
        local raw = readFileText(resPath)
        if raw then
            pcall(os.remove, resPath)
            local parsed = decodeJson(raw)
            if type(parsed) == "table" then
                local list = parsed.translations
                if type(list) ~= "table" then list = parsed end
                if type(list) == "table" and type(state.inFlightTexts) == "table" then
                    for i = 1, #state.inFlightTexts do
                        local tr = list[i]
                        if type(tr) == "string" and #tr > 0 then
                            putCache(state.inFlightTexts[i], tr)
                        end
                    end
                end
            end
            clearInFlight()
        else
            state.inFlightTicks = state.inFlightTicks + 1
            if state.inFlightTicks >= MAX_INFLIGHT_TICKS then
                clearInFlight()
            end
        end
    end

    -- 2. Dispatch next queued batch as atomic req_<seq>.json.tmp -> req_<seq>.json (O(1) head/tail queue)
    local qLen = state.pendingTail >= state.pendingHead and (state.pendingTail - state.pendingHead + 1) or 0
    if state.enabled and state.inFlightSeq == nil and qLen > 0 then
        local batch = {}
        local count = math.min(qLen, MAX_BATCH_SIZE)
        for i = 1, count do
            local idx = state.pendingHead
            local s = state.pendingQueue[idx]
            state.pendingQueue[idx] = nil
            state.pendingHead = idx + 1
            if s then
                state.pendingSet[s] = nil
                if state.cache[s] == nil and not state.appliedSet[s] then
                    batch[#batch + 1] = s
                end
            end
        end
        if state.pendingHead > state.pendingTail then
            state.pendingQueue = {}
            state.pendingHead = 1
            state.pendingTail = 0
        end

        if #batch > 0 then
            state.nextSeq = state.nextSeq + 1
            local seq = state.nextSeq
            local items = {}
            for i = 1, #batch do
                items[i] = jsonEscapeString(batch[i])
            end
            local payload = string.format("{\"seq\":%d,\"texts\":[%s]}", seq, table.concat(items, ","))
            local reqPath = string.format("%s/req_%d.json", state.ipcDir, seq)
            if writeFileAtomic(reqPath, payload) then
                state.inFlightSeq = seq
                state.inFlightTexts = batch
                state.inFlightSet = {}
                for i = 1, #batch do
                    state.inFlightSet[batch[i]] = true
                end
                state.inFlightTicks = 0
            end
        end
    end
end

local function isTranslatableText(s)
    if type(s) ~= "string" or #s < 2 then return false end
    if state.appliedSet[s] then return false end
    if s:match("^[%s%d%p]+$") then return false end
    return true
end

local function enqueueMissing(s)
    local qLen = state.pendingTail >= state.pendingHead and (state.pendingTail - state.pendingHead + 1) or 0
    if state.pendingSet[s] or state.inFlightSet[s] or qLen >= MAX_PENDING_QUEUE then
        return
    end
    state.pendingSet[s] = true
    local tail = state.pendingTail + 1
    state.pendingTail = tail
    state.pendingQueue[tail] = s
end

-- Game-thread only helpers: ZERO file/network I/O!
local function extractWidgetText(widget)
    local ok, txt = pcall(function()
        if not widget or not widget:IsValid() then return nil end
        if widget.GetText then
            local ft = widget:GetText()
            if ft and ft.ToString then
                return ft:ToString()
            elseif type(ft) == "string" then
                return ft
            end
        end
        return nil
    end)
    if ok and type(txt) == "string" then return txt end
    return nil
end

local function applyWidgetText(widget, newText)
    pcall(function()
        if not widget or not widget:IsValid() or not widget.SetText then return end
        if type(FText) == "function" then
            widget:SetText(FText(newText))
        else
            widget:SetText(newText)
        end
    end)
end

-- EditableTextBox: strictly read HintText and write SetHintText (NEVER touch player-entered Text!)
local function extractEditableHintText(widget)
    local ok, txt = pcall(function()
        if not widget or not widget:IsValid() then return nil end
        local ft = widget.HintText
        if ft and ft.ToString then
            return ft:ToString()
        elseif type(ft) == "string" then
            return ft
        end
        return nil
    end)
    if ok and type(txt) == "string" then return txt end
    return nil
end

local function applyEditableHintText(widget, newText)
    pcall(function()
        if not widget or not widget:IsValid() or not widget.SetHintText then return end
        if type(FText) == "function" then
            widget:SetHintText(FText(newText))
        else
            widget:SetHintText(newText)
        end
    end)
end

local function scanTextWidgetClass(className)
    if type(FindAllOf) ~= "function" then return end
    local ok, instances = pcall(FindAllOf, className)
    if not ok or type(instances) ~= "table" then return end

    for i = 1, #instances do
        local w = instances[i]
        if w then
            local current = extractWidgetText(w)
            if current and isTranslatableText(current) then
                local cached = getCache(current)
                if cached then
                    if cached ~= current then
                        applyWidgetText(w, cached)
                    end
                else
                    enqueueMissing(current)
                end
            end
        end
    end
end

local function scanEditableTextBoxHints()
    if type(FindAllOf) ~= "function" then return end
    local ok, instances = pcall(FindAllOf, "EditableTextBox")
    if not ok or type(instances) ~= "table" then return end

    for i = 1, #instances do
        local w = instances[i]
        if w then
            local hint = extractEditableHintText(w)
            if hint and isTranslatableText(hint) then
                local cached = getCache(hint)
                if cached then
                    if cached ~= hint then
                        applyEditableHintText(w, cached)
                    end
                else
                    enqueueMissing(hint)
                end
            end
        end
    end
end

-- Runs STRICTLY inside ExecuteInGameThread: cache lookup, in-place SetText/SetHintText, queue enqueue only.
local function gameThreadScanAndApply()
    state.gamePassScheduled = false
    if not state.enabled then return end
    scanTextWidgetClass("TextBlock")
    scanTextWidgetClass("RichTextBlock")
    scanEditableTextBoxHints()
end

-- Runs on LoopAsync background thread: handles config reload and file-queue IPC cleanly off the game thread.
local function backgroundTick()
    state.tickCount = state.tickCount + 1
    if state.tickCount == 1 or (state.tickCount % 2) == 0 then
        reloadConfigBg()
    end
    pumpFileQueueBg()

    if state.enabled and not state.gamePassScheduled then
        state.gamePassScheduled = true
        if type(ExecuteInGameThread) == "function" then
            local ok = pcall(ExecuteInGameThread, gameThreadScanAndApply)
            if not ok then state.gamePassScheduled = false end
        else
            pcall(gameThreadScanAndApply)
        end
    end
end

local function installHooks()
    if type(RegisterHook) ~= "function" then return end
    local hookTargets = {
        "/Script/UMG.TextBlock:SetText",
        "/Script/UMG.RichTextBlock:SetText",
    }
    for i = 1, #hookTargets do
        pcall(function()
            RegisterHook(hookTargets[i], function(selfCtx, inTextParam)
                if not state.enabled then return end
                local ok, raw = pcall(function()
                    local v = inTextParam:get()
                    if v and v.ToString then return v:ToString() end
                    return nil
                end)
                if ok and type(raw) == "string" and isTranslatableText(raw) then
                    local cached = getCache(raw)
                    if cached and cached ~= raw then
                        pcall(function()
                            if type(FText) == "function" then
                                inTextParam:set(FText(cached))
                            end
                        end)
                    else
                        enqueueMissing(raw)
                    end
                end
            end)
        end)
    end
end

-- Bootstrap safely under UE4SS
pcall(function()
    reloadConfigBg()
    installHooks()
    if type(LoopAsync) == "function" and not state.running then
        state.running = true
        LoopAsync(state.pollIntervalMs, function()
            pcall(backgroundTick)
            return false -- keep looping
        end)
    end
end)
