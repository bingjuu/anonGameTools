using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace UnityTools
{
    // Safe native memory reader backed by Win32 ReadProcessMemory((IntPtr)(-1)).
    // Never dereferences raw unmanaged pointers, never trips PAGE_GUARD bits,
    // and supports O(1)-syscall bulk page-slice reads for native IL2CPP collections.
    public static class SafeNativeMemory
    {
        public const int TypeBoolean = 0x02;
        public const int TypeChar = 0x03;
        public const int TypeI1 = 0x04;
        public const int TypeU1 = 0x05;
        public const int TypeI2 = 0x06;
        public const int TypeU2 = 0x07;
        public const int TypeI4 = 0x08;
        public const int TypeU4 = 0x09;
        public const int TypeI8 = 0x0a;
        public const int TypeU8 = 0x0b;
        public const int TypeR4 = 0x0c;
        public const int TypeR8 = 0x0d;

        public const int MaxSliceBytes = 4 * 1024 * 1024;
        public const int MaxValidatedKlassCache = 8192;
        private const int PageSize = 4096;
        private const int DefaultMinClassHeaderBytes = 64;
        private const uint MemCommit = 0x1000;
        private const uint PageNoAccess = 0x01;
        private const uint PageReadWrite = 0x04;
        private const uint PageWriteCopy = 0x08;
        private const uint PageExecuteReadWrite = 0x40;
        private const uint PageExecuteWriteCopy = 0x80;
        private const uint PageGuard = 0x100;

        [StructLayout(LayoutKind.Sequential)]
        private struct MEMORY_BASIC_INFORMATION
        {
            public IntPtr BaseAddress;
            public IntPtr AllocationBase;
            public uint AllocationProtect;
            public UIntPtr RegionSize;
            public uint State;
            public uint Protect;
            public uint Type;
        }

        private static readonly IntPtr CurrentProcessHandle = new IntPtr(-1);
        private static readonly object ValidatedKlassLock = new object();
        private static readonly HashSet<IntPtr> ValidatedKlasses = new HashSet<IntPtr>();

        private static long _readSyscallCount;
        private static long _writeSyscallCount;
        private static volatile int _klassNameOffset = 2 * IntPtr.Size;
        private static volatile bool _klassNameCalibrated;

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool ReadProcessMemory(
            IntPtr hProcess,
            IntPtr lpBaseAddress,
            [Out] byte[] lpBuffer,
            UIntPtr nSize,
            out UIntPtr lpNumberOfBytesRead);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool WriteProcessMemory(
            IntPtr hProcess,
            IntPtr lpBaseAddress,
            byte[] lpBuffer,
            UIntPtr nSize,
            out UIntPtr lpNumberOfBytesWritten);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern UIntPtr VirtualQuery(
            IntPtr lpAddress,
            out MEMORY_BASIC_INFORMATION lpBuffer,
            UIntPtr dwLength);

        public static long ReadSyscallCount => Interlocked.Read(ref _readSyscallCount);
        public static long WriteSyscallCount => Interlocked.Read(ref _writeSyscallCount);

        public static void ResetSyscallCountForTests()
        {
            Interlocked.Exchange(ref _readSyscallCount, 0L);
            Interlocked.Exchange(ref _writeSyscallCount, 0L);
        }

        public static int KlassNameOffset => _klassNameOffset;

        public static bool IsKlassNameCalibrated => _klassNameCalibrated;

        public static int ValidatedKlassCacheCount
        {
            get
            {
                lock (ValidatedKlassLock) return ValidatedKlasses.Count;
            }
        }

        public static void ClearValidatedKlassCacheForTests()
        {
            lock (ValidatedKlassLock) ValidatedKlasses.Clear();
        }

        public static void ResetKlassNameOffsetForTests()
        {
            _klassNameOffset = 2 * IntPtr.Size;
            _klassNameCalibrated = false;
        }

        public static bool TryAddOffsetChecked(IntPtr baseAddr, long byteOffset, out IntPtr result)
        {
            result = IntPtr.Zero;
            if (baseAddr == IntPtr.Zero || byteOffset < 0) return false;
            if (IntPtr.Size == 8)
            {
                long b = baseAddr.ToInt64();
                if (b <= 0 || byteOffset > long.MaxValue - b) return false;
                result = new IntPtr(b + byteOffset);
                return true;
            }
            ulong b32 = unchecked((uint)baseAddr.ToInt32());
            if ((ulong)byteOffset > uint.MaxValue - b32) return false;
            result = new IntPtr(unchecked((int)(b32 + (ulong)byteOffset)));
            return true;
        }

        public static bool TryReadBytes(IntPtr addr, byte[] buffer, int count)
        {
            if (addr == IntPtr.Zero || buffer == null || count < 0 || count > buffer.Length) return false;
            if (count == 0) return true;
            IntPtr endAddr;
            if (!TryAddOffsetChecked(addr, count, out endAddr)) return false;

            Interlocked.Increment(ref _readSyscallCount);
            UIntPtr bytesRead;
            bool ok = ReadProcessMemory(CurrentProcessHandle, addr, buffer, (UIntPtr)(uint)count, out bytesRead);
            return ok && bytesRead.ToUInt64() == (ulong)(uint)count;
        }

        public static bool TryReadBytes(IntPtr addr, byte[] buffer)
        {
            return buffer != null && TryReadBytes(addr, buffer, buffer.Length);
        }

        private static ulong ToUInt64Address(IntPtr ptr)
        {
            return IntPtr.Size == 8 ? unchecked((ulong)ptr.ToInt64()) : unchecked((ulong)(uint)ptr.ToInt32());
        }

        private static bool IsRangeWritableCommitted(IntPtr addr, IntPtr endAddr)
        {
            ulong cur = ToUInt64Address(addr);
            ulong end = ToUInt64Address(endAddr);
            UIntPtr mbiSize = (UIntPtr)(uint)Marshal.SizeOf(typeof(MEMORY_BASIC_INFORMATION));
            while (cur < end)
            {
                MEMORY_BASIC_INFORMATION mbi;
                IntPtr curPtr = IntPtr.Size == 8 ? new IntPtr(unchecked((long)cur)) : new IntPtr(unchecked((int)(uint)cur));
                if (VirtualQuery(curPtr, out mbi, mbiSize) == UIntPtr.Zero) return false;
                if (mbi.State != MemCommit) return false;
                if ((mbi.Protect & (PageNoAccess | PageGuard)) != 0) return false;
                uint baseProt = mbi.Protect & 0xFFu;
                if (baseProt != PageReadWrite && baseProt != PageWriteCopy
                    && baseProt != PageExecuteReadWrite && baseProt != PageExecuteWriteCopy)
                    return false;
                ulong regionBase = ToUInt64Address(mbi.BaseAddress);
                ulong regionSize = mbi.RegionSize.ToUInt64();
                if (regionSize == 0 || regionSize > ulong.MaxValue - regionBase) return false;
                ulong regionEnd = regionBase + regionSize;
                if (regionEnd <= cur) return false;
                cur = regionEnd;
            }
            return true;
        }

        // Kernel-checked safe write: verifies all covered pages are committed writable (rejecting PAGE_READONLY,
        // PAGE_NOACCESS, and PAGE_GUARD without clearing guard bits) before issuing WriteProcessMemory((IntPtr)(-1)).
        public static bool TryWriteBytes(IntPtr addr, byte[] data, int count)
        {
            if (addr == IntPtr.Zero || data == null || count < 0 || count > data.Length) return false;
            if (count == 0) return true;
            IntPtr endAddr;
            if (!TryAddOffsetChecked(addr, count, out endAddr)) return false;
            if (!IsRangeWritableCommitted(addr, endAddr)) return false;

            Interlocked.Increment(ref _writeSyscallCount);
            UIntPtr bytesWritten;
            bool ok = WriteProcessMemory(CurrentProcessHandle, addr, data, (UIntPtr)(uint)count, out bytesWritten);
            return ok && bytesWritten.ToUInt64() == (ulong)(uint)count;
        }

        public static bool TryWriteBytes(IntPtr addr, byte[] data)
        {
            return data != null && TryWriteBytes(addr, data, data.Length);
        }

        public static byte[] TryReadSlice(IntPtr addr, int byteLength)
        {
            if (addr == IntPtr.Zero || byteLength <= 0 || byteLength > MaxSliceBytes) return null;
            byte[] buf = new byte[byteLength];
            return TryReadBytes(addr, buf, byteLength) ? buf : null;
        }

        public static bool TryReadInt32(IntPtr addr, out int value)
        {
            value = 0;
            byte[] buf = new byte[4];
            if (!TryReadBytes(addr, buf, 4)) return false;
            value = BitConverter.ToInt32(buf, 0);
            return true;
        }

        public static bool TryReadInt64(IntPtr addr, out long value)
        {
            value = 0;
            byte[] buf = new byte[8];
            if (!TryReadBytes(addr, buf, 8)) return false;
            value = BitConverter.ToInt64(buf, 0);
            return true;
        }

        public static bool TryReadIntPtr(IntPtr addr, out IntPtr value)
        {
            value = IntPtr.Zero;
            int sz = IntPtr.Size;
            byte[] buf = new byte[sz];
            if (!TryReadBytes(addr, buf, sz)) return false;
            value = ReadIntPtrFromBuffer(buf, 0);
            return true;
        }

        public static bool TryReadDecimal(IntPtr addr, out decimal value)
        {
            value = 0m;
            byte[] buf = new byte[16];
            if (!TryReadBytes(addr, buf, 16)) return false;
            return TryReadDecimalFromBuffer(buf, 0, out value);
        }

        public static bool TryReadDecimalFromBuffer(byte[] buf, int offset, out decimal value)
        {
            value = 0m;
            if (buf == null || offset < 0 || offset + 16 > buf.Length) return false;
            // CLR / CoreCLR / IL2CPP System.Decimal native memory layout: [flags, hi, lo, mid]
            int flags = BitConverter.ToInt32(buf, offset + 0);
            int hi = BitConverter.ToInt32(buf, offset + 4);
            int lo = BitConverter.ToInt32(buf, offset + 8);
            int mid = BitConverter.ToInt32(buf, offset + 12);
            if ((flags & 0x7F00FFFF) != 0) return false;
            int scale = (flags >> 16) & 0xFF;
            if (scale > 28) return false;
            bool isNegative = (flags & unchecked((int)0x80000000)) != 0;
            try
            {
                value = new decimal(lo, mid, hi, isNegative, (byte)scale);
                return true;
            }
            catch
            {
                return false;
            }
        }

        public static int ReadInt32FromBuffer(byte[] buf, int offset)
        {
            return BitConverter.ToInt32(buf, offset);
        }

        public static long ReadInt64FromBuffer(byte[] buf, int offset)
        {
            return BitConverter.ToInt64(buf, offset);
        }

        public static IntPtr ReadIntPtrFromBuffer(byte[] buf, int offset)
        {
            return IntPtr.Size == 8
                ? new IntPtr(BitConverter.ToInt64(buf, offset))
                : new IntPtr(BitConverter.ToInt32(buf, offset));
        }

        public static int ScalarByteSize(int typeEnum)
        {
            switch (typeEnum)
            {
                case TypeBoolean:
                case TypeI1:
                case TypeU1:
                    return 1;
                case TypeChar:
                case TypeI2:
                case TypeU2:
                    return 2;
                case TypeI4:
                case TypeU4:
                case TypeR4:
                    return 4;
                case TypeI8:
                case TypeU8:
                case TypeR8:
                    return 8;
                default:
                    return 0;
            }
        }

        public static bool TryReadScalar(IntPtr addr, int typeEnum, out object value)
        {
            value = null;
            int sz = ScalarByteSize(typeEnum);
            if (sz <= 0) return false;
            byte[] buf = new byte[sz];
            if (!TryReadBytes(addr, buf, sz)) return false;
            return TryReadScalarFromBuffer(buf, 0, typeEnum, out value);
        }

        public static bool TryReadScalarFromBuffer(byte[] buf, int offset, int typeEnum, out object value)
        {
            value = null;
            int sz = ScalarByteSize(typeEnum);
            if (buf == null || sz <= 0 || offset < 0 || offset + sz > buf.Length) return false;
            switch (typeEnum)
            {
                case TypeBoolean: value = buf[offset] != 0; return true;
                case TypeChar:    value = BitConverter.ToChar(buf, offset); return true;
                case TypeI1:      value = unchecked((sbyte)buf[offset]); return true;
                case TypeU1:      value = buf[offset]; return true;
                case TypeI2:      value = BitConverter.ToInt16(buf, offset); return true;
                case TypeU2:      value = BitConverter.ToUInt16(buf, offset); return true;
                case TypeI4:      value = BitConverter.ToInt32(buf, offset); return true;
                case TypeU4:      value = BitConverter.ToUInt32(buf, offset); return true;
                case TypeI8:      value = BitConverter.ToInt64(buf, offset); return true;
                case TypeU8:      value = BitConverter.ToUInt64(buf, offset); return true;
                case TypeR4:      value = BitConverter.ToSingle(buf, offset); return true;
                case TypeR8:      value = BitConverter.ToDouble(buf, offset); return true;
                default:          return false;
            }
        }

        public static bool TryEncodeScalar(int typeEnum, object value, out byte[] bytes)
        {
            bytes = null;
            if (value == null) return false;
            try
            {
                var vt = value.GetType();
                if (vt.IsEnum) value = Convert.ChangeType(value, Enum.GetUnderlyingType(vt), CultureInfo.InvariantCulture);
                switch (typeEnum)
                {
                    case TypeBoolean: bytes = new[] { Convert.ToBoolean(value, CultureInfo.InvariantCulture) ? (byte)1 : (byte)0 }; return true;
                    case TypeChar:    bytes = BitConverter.GetBytes(Convert.ToChar(value, CultureInfo.InvariantCulture)); return true;
                    case TypeI1:      bytes = new[] { unchecked((byte)Convert.ToSByte(value, CultureInfo.InvariantCulture)) }; return true;
                    case TypeU1:      bytes = new[] { Convert.ToByte(value, CultureInfo.InvariantCulture) }; return true;
                    case TypeI2:      bytes = BitConverter.GetBytes(Convert.ToInt16(value, CultureInfo.InvariantCulture)); return true;
                    case TypeU2:      bytes = BitConverter.GetBytes(Convert.ToUInt16(value, CultureInfo.InvariantCulture)); return true;
                    case TypeI4:      bytes = BitConverter.GetBytes(Convert.ToInt32(value, CultureInfo.InvariantCulture)); return true;
                    case TypeU4:      bytes = BitConverter.GetBytes(Convert.ToUInt32(value, CultureInfo.InvariantCulture)); return true;
                    case TypeI8:      bytes = BitConverter.GetBytes(Convert.ToInt64(value, CultureInfo.InvariantCulture)); return true;
                    case TypeU8:      bytes = BitConverter.GetBytes(Convert.ToUInt64(value, CultureInfo.InvariantCulture)); return true;
                    case TypeR4:      bytes = BitConverter.GetBytes(Convert.ToSingle(value, CultureInfo.InvariantCulture)); return true;
                    case TypeR8:      bytes = BitConverter.GetBytes(Convert.ToDouble(value, CultureInfo.InvariantCulture)); return true;
                    default:          return false;
                }
            }
            catch
            {
                bytes = null;
                return false;
            }
        }

        public const int MinFullClassStructBytes = 512;
        private static readonly UTF8Encoding StrictUtf8 = new UTF8Encoding(false, true);

        public static bool TryReadAsciiOrUtf8CString(IntPtr addr, int maxBytes, out string text)
        {
            text = null;
            if (addr == IntPtr.Zero || maxBytes <= 0) return false;
            int cap = Math.Min(maxBytes, 65536);
            byte[] accum = null;
            int total = 0;
            IntPtr cur = addr;
            byte[] chunk = new byte[Math.Min(256, cap)];

            while (total < cap)
            {
                int pageRem = PageSize - (int)(cur.ToInt64() & (PageSize - 1));
                int toRead = Math.Min(Math.Min(chunk.Length, cap - total), pageRem);
                if (toRead <= 0) return false;
                if (!TryReadBytes(cur, chunk, toRead)) return false;

                int nulIndex = -1;
                for (int i = 0; i < toRead; ++i)
                {
                    if (chunk[i] == 0)
                    {
                        nulIndex = i;
                        break;
                    }
                }

                if (nulIndex >= 0)
                {
                    try
                    {
                        if (total == 0)
                        {
                            text = nulIndex == 0 ? "" : StrictUtf8.GetString(chunk, 0, nulIndex);
                            return true;
                        }
                        Buffer.BlockCopy(chunk, 0, accum, total, nulIndex);
                        text = StrictUtf8.GetString(accum, 0, total + nulIndex);
                        return true;
                    }
                    catch (DecoderFallbackException)
                    {
                        return false;
                    }
                }

                if (accum == null) accum = new byte[cap];
                Buffer.BlockCopy(chunk, 0, accum, total, toRead);
                total += toRead;
                if (!TryAddOffsetChecked(cur, toRead, out cur)) return false;
            }
            return false;
        }

        public static bool TryReadIl2CppString(IntPtr strPtr, out string text, int maxChars = 65536)
        {
            text = null;
            if (strPtr == IntPtr.Zero || maxChars < 0) return false;
            IntPtr klassPtr;
            if (!IsValidReadableObjectAndKlass(strPtr, out klassPtr)) return false;

            int headerBytes = 2 * IntPtr.Size;
            IntPtr lenAddr;
            if (!TryAddOffsetChecked(strPtr, headerBytes, out lenAddr)) return false;
            int len;
            if (!TryReadInt32(lenAddr, out len)) return false;
            if (len < 0 || len > maxChars) return false;
            if (len == 0)
            {
                text = "";
                return true;
            }

            long byteLenLong = (long)len * 2L;
            if (byteLenLong > MaxSliceBytes) return false;
            IntPtr charsAddr;
            if (!TryAddOffsetChecked(strPtr, headerBytes + 4, out charsAddr)) return false;
            byte[] raw = TryReadSlice(charsAddr, (int)byteLenLong);
            if (raw == null) return false;
            text = Encoding.Unicode.GetString(raw);
            return true;
        }

        public static bool CalibrateKlassNameOffset(IntPtr sampleKlassPtr, IntPtr expectedNamePtr)
        {
            if (sampleKlassPtr == IntPtr.Zero || expectedNamePtr == IntPtr.Zero) return false;
            int probeBytes = 16 * IntPtr.Size;
            byte[] buf = new byte[probeBytes];
            if (!TryReadBytes(sampleKlassPtr, buf, probeBytes))
            {
                probeBytes = 8 * IntPtr.Size;
                buf = new byte[probeBytes];
                if (!TryReadBytes(sampleKlassPtr, buf, probeBytes)) return false;
            }

            int step = IntPtr.Size;
            for (int off = 0; off + step <= probeBytes; off += step)
            {
                if (ReadIntPtrFromBuffer(buf, off) == expectedNamePtr)
                {
                    if (_klassNameOffset != off)
                    {
                        _klassNameOffset = off;
                        lock (ValidatedKlassLock) ValidatedKlasses.Clear();
                    }
                    _klassNameCalibrated = true;
                    return true;
                }
            }
            return false;
        }

        public static bool IsValidReadableKlass(IntPtr klassPtr)
        {
            if (klassPtr == IntPtr.Zero) return false;
            lock (ValidatedKlassLock)
            {
                if (ValidatedKlasses.Contains(klassPtr)) return true;
            }

            int nameOff = _klassNameOffset;
            int minHdr = Math.Max(DefaultMinClassHeaderBytes, nameOff + IntPtr.Size);
            byte[] hdr = new byte[minHdr];
            if (!TryReadBytes(klassPtr, hdr, minHdr)) return false;

            IntPtr namePtr = ReadIntPtrFromBuffer(hdr, nameOff);
            if (namePtr == IntPtr.Zero) return false;

            string typeName;
            if (!TryReadAsciiOrUtf8CString(namePtr, 256, out typeName)) return false;
            if (!IsSaneTypeIdentifier(typeName)) return false;

            lock (ValidatedKlassLock)
            {
                if (ValidatedKlasses.Count < MaxValidatedKlassCache)
                    ValidatedKlasses.Add(klassPtr);
            }
            return true;
        }

        public static bool IsValidReadableFullKlassStruct(IntPtr klassPtr, int minStructBytes = MinFullClassStructBytes)
        {
            if (!IsValidReadableKlass(klassPtr)) return false;
            int span = Math.Max(DefaultMinClassHeaderBytes, minStructBytes);
            byte[] buf = new byte[span];
            return TryReadBytes(klassPtr, buf, span);
        }

        public static bool IsValidReadableObjectAndKlass(IntPtr objPtr, out IntPtr klassPtr)
        {
            klassPtr = IntPtr.Zero;
            if (objPtr == IntPtr.Zero) return false;
            int objHdrSize = 2 * IntPtr.Size;
            byte[] hdr = new byte[objHdrSize];
            if (!TryReadBytes(objPtr, hdr, objHdrSize)) return false;

            IntPtr candidate = ReadIntPtrFromBuffer(hdr, 0);
            if (!IsValidReadableKlass(candidate)) return false;
            klassPtr = candidate;
            return true;
        }

        private static bool IsSaneTypeIdentifier(string s)
        {
            if (String.IsNullOrEmpty(s) || s.Length > 256) return false;
            for (int i = 0; i < s.Length; ++i)
            {
                char c = s[i];
                if (c < 0x21 || c == 0x7F || c == '\uFFFD') return false;
                if (char.IsControl(c)) return false;
            }
            return true;
        }
    }
}
