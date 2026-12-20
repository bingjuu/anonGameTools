using System;
using System.Collections.Generic;
using System.Globalization;

namespace UnityTools
{
    // Closed-loop missing-glyph self-healer for Unity TMP missing-character warnings.
    // Strict BCL-only (zero UnityEngine.* / TMPro.* compile-time refs, zero partial classes).
    // Supports async main-thread queueing (zero Unity API calls inside Application.logMessageReceived)
    // and bounded O(1) deduplication guaranteeing each (fontName, codepoint) heals at most ONCE.
    public sealed class FontSelfHealer
    {
        public const int MaxAttemptedPairs = 2048;
        public const int MaxUnresolvableSamples = 16;
        public const int MaxPendingHeals = 256;

        private const string MissingMarker = "was not found in the [";
        private const string FontAssetSuffix = "] font asset";

        private struct PendingHeal
        {
            public readonly string FontName;
            public readonly uint Codepoint;
            public readonly string Key;
            public PendingHeal(string fontName, uint codepoint, string key)
            {
                FontName = fontName;
                Codepoint = codepoint;
                Key = key;
            }
        }

        private readonly object _gate = new object();
        private readonly HashSet<string> _attempted = new HashSet<string>(StringComparer.Ordinal);
        private readonly HashSet<string> _pendingKeys = new HashSet<string>(StringComparer.Ordinal);
        private readonly Queue<PendingHeal> _pending = new Queue<PendingHeal>();
        private readonly HashSet<string> _unresolvableSet = new HashSet<string>(StringComparer.Ordinal);
        private readonly List<string> _unresolvableSamples = new List<string>(MaxUnresolvableSamples);
        private int _healedGlyphCount;

        [ThreadStatic]
        private static int _reentrancyDepth;

        public int HealedGlyphCount
        {
            get { lock (_gate) return _healedGlyphCount; }
        }

        public int AttemptedPairCount
        {
            get { lock (_gate) return _attempted.Count; }
        }

        public int PendingHealCount
        {
            get { lock (_gate) return _pending.Count; }
        }

        public bool HasPendingHeals
        {
            get { lock (_gate) return _pending.Count > 0; }
        }

        public string[] SnapshotUnresolvableSamples()
        {
            lock (_gate)
            {
                return _unresolvableSamples.ToArray();
            }
        }

        public void Reset()
        {
            lock (_gate)
            {
                _attempted.Clear();
                _pendingKeys.Clear();
                _pending.Clear();
                _unresolvableSet.Clear();
                _unresolvableSamples.Clear();
                _healedGlyphCount = 0;
            }
        }

        // Fast O(1)-exit parser for Unity TMP missing-glyph warnings:
        //   "The character with Unicode value \u5BF9 was not found in the [Honoka_Shin_Mincho_L SDF] font asset..."
        //   "The character with Unicode value 0x5BF9 was not found in the [MyFont] font asset..."
        public static bool TryParseMissingGlyphWarning(string message, out string fontName, out uint codepoint)
        {
            fontName = null;
            codepoint = 0;
            if (String.IsNullOrEmpty(message)) return false;

            int markerIdx = message.IndexOf(MissingMarker, StringComparison.Ordinal);
            if (markerIdx < 0) return false;

            int nameStart = markerIdx + MissingMarker.Length;
            int nameEnd = message.IndexOf(FontAssetSuffix, nameStart, StringComparison.Ordinal);
            if (nameEnd <= nameStart) return false;

            var parsedName = message.Substring(nameStart, nameEnd - nameStart).Trim();
            if (parsedName.Length == 0) return false;

            uint parsedCodepoint;
            if (!TryExtractCodepoint(message, markerIdx, out parsedCodepoint) || parsedCodepoint == 0)
                return false;

            fontName = parsedName;
            codepoint = parsedCodepoint;
            return true;
        }

        // Non-blocking enqueue safe to invoke inside Application.logMessageReceived (ZERO Unity calls!).
        public bool EnqueuePendingHeal(string condition)
        {
            string fontName;
            uint codepoint;
            if (!TryParseMissingGlyphWarning(condition, out fontName, out codepoint))
                return false;
            return EnqueuePendingHeal(fontName, codepoint);
        }

        public bool EnqueuePendingHeal(string fontName, uint codepoint)
        {
            if (String.IsNullOrEmpty(fontName) || codepoint == 0) return false;
            var key = FormatKey(fontName, codepoint);
            lock (_gate)
            {
                if (_attempted.Contains(key))
                {
                    RecordUnresolvableLocked(key);
                    return false;
                }
                if (_pendingKeys.Contains(key))
                    return false;
                if (_pending.Count >= MaxPendingHeals || (_attempted.Count + _pending.Count) >= MaxAttemptedPairs)
                    return false;
                _pendingKeys.Add(key);
                _pending.Enqueue(new PendingHeal(fontName, codepoint, key));
                return true;
            }
        }

        // Main-thread bounded drain invoked by BridgeFramePump outside Application.logMessageReceived.
        public int DrainPendingHeals(Func<string, uint, bool> healCallback, int maxPerTick = 8)
        {
            if (_reentrancyDepth > 0 || healCallback == null || maxPerTick <= 0)
                return 0;

            int processed = 0;
            int healedTotal = 0;
            while (processed < maxPerTick)
            {
                PendingHeal item;
                lock (_gate)
                {
                    if (_pending.Count == 0) break;
                    item = _pending.Dequeue();
                    _pendingKeys.Remove(item.Key);
                    if (_attempted.Contains(item.Key))
                        continue;
                    if (_attempted.Count >= MaxAttemptedPairs) break;
                    _attempted.Add(item.Key);
                }
                ++processed;
                if (InvokeHealGuarded(item.FontName, item.Codepoint, healCallback))
                    ++healedTotal;
            }
            return healedTotal;
        }

        // Synchronous helper (unit tests): checks re-entrancy BEFORE marking _attempted so a distinct glyph
        // logged mid-heal is queued rather than dropped or misclassified as unresolvable!
        public bool ProcessLogMessage(string condition, Func<string, uint, bool> healCallback)
        {
            string fontName;
            uint codepoint;
            if (!TryParseMissingGlyphWarning(condition, out fontName, out codepoint))
                return false;

            if (healCallback == null) return false;
            if (_reentrancyDepth > 0)
            {
                EnqueuePendingHeal(fontName, codepoint);
                return false;
            }

            var key = FormatKey(fontName, codepoint);
            lock (_gate)
            {
                if (_attempted.Contains(key))
                {
                    RecordUnresolvableLocked(key);
                    return false;
                }
                if (_attempted.Count >= MaxAttemptedPairs)
                    return false;
                _pendingKeys.Remove(key);
                _attempted.Add(key);
            }

            return InvokeHealGuarded(fontName, codepoint, healCallback);
        }

        private bool InvokeHealGuarded(string fontName, uint codepoint, Func<string, uint, bool> healCallback)
        {
            ++_reentrancyDepth;
            bool healed;
            try
            {
                healed = healCallback(fontName, codepoint);
            }
            catch
            {
                healed = false;
            }
            finally
            {
                --_reentrancyDepth;
            }

            if (healed)
            {
                lock (_gate) ++_healedGlyphCount;
            }
            return healed;
        }

        private void RecordUnresolvableLocked(string key)
        {
            if (_unresolvableSamples.Count < MaxUnresolvableSamples && _unresolvableSet.Add(key))
                _unresolvableSamples.Add(key);
        }

        internal static string FormatKey(string fontName, uint codepoint)
        {
            return fontName + ":U+" + codepoint.ToString("X4", CultureInfo.InvariantCulture);
        }

        private static bool TryExtractCodepoint(string message, int limit, out uint codepoint)
        {
            codepoint = 0;
            for (int i = limit - 2; i >= 0; --i)
            {
                char c0 = message[i];
                char c1 = message[i + 1];
                bool isSlashU = c0 == '\\' && (c1 == 'u' || c1 == 'U');
                bool isHexPrefix = c0 == '0' && (c1 == 'x' || c1 == 'X');
                if (!isSlashU && !isHexPrefix) continue;

                int hexStart = i + 2;
                int hexEnd = hexStart;
                while (hexEnd < limit && (hexEnd - hexStart) < 8 && IsHexDigit(message[hexEnd]))
                    ++hexEnd;

                int len = hexEnd - hexStart;
                if (len < 1) continue;
                var hex = message.Substring(hexStart, len);
                if (UInt32.TryParse(hex, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out codepoint))
                    return true;
            }
            return false;
        }

        private static bool IsHexDigit(char ch)
        {
            return (ch >= '0' && ch <= '9')
                || (ch >= 'a' && ch <= 'f')
                || (ch >= 'A' && ch <= 'F');
        }
    }
}
