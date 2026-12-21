using System;
using System.Globalization;
using SimpleJSON;

namespace UnityTools
{
    // Unified G3 versioned cursor codec and PageInfo envelope builder (zero UnityEngine.* refs, zero partial).
    public static class CollectionCursor
    {
        public const int DefaultPageSize = 32;
        public const int MinPageSize = 1;
        public const int MaxPageSize = 256;
        private const string Prefix = "v1:";

        public static int ClampPageSize(JSONNode args)
        {
            if (args == null || !args.IsObject) return DefaultPageSize;
            var node = args["pageSize"];
            if (node == null || node.IsNull || String.IsNullOrEmpty(node.Value)) return DefaultPageSize;
            int val = node.AsInt;
            if (val < MinPageSize) return MinPageSize;
            if (val > MaxPageSize) return MaxPageSize;
            return val;
        }

        public static string ExtractCursor(JSONNode args)
        {
            if (args == null || !args.IsObject) return "";
            var node = args["cursor"];
            return (node == null || node.IsNull) ? "" : (node.Value ?? "").Trim();
        }

        public static string Encode(string handleId, string versionTag, int nextSlot)
        {
            return Prefix
                + (handleId ?? "")
                + ":"
                + (versionTag ?? "0")
                + ":"
                + Math.Max(0, nextSlot).ToString(CultureInfo.InvariantCulture);
        }

        public static bool TryDecode(string cursor, out string handleId, out string versionTag, out int nextSlot)
        {
            handleId = "";
            versionTag = "";
            nextSlot = 0;
            if (String.IsNullOrEmpty(cursor) || !cursor.StartsWith(Prefix, StringComparison.Ordinal))
                return false;
            var body = cursor.Substring(Prefix.Length);
            int firstSep = body.IndexOf(':');
            int lastSep = body.LastIndexOf(':');
            if (firstSep <= 0 || lastSep <= firstSep || lastSep >= body.Length - 1) return false;

            handleId = body.Substring(0, firstSep);
            versionTag = body.Substring(firstSep + 1, lastSep - firstSep - 1);
            var slotStr = body.Substring(lastSep + 1);
            int parsed;
            if (!Int32.TryParse(slotStr, NumberStyles.Integer, CultureInfo.InvariantCulture, out parsed) || parsed < 0)
                return false;
            nextSlot = parsed;
            return true;
        }

        public static bool IsStale(string cursor, string expectedHandleId, string expectedVersionTag)
        {
            if (String.IsNullOrEmpty(cursor)) return false;
            string h, v;
            int slot;
            if (!TryDecode(cursor, out h, out v, out slot)) return true;
            if (!String.Equals(h, expectedHandleId ?? "", StringComparison.Ordinal)) return true;
            return !String.Equals(v, expectedVersionTag ?? "0", StringComparison.Ordinal);
        }

        public static int ResolveStartSlotOrThrow(string cursor, string expectedHandleId, string expectedVersionTag)
        {
            if (String.IsNullOrEmpty(cursor)) return 0;
            string h, v;
            int slot;
            if (!TryDecode(cursor, out h, out v, out slot))
                throw new InvalidOperationException("cursor-stale");
            if (!String.Equals(h, expectedHandleId ?? "", StringComparison.Ordinal)
                || !String.Equals(v, expectedVersionTag ?? "0", StringComparison.Ordinal))
                throw new InvalidOperationException("cursor-stale");
            return slot;
        }

        public static JSONObject BuildPageInfo(bool hasNextPage, string endCursor, int totalKnown, bool truncated = false)
        {
            var info = new JSONObject();
            info["hasNextPage"] = hasNextPage;
            info["endCursor"] = hasNextPage ? (endCursor ?? "") : "";
            info["totalKnown"] = totalKnown;
            if (truncated) info["truncated"] = true;
            return info;
        }
    }
}
