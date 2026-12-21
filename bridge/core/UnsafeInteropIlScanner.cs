using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
#if IL2CPP || NET6_0_OR_GREATER
using System.Collections.Immutable;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;
#endif

namespace UnityTools
{
    // Companion non-partial CIL eval-stack & System.Reflection.Metadata scanner for UnsafeInteropGuard (G2).
    // Strictly read-only on interop DLLs; isolates per-method parse errors so one malformed body never aborts a DLL.
    internal static class UnsafeInteropIlScanner
    {
#if IL2CPP || NET6_0_OR_GREATER
        internal sealed class FlaggedEntry
        {
            public string AssemblySimpleName;
            public string FullTypeName;
            public string MethodName;
            public string ParamSig;
            public int ParamCount;
            public string Reason;
        }

        private const byte TaintNone = 0;
        private const byte TaintLdstr = 1;
        private const byte TaintUnstripStr = 2;
        private const byte TaintUnstripEx = 4;

        internal static string FormatReflectionParams(ParameterInfo[] ps)
        {
            if (ps == null || ps.Length == 0) return "";
            var parts = new string[ps.Length];
            for (int i = 0; i < ps.Length; ++i)
                parts[i] = FormatReflectionType(ps[i].ParameterType);
            return String.Join(",", parts);
        }

        internal static string FormatReflectionType(Type t)
        {
            if (t == null) return "";
            if (t.IsByRef) return FormatReflectionType(t.GetElementType()) + "&";
            if (t.IsPointer) return FormatReflectionType(t.GetElementType()) + "*";
            if (t.IsArray)
            {
                int rank = t.GetArrayRank();
                return FormatReflectionType(t.GetElementType()) + (rank <= 1 ? "[]" : ("[" + new string(',', rank - 1) + "]"));
            }
            if (t.IsGenericParameter)
                return (t.DeclaringMethod != null ? "!!" : "!") + t.GenericParameterPosition;
            if (t.IsGenericType)
            {
                var def = t.IsGenericTypeDefinition ? t : t.GetGenericTypeDefinition();
                var baseName = def.FullName ?? def.Name;
                var args = t.GetGenericArguments();
                var formatted = new string[args.Length];
                for (int i = 0; i < args.Length; ++i) formatted[i] = FormatReflectionType(args[i]);
                return baseName + "<" + String.Join(",", formatted) + ">";
            }
            return t.FullName ?? t.Name;
        }

        internal static int CountTopLevelParams(string sig)
        {
            if (String.IsNullOrEmpty(sig)) return 0;
            int count = 1;
            int depth = 0;
            for (int i = 0; i < sig.Length; ++i)
            {
                char c = sig[i];
                if (c == '<' || c == '[') ++depth;
                else if (c == '>' || c == ']') { if (depth > 0) --depth; }
                else if (c == ',' && depth == 0) ++count;
            }
            return count;
        }

        private sealed class SimpleTypeNameProvider : ISignatureTypeProvider<string, object>
        {
            public static readonly SimpleTypeNameProvider Instance = new SimpleTypeNameProvider();

            public string GetPrimitiveType(PrimitiveTypeCode typeCode)
            {
                switch (typeCode)
                {
                    case PrimitiveTypeCode.Void: return "System.Void";
                    case PrimitiveTypeCode.Boolean: return "System.Boolean";
                    case PrimitiveTypeCode.Char: return "System.Char";
                    case PrimitiveTypeCode.SByte: return "System.SByte";
                    case PrimitiveTypeCode.Byte: return "System.Byte";
                    case PrimitiveTypeCode.Int16: return "System.Int16";
                    case PrimitiveTypeCode.UInt16: return "System.UInt16";
                    case PrimitiveTypeCode.Int32: return "System.Int32";
                    case PrimitiveTypeCode.UInt32: return "System.UInt32";
                    case PrimitiveTypeCode.Int64: return "System.Int64";
                    case PrimitiveTypeCode.UInt64: return "System.UInt64";
                    case PrimitiveTypeCode.Single: return "System.Single";
                    case PrimitiveTypeCode.Double: return "System.Double";
                    case PrimitiveTypeCode.String: return "System.String";
                    case PrimitiveTypeCode.Object: return "System.Object";
                    case PrimitiveTypeCode.IntPtr: return "System.IntPtr";
                    case PrimitiveTypeCode.UIntPtr: return "System.UIntPtr";
                    case PrimitiveTypeCode.TypedReference: return "System.TypedReference";
                    default: return typeCode.ToString();
                }
            }

            public string GetTypeFromDefinition(MetadataReader reader, TypeDefinitionHandle handle, byte rawTypeKind)
            {
                return GetTypeDefFullName(reader, handle);
            }

            public string GetTypeFromReference(MetadataReader reader, TypeReferenceHandle handle, byte rawTypeKind)
            {
                return GetTypeRefFullName(reader, handle);
            }

            public string GetTypeFromSpecification(MetadataReader reader, object genericContext, TypeSpecificationHandle handle, byte rawTypeKind)
            {
                try { return reader.GetTypeSpecification(handle).DecodeSignature(this, genericContext); }
                catch { return ""; }
            }

            public string GetSZArrayType(string elementType) { return elementType + "[]"; }
            public string GetArrayType(string elementType, ArrayShape shape) { return elementType + "[" + new string(',', Math.Max(0, shape.Rank - 1)) + "]"; }
            public string GetByReferenceType(string elementType) { return elementType + "&"; }
            public string GetPointerType(string elementType) { return elementType + "*"; }
            public string GetPinnedType(string elementType) { return elementType; }
            public string GetModifiedType(string modifier, string unmodifiedType, bool isRequired) { return unmodifiedType; }
            public string GetGenericMethodParameter(object genericContext, int index) { return "!!" + index; }
            public string GetGenericTypeParameter(object genericContext, int index) { return "!" + index; }
            public string GetFunctionPointerType(MethodSignature<string> signature) { return "fnptr"; }

            public string GetGenericInstantiation(string genericType, ImmutableArray<string> typeArguments)
            {
                return genericType + "<" + String.Join(",", typeArguments) + ">";
            }
        }

        private static string GetTypeDefFullName(MetadataReader reader, TypeDefinitionHandle handle)
        {
            if (handle.IsNil) return "";
            var td = reader.GetTypeDefinition(handle);
            var name = reader.GetString(td.Name);
            var declaring = td.GetDeclaringType();
            if (!declaring.IsNil)
                return GetTypeDefFullName(reader, declaring) + "+" + name;
            var ns = reader.GetString(td.Namespace);
            return String.IsNullOrEmpty(ns) ? name : (ns + "." + name);
        }

        private static string GetTypeRefFullName(MetadataReader reader, TypeReferenceHandle handle)
        {
            if (handle.IsNil) return "";
            var tr = reader.GetTypeReference(handle);
            var name = reader.GetString(tr.Name);
            if (tr.ResolutionScope.Kind == HandleKind.TypeReference)
                return GetTypeRefFullName(reader, (TypeReferenceHandle)tr.ResolutionScope) + "+" + name;
            var ns = reader.GetString(tr.Namespace);
            return String.IsNullOrEmpty(ns) ? name : (ns + "." + name);
        }

        private static string GetParentTypeName(MetadataReader reader, EntityHandle handle)
        {
            if (handle.IsNil) return "";
            switch (handle.Kind)
            {
                case HandleKind.TypeDefinition: return GetTypeDefFullName(reader, (TypeDefinitionHandle)handle);
                case HandleKind.TypeReference: return GetTypeRefFullName(reader, (TypeReferenceHandle)handle);
                case HandleKind.TypeSpecification:
                    try { return reader.GetTypeSpecification((TypeSpecificationHandle)handle).DecodeSignature(SimpleTypeNameProvider.Instance, null); }
                    catch { return ""; }
                default: return "";
            }
        }

        internal static List<FlaggedEntry> ScanAssemblyFile(string dllPath, string asmSimpleName)
        {
            var results = new List<FlaggedEntry>();
            using (var fs = new FileStream(dllPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            using (var pe = new PEReader(fs))
            {
                if (!pe.HasMetadata) return results;
                var md = pe.GetMetadataReader();
                foreach (var tdHandle in md.TypeDefinitions)
                {
                    TypeDefinition td;
                    try { td = md.GetTypeDefinition(tdHandle); }
                    catch { continue; }
                    string typeFullName = null;
                    foreach (var mdHandle in td.GetMethods())
                    {
                        try
                        {
                            var mdef = md.GetMethodDefinition(mdHandle);
                            if (mdef.RelativeVirtualAddress == 0) continue;
                            var body = pe.GetMethodBody(mdef.RelativeVirtualAddress);
                            var ilBytes = body.GetILContent();
                            if (ilBytes.IsDefaultOrEmpty || ilBytes.IndexOf((byte)0x72) < 0) continue;
                            var ilReader = body.GetILReader();

                            string reason = AnalyzeMethodIL(md, ilReader);
                            if (reason == null) continue;

                            if (typeFullName == null) typeFullName = GetTypeDefFullName(md, tdHandle);
                            string methodName = md.GetString(mdef.Name);
                            string paramSig = "";
                            int paramCount = 0;
                            try
                            {
                                var sig = mdef.DecodeSignature(SimpleTypeNameProvider.Instance, null);
                                paramCount = sig.ParameterTypes.Length;
                                paramSig = paramCount == 0 ? "" : String.Join(",", sig.ParameterTypes);
                            }
                            catch { }

                            results.Add(new FlaggedEntry
                            {
                                AssemblySimpleName = asmSimpleName,
                                FullTypeName = typeFullName,
                                MethodName = methodName,
                                ParamSig = paramSig,
                                ParamCount = paramCount,
                                Reason = reason
                            });
                        }
                        catch
                        {
                            // Single malformed method body must not abort scanning remaining methods in the DLL.
                            continue;
                        }
                    }
                }
            }
            return results;
        }

        private static string AnalyzeMethodIL(MetadataReader md, BlobReader il)
        {
            var stack = new List<byte>(16);
            var locals = new Dictionary<int, byte>();
            var branchStacks = new Dictionary<int, byte[]>();
            bool dead = false;

            while (il.RemainingBytes > 0)
            {
                int offset = il.Offset;
                byte[] merged;
                if (branchStacks.TryGetValue(offset, out merged))
                {
                    if (dead || stack.Count != merged.Length)
                    {
                        stack.Clear();
                        for (int i = 0; i < merged.Length; ++i) stack.Add(merged[i]);
                    }
                    else
                    {
                        for (int i = 0; i < merged.Length; ++i) stack[i] = (byte)(stack[i] | merged[i]);
                    }
                    dead = false;
                }

                byte op = il.ReadByte();
                if (op == 0xFE)
                {
                    if (il.RemainingBytes < 1) break;
                    byte op2 = il.ReadByte();
                    switch (op2)
                    {
                        case 0x00: Push(stack, TaintNone); break; // arglist
                        case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: Pop(stack, 2); Push(stack, TaintNone); break; // ceq..clt.un
                        case 0x06: il.Offset += 4; Push(stack, TaintNone); break; // ldftn
                        case 0x07: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // ldvirtftn
                        case 0x09: case 0x0A: il.Offset += 2; Push(stack, TaintNone); break; // ldarg, ldarga
                        case 0x0B: il.Offset += 2; Pop(stack, 1); break; // starg
                        case 0x0C:
                        {
                            int loc = il.ReadUInt16();
                            byte lv;
                            Push(stack, locals.TryGetValue(loc, out lv) ? lv : TaintNone);
                            break;
                        }
                        case 0x0D: il.Offset += 2; Push(stack, TaintNone); break; // ldloca
                        case 0x0E:
                        {
                            int loc = il.ReadUInt16();
                            locals[loc] = PopOne(stack);
                            break;
                        }
                        case 0x0F: Pop(stack, 1); Push(stack, TaintNone); break; // localloc
                        case 0x11: Pop(stack, 1); dead = true; break; // endfilter
                        case 0x12: case 0x19: il.Offset += 1; break; // unaligned., no.
                        case 0x13: case 0x14: case 0x1E: break; // volatile., tail., readonly.
                        case 0x15: il.Offset += 4; Pop(stack, 1); break; // initobj
                        case 0x16: il.Offset += 4; break; // constrained.
                        case 0x17: case 0x18: Pop(stack, 3); break; // cpblk, initblk
                        case 0x1A: stack.Clear(); dead = true; break; // rethrow
                        case 0x1C: il.Offset += 4; Push(stack, TaintNone); break; // sizeof
                        case 0x1D: Pop(stack, 1); Push(stack, TaintNone); break; // refanytype
                        default: return null;
                    }
                    continue;
                }

                switch (op)
                {
                    case 0x00: case 0x01: break; // nop, break
                    case 0x02: case 0x03: case 0x04: case 0x05: Push(stack, TaintNone); break; // ldarg.0..3
                    case 0x06: case 0x07: case 0x08: case 0x09:
                    {
                        byte lv;
                        Push(stack, locals.TryGetValue(op - 0x06, out lv) ? lv : TaintNone);
                        break;
                    }
                    case 0x0A: case 0x0B: case 0x0C: case 0x0D:
                        locals[op - 0x0A] = PopOne(stack);
                        break;
                    case 0x0E: case 0x0F: il.Offset += 1; Push(stack, TaintNone); break; // ldarg.s, ldarga.s
                    case 0x10: il.Offset += 1; Pop(stack, 1); break; // starg.s
                    case 0x11:
                    {
                        int loc = il.ReadByte();
                        byte lv;
                        Push(stack, locals.TryGetValue(loc, out lv) ? lv : TaintNone);
                        break;
                    }
                    case 0x12: il.Offset += 1; Push(stack, TaintNone); break; // ldloca.s
                    case 0x13:
                    {
                        int loc = il.ReadByte();
                        locals[loc] = PopOne(stack);
                        break;
                    }
                    case 0x14: case 0x15: case 0x16: case 0x17: case 0x18: case 0x19:
                    case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:
                        Push(stack, TaintNone);
                        break;
                    case 0x1F: il.Offset += 1; Push(stack, TaintNone); break; // ldc.i4.s
                    case 0x20: case 0x22: il.Offset += 4; Push(stack, TaintNone); break; // ldc.i4, ldc.r4
                    case 0x21: case 0x23: il.Offset += 8; Push(stack, TaintNone); break; // ldc.i8, ldc.r8
                    case 0x25: Push(stack, stack.Count > 0 ? stack[stack.Count - 1] : TaintNone); break; // dup
                    case 0x26: Pop(stack, 1); break; // pop
                    case 0x27: il.Offset += 4; stack.Clear(); dead = true; break; // jmp
                    case 0x28: case 0x6F: case 0x73: // call, callvirt, newobj
                    {
                        int token = il.ReadInt32();
                        string hit = EvaluateCall(md, op, token, stack);
                        if (hit != null) return hit;
                        break;
                    }
                    case 0x29: il.Offset += 4; Pop(stack, 1); break; // calli
                    case 0x2A: stack.Clear(); dead = true; break; // ret
                    case 0x2B: // br.s
                    {
                        int target = il.Offset + 1 + il.ReadSByte();
                        SaveBranchStack(branchStacks, target, stack);
                        stack.Clear();
                        dead = true;
                        break;
                    }
                    case 0x2C: case 0x2D: // brfalse.s, brtrue.s
                    {
                        int target = il.Offset + 1 + il.ReadSByte();
                        Pop(stack, 1);
                        SaveBranchStack(branchStacks, target, stack);
                        break;
                    }
                    case 0x2E: case 0x2F: case 0x30: case 0x31: case 0x32:
                    case 0x33: case 0x34: case 0x35: case 0x36: case 0x37: // bcc.s
                    {
                        int target = il.Offset + 1 + il.ReadSByte();
                        Pop(stack, 2);
                        SaveBranchStack(branchStacks, target, stack);
                        break;
                    }
                    case 0x38: // br
                    {
                        int target = il.Offset + 4 + il.ReadInt32();
                        SaveBranchStack(branchStacks, target, stack);
                        stack.Clear();
                        dead = true;
                        break;
                    }
                    case 0x39: case 0x3A: // brfalse, brtrue
                    {
                        int target = il.Offset + 4 + il.ReadInt32();
                        Pop(stack, 1);
                        SaveBranchStack(branchStacks, target, stack);
                        break;
                    }
                    case 0x3B: case 0x3C: case 0x3D: case 0x3E: case 0x3F:
                    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: // bcc
                    {
                        int target = il.Offset + 4 + il.ReadInt32();
                        Pop(stack, 2);
                        SaveBranchStack(branchStacks, target, stack);
                        break;
                    }
                    case 0x45: // switch
                    {
                        uint count = il.ReadUInt32();
                        int baseOff = il.Offset + (int)(count * 4);
                        Pop(stack, 1);
                        for (uint s = 0; s < count && il.RemainingBytes >= 4; ++s)
                            SaveBranchStack(branchStacks, baseOff + il.ReadInt32(), stack);
                        break;
                    }
                    case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A:
                    case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F: case 0x50: // ldind.*
                        Pop(stack, 1); Push(stack, TaintNone); break;
                    case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: // stind.*
                        Pop(stack, 2); break;
                    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E:
                    case 0x5F: case 0x60: case 0x61: case 0x62: case 0x63: case 0x64: // add..shr.un
                        Pop(stack, 2); Push(stack, TaintNone); break;
                    case 0x65: case 0x66: // neg, not
                    case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D: case 0x6E: // conv.*
                    case 0x76: // conv.r.un
                        Pop(stack, 1); Push(stack, TaintNone); break;
                    case 0x70: il.Offset += 4; Pop(stack, 2); break; // cpobj
                    case 0x71: case 0x74: case 0x75: case 0x79: // ldobj, castclass, isinst, unbox
                        il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break;
                    case 0x72: // ldstr
                    {
                        int token = il.ReadInt32();
                        byte taint = TaintLdstr;
                        try
                        {
                            var ush = MetadataTokens.UserStringHandle(token);
                            string lit = md.GetUserString(ush);
                            if (lit != null && lit.IndexOf("Method unstripping failed", StringComparison.OrdinalIgnoreCase) >= 0)
                                taint = TaintUnstripStr;
                        }
                        catch { }
                        Push(stack, taint);
                        break;
                    }
                    case 0x7A: // throw
                    {
                        byte exTaint = PopOne(stack);
                        if ((exTaint & TaintUnstripEx) != 0) return "unstrip-failed-stub";
                        stack.Clear();
                        dead = true;
                        break;
                    }
                    case 0x7B: case 0x7C: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // ldfld, ldflda
                    case 0x7D: il.Offset += 4; Pop(stack, 2); break; // stfld
                    case 0x7E: case 0x7F: il.Offset += 4; Push(stack, TaintNone); break; // ldsfld, ldsflda
                    case 0x80: il.Offset += 4; Pop(stack, 1); break; // stsfld
                    case 0x81: il.Offset += 4; Pop(stack, 2); break; // stobj
                    case 0x82: case 0x83: case 0x84: case 0x85: case 0x86:
                    case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B: // conv.ovf.*.un
                        Pop(stack, 1); Push(stack, TaintNone); break;
                    case 0x8C: case 0x8D: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // box, newarr
                    case 0x8E: Pop(stack, 1); Push(stack, TaintNone); break; // ldlen
                    case 0x8F: il.Offset += 4; Pop(stack, 2); Push(stack, TaintNone); break; // ldelema
                    case 0x90: case 0x91: case 0x92: case 0x93: case 0x94:
                    case 0x95: case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A: // ldelem.*
                        Pop(stack, 2); Push(stack, TaintNone); break;
                    case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F:
                    case 0xA0: case 0xA1: case 0xA2: // stelem.*
                        Pop(stack, 3); break;
                    case 0xA3: il.Offset += 4; Pop(stack, 2); Push(stack, TaintNone); break; // ldelem
                    case 0xA4: il.Offset += 4; Pop(stack, 3); break; // stelem
                    case 0xA5: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // unbox.any
                    case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7: case 0xB8: case 0xB9:
                    case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: case 0xC0: case 0xC1:
                        Pop(stack, 1); Push(stack, TaintNone); break; // conv.ovf.*
                    case 0xC2: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // refanyval
                    case 0xC3: break; // ckfinite
                    case 0xC6: il.Offset += 4; Pop(stack, 1); Push(stack, TaintNone); break; // mkrefany
                    case 0xD0: il.Offset += 4; Push(stack, TaintNone); break; // ldtoken
                    case 0xD1: case 0xD2: case 0xD3: case 0xD4: case 0xD5:
                    case 0xE0: // conv.u2..conv.i, conv.u
                        Pop(stack, 1); Push(stack, TaintNone); break;
                    case 0xD6: case 0xD7: case 0xD8: case 0xD9: case 0xDA: case 0xDB: // add.ovf..sub.ovf.un
                        Pop(stack, 2); Push(stack, TaintNone); break;
                    case 0xDC: stack.Clear(); dead = true; break; // endfinally
                    case 0xDD: // leave
                    {
                        int target = il.Offset + 4 + il.ReadInt32();
                        stack.Clear();
                        SaveBranchStack(branchStacks, target, stack);
                        dead = true;
                        break;
                    }
                    case 0xDE: // leave.s
                    {
                        int target = il.Offset + 1 + il.ReadSByte();
                        stack.Clear();
                        SaveBranchStack(branchStacks, target, stack);
                        dead = true;
                        break;
                    }
                    case 0xDF: Pop(stack, 2); break; // stind.i
                    default: return null;
                }
            }
            return null;
        }

        private static string EvaluateCall(MetadataReader md, byte op, int token, List<byte> stack)
        {
            EntityHandle handle;
            try { handle = MetadataTokens.EntityHandle(token); }
            catch { return null; }

            if (handle.Kind == HandleKind.MethodSpecification)
                handle = md.GetMethodSpecification((MethodSpecificationHandle)handle).Method;

            MethodSignature<string> sig;
            string ownerType = "";
            try
            {
                if (handle.Kind == HandleKind.MethodDefinition)
                {
                    var mdef = md.GetMethodDefinition((MethodDefinitionHandle)handle);
                    sig = mdef.DecodeSignature(SimpleTypeNameProvider.Instance, null);
                    ownerType = GetTypeDefFullName(md, mdef.GetDeclaringType());
                }
                else if (handle.Kind == HandleKind.MemberReference)
                {
                    var mref = md.GetMemberReference((MemberReferenceHandle)handle);
                    sig = mref.DecodeMethodSignature(SimpleTypeNameProvider.Instance, null);
                    ownerType = GetParentTypeName(md, mref.Parent);
                }
                else return null;
            }
            catch { return null; }

            int paramCount = sig.ParameterTypes.Length;
            bool isNewObj = op == 0x73;
            bool hasThisOnStack = !isNewObj && sig.Header.IsInstance;
            int firstArgIdx = stack.Count - paramCount;
            bool hasUnstripArg = false;

            for (int k = 0; k < paramCount; ++k)
            {
                int slotIdx = firstArgIdx + k;
                byte slotTaint = (slotIdx >= 0 && slotIdx < stack.Count) ? stack[slotIdx] : TaintNone;
                if ((slotTaint & (TaintLdstr | TaintUnstripStr)) != 0)
                {
                    if (String.Equals(sig.ParameterTypes[k], "Il2CppSystem.Object", StringComparison.Ordinal))
                        return "ldstr-il2cpp-obj";
                }
                if ((slotTaint & TaintUnstripStr) != 0)
                    hasUnstripArg = true;
            }

            Pop(stack, paramCount + (hasThisOnStack ? 1 : 0));

            if (isNewObj)
            {
                bool isNotSup = String.Equals(ownerType, "System.NotSupportedException", StringComparison.Ordinal);
                Push(stack, (isNotSup && hasUnstripArg) ? TaintUnstripEx : TaintNone);
            }
            else if (!String.Equals(sig.ReturnType, "System.Void", StringComparison.Ordinal))
            {
                Push(stack, TaintNone);
            }
            return null;
        }

        private static void Push(List<byte> stack, byte val) { stack.Add(val); }

        private static byte PopOne(List<byte> stack)
        {
            if (stack.Count == 0) return TaintNone;
            byte top = stack[stack.Count - 1];
            stack.RemoveAt(stack.Count - 1);
            return top;
        }

        private static void Pop(List<byte> stack, int count)
        {
            if (count <= 0) return;
            if (count >= stack.Count) stack.Clear();
            else stack.RemoveRange(stack.Count - count, count);
        }

        private static void SaveBranchStack(Dictionary<int, byte[]> branchStacks, int targetOffset, List<byte> current)
        {
            if (targetOffset < 0) return;
            byte[] existing;
            if (branchStacks.TryGetValue(targetOffset, out existing) && existing.Length == current.Count)
            {
                for (int i = 0; i < existing.Length; ++i)
                    existing[i] = (byte)(existing[i] | current[i]);
                return;
            }
            branchStacks[targetOffset] = current.ToArray();
        }
#endif
    }
}
