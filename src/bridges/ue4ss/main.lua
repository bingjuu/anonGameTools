-- Copyright 2026 anonGameTools contributors
-- SPDX-License-Identifier: Apache-2.0
-- Cooperative in-place UMG text translation mod for UE4SS v2.5 - v3.0+.
-- Strictly in-place: modifies existing TextBlock / RichTextBlock text and
-- EditableTextBox HintText directly; creates ZERO external windows, HUDs, or overlays.
-- Zero LuaSocket dependency: communicates with host anonGameTools via atomic file-queue IPC
-- strictly on the LoopAsync background thread (ZERO file/network I/O on the UE game thread),
-- while ALL cache/queue/cooldown mutations belong exclusively to the UE game thread.

local MAX_CACHE_ENTRIES = 65536
local MAX_COOLDOWN_ENTRIES = 2048
local MAX_BATCH_SIZE = 32
local MAX_PENDING_QUEUE = 512
local MAX_INFLIGHT_TICKS = 120 -- ~30s safety timeout if host drops a response
local MAX_SCAN_BUDGET_SEC = 0.002
local SCAN_CLASSES = { "TextBlock", "RichTextBlock", "EditableTextBox" }

-- Game-Thread exclusive state (mutated ONLY inside ExecuteInGameThread / RegisterHook).
local state = {
    enabled = (os.getenv("ANONGAMETOOLS_ENABLED") ~= "0"),
    pollIntervalMs = 250,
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
    nextSeq = 0,
    cooldowns = {},
    cooldownHead = nil,
    cooldownTail = nil,
    cooldownCount = 0,
    scanClassIdx = 1,
    scanInstCursor = 1,
    scanInstances = nil,
}

-- Background I/O state & handoff mailboxes (disk/JSON I/O runs strictly on LoopAsync thread).
local ioState = {
    ipcDir = os.getenv("ANONGAMETOOLS_UE4SS_IPC_DIR") or "",
    enabled = (os.getenv("ANONGAMETOOLS_ENABLED") ~= "0"),
    pollIntervalMs = 250,
    dictPath = os.getenv("ANONGAMETOOLS_DICT_PATH") or "",
    dictLoadedPath = "",
    configPath = "",
    lastConfigRaw = nil,
    latestConfig = nil,
    pendingDict = nil,
    inboxResponses = {},
    pendingOutbox = nil,
    awaitingSeq = nil,
    awaitingTexts = nil,
    awaitingTicks = 0,
    tickCount = 0,
    gamePassScheduled = false,
    running = false,
}

local function nowMs()
    return math.floor(os.clock() * 1000)
end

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
    local renamed = os.rename(tmpPath, finalPath)
    if not renamed then
        pcall(os.remove, finalPath)
        renamed = os.rename(tmpPath, finalPath)
    end
    if not renamed then
        pcall(os.remove, tmpPath)
        return false
    end
    return true
end

local function decodeHexBytes(hex)
    if type(hex) ~= "string" or #hex == 0 or (#hex % 2) ~= 0 then return nil end
    return (hex:gsub("(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end))
end

-- Game-Thread only cache & cooldown LRU helpers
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

local function touchCooldownNode(node)
    if not node or node == state.cooldownTail then return end
    if node.prev then node.prev.next = node.next else state.cooldownHead = node.next end
    if node.next then node.next.prev = node.prev else state.cooldownTail = node.prev end
    node.prev = state.cooldownTail
    node.next = nil
    if state.cooldownTail then state.cooldownTail.next = node else state.cooldownHead = node end
    state.cooldownTail = node
end

local function removeCooldown(orig)
    local node = state.cooldowns[orig]
    if not node then return end
    if node.prev then node.prev.next = node.next else state.cooldownHead = node.next end
    if node.next then node.next.prev = node.prev else state.cooldownTail = node.prev end
    node.prev = nil
    node.next = nil
    state.cooldowns[orig] = nil
    state.cooldownCount = state.cooldownCount - 1
end

local function clearCooldowns()
    state.cooldowns = {}
    state.cooldownHead = nil
    state.cooldownTail = nil
    state.cooldownCount = 0
end

local function isInCooldown(orig)
    local node = state.cooldowns[orig]
    if not node then return false end
    return nowMs() < node.nextRetryAt
end

-- Bounded exponential backoff cooldown (2s -> 4s -> 8s -> 16s -> 32s -> 60s + jitter; never permanent blacklist)
local function recordFailureCooldown(orig)
    if type(orig) ~= "string" or #orig == 0 then return end
    local prev = state.cooldowns[orig]
    local failCount = math.min((prev and prev.failCount or 0) + 1, 6)
    local delayMs = math.min(60000, 2000 * (2 ^ (failCount - 1)))
    local jitterMs = math.random(0, math.floor(delayMs * 0.25))
    local nextRetryAt = nowMs() + delayMs + jitterMs
    if prev then
        prev.failCount = failCount
        prev.nextRetryAt = nextRetryAt
        touchCooldownNode(prev)
        return
    end
    while state.cooldownCount >= MAX_COOLDOWN_ENTRIES and state.cooldownHead do
        local oldest = state.cooldownHead
        state.cooldownHead = oldest.next
        if state.cooldownHead then state.cooldownHead.prev = nil else state.cooldownTail = nil end
        oldest.prev = nil
        oldest.next = nil
        state.cooldowns[oldest.key] = nil
        state.cooldownCount = state.cooldownCount - 1
    end
    local node = {
        key = orig,
        failCount = failCount,
        nextRetryAt = nextRetryAt,
        prev = state.cooldownTail,
        next = nil,
    }
    if state.cooldownTail then state.cooldownTail.next = node else state.cooldownHead = node end
    state.cooldownTail = node
    state.cooldowns[orig] = node
    state.cooldownCount = state.cooldownCount + 1
end

local function clearInFlight()
    state.inFlightSeq = nil
    state.inFlightTexts = nil
    state.inFlightSet = {}
end

local function isTranslatableText(s)
    if type(s) ~= "string" or #s < 2 then return false end
    if state.appliedSet[s] then return false end
    if s:match("^[%s%d%p]+$") then return false end
    return true
end

local function enqueueMissing(s)
    if isInCooldown(s) then return end
    local qLen = state.pendingTail >= state.pendingHead and (state.pendingTail - state.pendingHead + 1) or 0
    if state.pendingSet[s] or state.inFlightSet[s] or qLen >= MAX_PENDING_QUEUE then
        return
    end
    state.pendingSet[s] = true
    local tail = state.pendingTail + 1
    state.pendingTail = tail
    state.pendingQueue[tail] = s
end

-- Game-thread only widget helpers: ZERO file/network I/O!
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

-- Incremental cursor-sliced widget scanner bounded to MAX_SCAN_BUDGET_SEC (2ms) per game tick.
local function scanWidgetsWithBudget()
    if type(FindAllOf) ~= "function" then return end
    local deadline = os.clock() + MAX_SCAN_BUDGET_SEC
    local classesScanned = 0
    while classesScanned < #SCAN_CLASSES do
        local className = SCAN_CLASSES[state.scanClassIdx]
        if state.scanInstances == nil then
            local ok, instances = pcall(FindAllOf, className)
            if ok and type(instances) == "table" then
                state.scanInstances = instances
            else
                state.scanInstances = {}
            end
            state.scanInstCursor = 1
        end

        local instances = state.scanInstances
        local total = #instances
        local isEditable = (className == "EditableTextBox")
        while state.scanInstCursor <= total do
            local w = instances[state.scanInstCursor]
            state.scanInstCursor = state.scanInstCursor + 1
            if w then
                local current = isEditable and extractEditableHintText(w) or extractWidgetText(w)
                if current and isTranslatableText(current) then
                    local cached = getCache(current)
                    if cached then
                        if cached ~= current then
                            if isEditable then
                                applyEditableHintText(w, cached)
                            else
                                applyWidgetText(w, cached)
                            end
                        end
                    else
                        enqueueMissing(current)
                    end
                end
            end
            if (state.scanInstCursor % 8) == 0 and os.clock() >= deadline then
                return
            end
        end

        state.scanInstances = nil
        state.scanInstCursor = 1
        state.scanClassIdx = (state.scanClassIdx % #SCAN_CLASSES) + 1
        classesScanned = classesScanned + 1
        if os.clock() >= deadline then
            return
        end
    end
end

-- Runs STRICTLY inside ExecuteInGameThread: exclusive owner of state.* (cache, queue, cooldowns, widgets).
local function gameThreadTick()
    local cfg = ioState.latestConfig
    if cfg ~= nil then
        ioState.latestConfig = nil
        local wasEnabled = state.enabled
        if type(cfg.enabled) == "boolean" then
            state.enabled = cfg.enabled
        end
        if type(cfg.pollIntervalMs) == "number" and cfg.pollIntervalMs >= 50 then
            state.pollIntervalMs = cfg.pollIntervalMs
        end
        if type(cfg.raw) == "string" then
            state.lastConfigRaw = cfg.raw
        end
        if not wasEnabled and state.enabled then
            clearCooldowns()
        end
    end

    local dict = ioState.pendingDict
    if type(dict) == "table" then
        ioState.pendingDict = nil
        for k, v in pairs(dict) do
            if type(k) == "string" and type(v) == "string" and #k > 0 and #v > 0 then
                putCache(k, v)
                removeCooldown(k)
            end
        end
    end

    if #ioState.inboxResponses > 0 then
        local inbox = ioState.inboxResponses
        ioState.inboxResponses = {}
        for r = 1, #inbox do
            local resp = inbox[r]
            local texts = resp.texts
            local list = resp.translations
            if type(texts) == "table" then
                for i = 1, #texts do
                    local orig = texts[i]
                    local tr = (not resp.error and type(list) == "table") and list[i] or nil
                    if type(tr) == "string" and #tr > 0 then
                        putCache(orig, tr)
                        removeCooldown(orig)
                    else
                        recordFailureCooldown(orig)
                    end
                end
            end
            if state.inFlightSeq ~= nil and resp.seq == state.inFlightSeq then
                clearInFlight()
            end
        end
    end

    if not state.enabled then
        ioState.pendingOutbox = nil
        clearInFlight()
        state.pendingQueue = {}
        state.pendingHead = 1
        state.pendingTail = 0
        state.pendingSet = {}
        ioState.gamePassScheduled = false
        return
    end

    scanWidgetsWithBudget()

    local qLen = state.pendingTail >= state.pendingHead and (state.pendingTail - state.pendingHead + 1) or 0
    if state.inFlightSeq == nil and ioState.pendingOutbox == nil and qLen > 0 then
        local batch = {}
        local count = math.min(qLen, MAX_BATCH_SIZE)
        for i = 1, count do
            local idx = state.pendingHead
            local s = state.pendingQueue[idx]
            state.pendingQueue[idx] = nil
            state.pendingHead = idx + 1
            if s then
                state.pendingSet[s] = nil
                if state.cache[s] == nil and not state.appliedSet[s] and not isInCooldown(s) then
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
            state.inFlightSeq = seq
            state.inFlightTexts = batch
            state.inFlightSet = {}
            for i = 1, #batch do
                state.inFlightSet[batch[i]] = true
            end
            ioState.pendingOutbox = {
                seq = seq,
                texts = batch,
                payload = payload,
            }
        end
    end
    ioState.gamePassScheduled = false
end

-- Background-thread only: reload config.json and optional dict JSON into ioState mailboxes (NEVER touches state.*).
local function reloadConfigBg()
    if #ioState.configPath == 0 then
        ioState.configPath = resolveConfigPath()
    end
    local raw = readFileText(ioState.configPath)
    if not raw or raw == ioState.lastConfigRaw then return end
    local cfg = decodeJson(raw)
    if type(cfg) ~= "table" then return end
    ioState.lastConfigRaw = raw
    if type(cfg.ipcDirAcpHex) == "string" and #cfg.ipcDirAcpHex > 0 then
        local acp = decodeHexBytes(cfg.ipcDirAcpHex)
        if acp and #acp > 0 then
            ioState.ipcDir = acp:gsub("/+$", "")
        end
    elseif type(cfg.ipcDir) == "string" and #cfg.ipcDir > 0 then
        ioState.ipcDir = cfg.ipcDir:gsub("\\", "/"):gsub("/+$", "")
    end
    if type(cfg.enabled) == "boolean" then ioState.enabled = cfg.enabled end
    if type(cfg.pollIntervalMs) == "number" and cfg.pollIntervalMs >= 50 then
        ioState.pollIntervalMs = math.floor(cfg.pollIntervalMs)
    end
    if type(cfg.dictPath) == "string" and #cfg.dictPath > 0 and cfg.dictPath ~= ioState.dictLoadedPath then
        ioState.dictPath = cfg.dictPath
        local dictRaw = readFileText(cfg.dictPath)
        if dictRaw then
            local parsedDict = decodeJson(dictRaw)
            if type(parsedDict) == "table" then
                ioState.pendingDict = parsedDict
                ioState.dictLoadedPath = cfg.dictPath
            end
        end
    end
    ioState.latestConfig = {
        enabled = ioState.enabled,
        pollIntervalMs = ioState.pollIntervalMs,
        raw = raw,
    }
end

-- Background-thread only: poll res_<seq>.json into ioState.inboxResponses and flush ioState.pendingOutbox to req_<seq>.json.
local function pumpFileQueueBg()
    if #ioState.ipcDir == 0 then return end

    if ioState.awaitingSeq ~= nil then
        local resPath = string.format("%s/res_%d.json", ioState.ipcDir, ioState.awaitingSeq)
        local raw = readFileText(resPath)
        if raw then
            pcall(os.remove, resPath)
            local parsed = decodeJson(raw)
            local list = nil
            local isError = true
            if type(parsed) == "table" then
                isError = (parsed.error == true)
                list = parsed.translations
                if type(list) ~= "table" then list = parsed end
                if type(list) ~= "table" then isError = true end
            end
            ioState.inboxResponses[#ioState.inboxResponses + 1] = {
                seq = ioState.awaitingSeq,
                texts = ioState.awaitingTexts,
                translations = list,
                error = isError,
            }
            ioState.awaitingSeq = nil
            ioState.awaitingTexts = nil
            ioState.awaitingTicks = 0
        else
            ioState.awaitingTicks = ioState.awaitingTicks + 1
            if ioState.awaitingTicks >= MAX_INFLIGHT_TICKS then
                ioState.inboxResponses[#ioState.inboxResponses + 1] = {
                    seq = ioState.awaitingSeq,
                    texts = ioState.awaitingTexts,
                    translations = nil,
                    error = true,
                }
                ioState.awaitingSeq = nil
                ioState.awaitingTexts = nil
                ioState.awaitingTicks = 0
            end
        end
    end

    if ioState.enabled and ioState.awaitingSeq == nil and ioState.pendingOutbox ~= nil then
        local outbox = ioState.pendingOutbox
        ioState.awaitingSeq = outbox.seq
        ioState.awaitingTexts = outbox.texts
        ioState.awaitingTicks = 0
        ioState.pendingOutbox = nil
        local reqPath = string.format("%s/req_%d.json", ioState.ipcDir, outbox.seq)
        if not writeFileAtomic(reqPath, outbox.payload) then
            ioState.awaitingSeq = nil
            ioState.awaitingTexts = nil
            ioState.awaitingTicks = 0
            ioState.inboxResponses[#ioState.inboxResponses + 1] = {
                seq = outbox.seq,
                texts = outbox.texts,
                translations = nil,
                error = true,
            }
        end
    end
end

-- Runs on LoopAsync background thread: pure disk I/O + Game-Thread tick scheduling.
local function backgroundTick()
    ioState.tickCount = ioState.tickCount + 1
    if ioState.tickCount == 1 or (ioState.tickCount % 2) == 0 then
        reloadConfigBg()
    end
    pumpFileQueueBg()

    local needsGameTick = ioState.enabled
        or ioState.latestConfig ~= nil
        or ioState.pendingDict ~= nil
        or #ioState.inboxResponses > 0
    if needsGameTick and not ioState.gamePassScheduled then
        ioState.gamePassScheduled = true
        if type(ExecuteInGameThread) == "function" then
            local ok = pcall(ExecuteInGameThread, gameThreadTick)
            if not ok then ioState.gamePassScheduled = false end
        else
            pcall(gameThreadTick)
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
    math.randomseed(os.time())
    reloadConfigBg()
    installHooks()
    if type(LoopAsync) == "function" and not ioState.running then
        ioState.running = true
        LoopAsync(ioState.pollIntervalMs, function()
            pcall(backgroundTick)
            return false -- keep looping
        end)
    end
end)
