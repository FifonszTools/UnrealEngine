// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Text;
using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealBuildTool
{
	namespace VerseVMBytecode
	{
		internal enum Role
		{
			Use,
			Immediate,  // This means that the operand will be embedded in the bytecode itself.
			UnifyDef,
			ClobberDef,
		}

		internal enum Arity
		{
			Fixed,
			Optional,
			Variadic,
		}

		static class Extensions
		{
			public static string ToCpp(this Role theRole)
			{
				switch (theRole)
				{
					case Role.Use:
						return "EOperandRole::Use";
					case Role.Immediate:
						return "EOperandRole::Immediate";
					case Role.UnifyDef:
						return "EOperandRole::UnifyDef";
					case Role.ClobberDef:
						return "EOperandRole::ClobberDef";
					default:
						break;
				}
				return "#error \"Unknown role.\"";
			}

			public static string DefCppType(this Argument theArg)
			{
				switch (theArg.Role)
				{
					case Role.Use:
						return "FValueOperand";
					case Role.Immediate:
						return $"{theArg.CppTypeName}";
					case Role.UnifyDef:  // fallthrough
					case Role.ClobberDef:
						return "FRegisterIndex";
					default:
						throw new ArgumentException("Unknown role.");
				}
			}

			public static string ToCpp(this bool value)
			{
				return value ? "true" : "false";
			}

			public static IEnumerable<T> Yield<T>(this T item)
			{
				yield return item;
			}
		}

		internal class Argument
		{
			public string Name;
			public Role Role;
			public Arity Arity;

			/// <summary>
			/// If this is an immediate operand, the value will be embedded in the opcode itself.
			/// This should be set to the the string name of the underlying operand native type.
			/// </summary>
			public string CppTypeName;

			public Argument(string inName, Role inRole, Arity inArity, string inCppTypeName)
			{
				Name = inName;
				Role = inRole;
				Arity = inArity;
				CppTypeName = inCppTypeName;
			}
		}

		internal class Constant
		{
			public string Name;
			public string CppType;
			public Arity Arity;
			public string Default;

			/// <summary>
			/// The instruction's inline-cache slot. See Instruction.InlineCache.
			/// </summary>
			public bool IsInlineCache;

			public Constant(string inName, string inCppType, Arity inArity, string inDefault, bool inIsInlineCache = false)
			{
				Name = inName;
				CppType = inCppType;
				Arity = inArity;
				Default = inDefault;
				IsInlineCache = inIsInlineCache;
			}

			public bool IsJump()
			{
				return CppType == "FLabelOffset";
			}

			public string ToCpp()
			{
				return CppType;
			}
		}

		internal class Instruction
		{
			public string Name;
			public List<Argument> Args = [];
			public List<Constant> Consts = [];
			internal bool _capturesIncomingEffectToken = false;
			internal bool _capturesReturnEffectToken = false;
			internal bool _suspends = false;
			internal bool _jumps = false;
			internal bool _yields = false;
			internal string? _uncachedOpcode = null;
			internal string _cacheKind = "";

			public Instruction(string name)
			{
				Name = name;
			}

			public string CppName => $"FOp{Name}";

			public string CppCapturesName => $"F{Name}SuspensionCaptures";

			public Instruction Arg(string inName, Role inRole, Arity inArity, string inCppTypeName)
			{
				Args.Add(new Argument(inName, inRole, inArity, inCppTypeName));
				return this;
			}

			public Instruction Arg(string inName, Role inRole, Arity inArity)
			{
				return Arg(inName, inRole, inArity, "");
			}

			public Instruction Arg(in string inName, in Role inRole)
			{
				return Arg(inName, inRole, Arity.Fixed);
			}

			public Instruction Const(string name, string cppType, Arity inArity, string defaultValue = "")
			{
				Consts.Add(new Constant(name, cppType, inArity, defaultValue));
				return this;
			}

			public Instruction Const(string name, string cppType, string defaultValue = "")
			{
				return Const(name, cppType, Arity.Fixed, defaultValue);
			}

			/// <summary>
			/// The instruction's inline-cache slot. Fills and census write it while other threads read it, so the op field is TSAN_ATOMIC.
			/// Otherwise it is an ordinary constant: captures copy it but never read it.
			/// </summary>
			public Instruction InlineCache(string name, string cppType, string defaultValue = "nullptr")
			{
				Consts.Add(new Constant(name, cppType, Arity.Fixed, defaultValue, true));
				return this;
			}

			/// <summary>
			/// Mark this instruction as a form of an inline-cached instruction.
			/// uncachedOpcode is the base opcode that census and serialization reset it to.
			/// cacheKind is the cache entry kind that this form's hit path accepts, if it has one.
			/// </summary>
			public Instruction Cached(string uncachedOpcode, string cacheKind = "")
			{
				_uncachedOpcode = uncachedOpcode;
				_cacheKind = cacheKind;
				return this;
			}

			public Instruction Jump(string name, Arity inArity)
			{
				_jumps = true;
				return Const(name, "FLabelOffset", inArity);
			}

			public Instruction Jump(string name)
			{
				return Jump(name, Arity.Fixed);
			}

			public Instruction CapturesReturnEffectToken()
			{
				_capturesReturnEffectToken = true;
				return this;
			}

			public Instruction CapturesEffectTokens()
			{
				_capturesIncomingEffectToken = true;
				_capturesReturnEffectToken = true;
				return this;
			}

			public Instruction Suspends()
			{
				_suspends = true;
				return this;
			}

			public Instruction Yields()
			{
				_yields = true;
				return this;
			}
		}
	}
}

namespace UnrealBuildTool
{
	using VerseVMBytecode;

	/// <summary>
	/// Generates bytecode and bytecode helpers for the VerseVM.
	/// </summary>
	public class VerseVMBytecodeGenerator
	{
		readonly List<Instruction> _instructions = [];

		Instruction Inst(string name)
		{
			Instruction i = new(name);
			_instructions.Add(i);
			return i;
		}

		static string Preamble()
		{
			StringBuilder s = new();
			s.Append("// Copyright Epic Games, Inc. All Rights Reserved.\n\n");
			s.Append("// WARNING: This code is autogenerated by VerseVMBytecodeGenerator.cs. Do not edit directly\n\n");
			s.Append("#pragma once\n\n");
			return s.ToString();
		}

		string EmitBytecodeMacroList()
		{
			StringBuilder s = new();
			s.Append(Preamble());

			s.Append("// IWYU pragma: private, include \"VVMBytecodeOps.h\"\n\n");

			s.Append("#define VERSE_ENUM_OPS(v) \\\n");
			foreach (Instruction inst in _instructions)
			{
				s.Append($"    v({inst.Name}) \\\n");
			}
			s.Append('\n');

			return s.ToString();
		}

		string EmitBytecodeAndCaptureDefs()
		{
			StringBuilder s = new();
			s.Append(Preamble());

			s.Append("// IWYU pragma: private, include \"VVMBytecodesAndCaptures.h\"\n");
			s.Append("#include \"VerseVM/VVMSuspension.h\"\n\n");

			s.Append("namespace Verse {\n");

			// Emit bytecode structs.
			foreach (Instruction inst in _instructions)
			{
				s.Append($"struct AUTORTFM_DISABLE {inst.CppName} : public FOp\n");
				s.Append("{\n");

				// Define fields
				foreach (Argument arg in inst.Args)
				{
					switch (arg.Arity)
					{
						case Arity.Fixed:
						case Arity.Optional:
							if (arg.Role == Role.Immediate)
							{
								s.Append($"    TWriteBarrier<{arg.DefCppType()}> {arg.Name};\n");
							}
							else
							{
								s.Append($"    {arg.DefCppType()} {arg.Name};\n");
							}
							break;
						case Arity.Variadic:
							if (arg.Role == Role.Immediate)
							{
								s.Append($"    TOperandRange<TWriteBarrier<{arg.DefCppType()}>> {arg.Name};\n");
							}
							else
							{
								s.Append($"    TOperandRange<{arg.DefCppType()}> {arg.Name};\n");
							}
							break;
					}
				}
				foreach (Constant constant in inst.Consts)
				{
					switch (constant.Arity)
					{
						case Arity.Fixed:
							if (constant.IsInlineCache)
							{
								// Racing fills, census and readers are by design; see Instruction.InlineCache.
								s.Append($"    TSAN_ATOMIC({constant.ToCpp()}) {constant.Name};\n");
							}
							else
							{
								s.Append($"    {constant.ToCpp()} {constant.Name};\n");
							}
							break;
						case Arity.Optional:
							s.Append($"    TOptional<{constant.ToCpp()}> {constant.Name};\n");
							break;
						case Arity.Variadic:
							s.Append($"    TOperandRange<{constant.ToCpp()}> {constant.Name};\n");
							break;
					}
				}
				s.Append('\n');

				s.Append($"    static constexpr EOpcode StaticOpcode = EOpcode::{inst.Name};\n");
				if (inst._uncachedOpcode != null)
				{
					s.Append($"    static constexpr TOptional<EOpcode> UncachedOpcode = EOpcode::{inst._uncachedOpcode};\n");
				}
				if (inst._cacheKind.Length > 0)
				{
					s.Append($"    static constexpr auto CacheKind = {inst._cacheKind};\n");
				}
				s.Append($"    static constexpr bool bHasJumps = {inst._jumps.ToCpp()};\n\n");
				s.Append($"    static constexpr bool bYields = {inst._yields.ToCpp()};\n\n");

				// Constructor
				bool writeBarrier = inst.Args.Any(arg => arg.Role == Role.Immediate && arg.Arity != Arity.Variadic);
				IEnumerable<string> context = writeBarrier ? Extensions.Yield("FAccessContext Context") : [];
				IEnumerable<string> operands = inst.Args.Select(arg =>
				{
					switch (arg.Arity)
					{
						case Arity.Fixed:
						case Arity.Optional:
							if (arg.Role == Role.Immediate)
							{
								if (arg.CppTypeName == "VValue")
								{
									return $"VValue {arg.Name}";
								}
								else if (arg.Arity == Arity.Fixed)
								{
									return $"{arg.DefCppType()}& {arg.Name}";
								}
								else
								{
									return $"{arg.DefCppType()}* {arg.Name}";
								}
							}
							else
							{
								return $"{arg.DefCppType()} {arg.Name}";
							}
						case Arity.Variadic:
							if (arg.Role == Role.Immediate)
							{
								return $"TOperandRange<TWriteBarrier<{arg.DefCppType()}>> {arg.Name}";
							}
							else
							{
								return $"TOperandRange<{arg.DefCppType()}> {arg.Name}";
							}
						default:
							return "UnknownArity";
					}
				});
				IEnumerable<string> constants = inst.Consts.Select(constant =>
				{
					string defaultValue = constant.Default.Length > 0 ? $" = {constant.Default}" : "";
					switch (constant.Arity)
					{
						case Arity.Fixed:
							return $"{constant.ToCpp()} {constant.Name} {defaultValue}";
						case Arity.Optional:
							return $"TOptional<{constant.ToCpp()}> {constant.Name} {defaultValue}";
						case Arity.Variadic:
							return $"TOperandRange<{constant.ToCpp()}> {constant.Name} {defaultValue}";
						default:
							return "UnknownArity";
					}
				});
				s.Append($"    {inst.CppName}({String.Join(", ", context.Concat(operands).Concat(constants))})\n");
				s.Append("        : FOp(StaticOpcode)\n");
				foreach (Argument arg in inst.Args)
				{
					string contextString = (arg.Role == Role.Immediate && arg.Arity != Arity.Variadic) ? "Context, " : "";
					s.Append($"        , {arg.Name}({contextString}{arg.Name})\n");
				}
				foreach (Constant constant in inst.Consts)
				{
					s.Append($"        , {constant.Name}({constant.Name})\n");
				}
				s.Append("    {}\n\n");

				// Reflection methods
				EmitReflectionMethods(s, inst, false);
				s.Append('\n');

				s.Append("    template <typename FunctionType>\n");
				s.Append("    void ForEachJump(FunctionType&& Function)\n");
				s.Append("    {\n");
				foreach (Constant constant in inst.Consts.Where(c => c.IsJump()))
				{
					s.Append($"        Function({constant.Name}, TEXT(\"{constant.Name}\"));\n");
				}
				s.Append("    }\n");

				s.Append("};\n");
				s.Append($"static_assert(alignof({inst.CppName}) == OpAlignment);\n\n");
			}

			// Census and SanitizeOpCodes rewrite a cached form's opcode in place to its uncached opcode, so all such forms must share a layout.
			foreach (Instruction inst in _instructions.Where(i => i._uncachedOpcode != null && i.Name != i._uncachedOpcode))
			{
				string baseName = $"FOp{inst._uncachedOpcode}";
				s.Append($"static_assert(sizeof({inst.CppName}) == sizeof({baseName}) && alignof({inst.CppName}) == alignof({baseName}));\n");
			}
			s.Append('\n');

			// Emit captures structs.
			foreach (Instruction inst in _instructions.Where(i => i._suspends))
			{
				s.Append($"struct AUTORTFM_DISABLE {inst.CppCapturesName} : public FBytecodeSuspensionCaptures\n");
				s.Append("{\n");

				s.Append($"    static constexpr EOpcode StaticOpcode = EOpcode::{inst.Name};\n\n");

				// Generate the fields.
				foreach (Argument arg in inst.Args)
				{
					switch (arg.Arity)
					{
						case Arity.Fixed:
						case Arity.Optional:
							if (arg.Role == Role.Immediate)
							{
								s.Append($"    TWriteBarrier<{arg.DefCppType()}> {arg.Name};\n");
							}
							else
							{
								s.Append($"    TWriteBarrier<VValue> {arg.Name};  \n");
							}
							break;
						case Arity.Variadic:
							if (arg.Role == Role.Immediate)
							{
								s.Append($"    TArray<TWriteBarrier<{arg.DefCppType()}>> {arg.Name};\n");
							}
							else
							{
								s.Append($"    TArray<TWriteBarrier<VValue>> {arg.Name};\n");
							}
							break;
					}
				}
				if (inst._capturesIncomingEffectToken)
				{
					s.Append($"    TWriteBarrier<VValue> IncomingEffectToken;\n");
				}
				if (inst._capturesReturnEffectToken)
				{
					s.Append($"    TWriteBarrier<VValue> ReturnEffectToken;\n");
				}
				foreach (Constant constant in inst.Consts)
				{
					switch (constant.Arity)
					{
						case Arity.Fixed:
							s.Append($"    {constant.ToCpp()} {constant.Name};\n");
							break;
						case Arity.Optional:
							s.Append($"    TOptional<{constant.ToCpp()}> {constant.Name};\n");
							break;
						case Arity.Variadic:
							s.Append($"    TOperandRange<{constant.ToCpp()}> {constant.Name};\n");
							break;
					}
				}
				s.Append('\n');

				// Generate the constructor.
				{
					IEnumerable<string> context = Extensions.Yield("FAccessContext Context");
					IEnumerable<string> operands = inst.Args.Select(arg =>
					{
						switch (arg.Arity)
						{
							case Arity.Fixed:
							case Arity.Optional:
								if (arg.Role == Role.Immediate)
								{
									if (arg.CppTypeName == "VValue")
									{
										return $"VValue {arg.Name}";
									}
									else if (arg.Arity == Arity.Fixed)
									{
										return $"{arg.DefCppType()}& {arg.Name}";
									}
									else
									{
										return $"{arg.DefCppType()}* {arg.Name}";
									}
								}
								else
								{
									return $"VValue {arg.Name}";
								}
							case Arity.Variadic:
								if (arg.Role == Role.Immediate)
								{
									return $"TArray<TWriteBarrier<{arg.DefCppType()}>>&& {arg.Name}";
								}
								else
								{
									return $"TArray<TWriteBarrier<VValue>>&& {arg.Name}";
								}
							default:
								return $"UnknownArity {arg.Name}";
						}
					});
					IEnumerable<string> incomingEffectToken = inst._capturesIncomingEffectToken ? Extensions.Yield("VValue IncomingEffectToken") : [];
					IEnumerable<string> returnEffectToken = inst._capturesReturnEffectToken ? Extensions.Yield("VValue ReturnEffectToken") : [];
					IEnumerable<string> constants = inst.Consts.Select(constant =>
					{
						switch (constant.Arity)
						{
							case Arity.Fixed:
								return $"{constant.ToCpp()} {constant.Name}";
							case Arity.Optional:
								return $"TOptional<{constant.ToCpp()}> {constant.Name}";
							case Arity.Variadic:
								return $"TOperandRange<{constant.ToCpp()}> {constant.Name}";
							default:
								return $"UnknownArity {constant.Name}";
						}
					});
					s.Append($"    {inst.CppCapturesName}({String.Join(", ", context.Concat(operands).Concat(incomingEffectToken).Concat(returnEffectToken).Concat(constants))})\n");
					string prefix = ":";
					foreach (Argument arg in inst.Args)
					{
						switch (arg.Arity)
						{
							case Arity.Fixed:
							case Arity.Optional:
								s.Append($"        {prefix} {arg.Name}(Context, {arg.Name})\n");
								break;
							case Arity.Variadic:
								s.Append($"        {prefix} {arg.Name}(MoveTemp({arg.Name}))\n");
								break;
						}
						prefix = ",";
					}
					if (inst._capturesIncomingEffectToken)
					{
						s.Append($"        {prefix} IncomingEffectToken(Context, IncomingEffectToken)\n");
						prefix = ",";
					}
					if (inst._capturesReturnEffectToken)
					{
						s.Append($"        {prefix} ReturnEffectToken(Context, ReturnEffectToken)\n");
						prefix = ",";
					}
					foreach (Constant constant in inst.Consts)
					{
						s.Append($"        {prefix} {constant.Name}({constant.Name})\n");
						prefix = ",";
					}
					s.Append("    {}\n");
				}
				s.Append('\n');

				// Generate the copy constructor.
				{
					s.Append($"    {inst.CppCapturesName}(FAccessContext Context, const {inst.CppCapturesName}& Other)\n");
					string prefix = ":";
					foreach (Argument arg in inst.Args)
					{
						switch (arg.Arity)
						{
							case Arity.Fixed:
							case Arity.Optional:
								s.Append($"        {prefix} {arg.Name}(Context, Other.{arg.Name}.Get())\n");
								break;
							case Arity.Variadic:
								s.Append($"        {prefix} {arg.Name}(Other.{arg.Name})\n");
								break;
						}
						prefix = ",";
					}
					if (inst._capturesIncomingEffectToken)
					{
						s.Append($"        {prefix} IncomingEffectToken(Context, Other.IncomingEffectToken.Get())\n");
						prefix = ",";
					}
					if (inst._capturesReturnEffectToken)
					{
						s.Append($"        {prefix} ReturnEffectToken(Context, Other.ReturnEffectToken.Get())\n");
						prefix = ",";
					}
					foreach (Constant constant in inst.Consts)
					{
						s.Append($"        {prefix} {constant.Name}(Other.{constant.Name})\n");
						prefix = ",";
					}
					s.Append("    {}\n");
				}
				s.Append('\n');

				EmitReflectionMethods(s, inst, true);
				s.Append("};\n\n");
			}

			// The captures of a cached form must have the same layout as the captures of its base form.
			foreach (Instruction inst in _instructions.Where(i => i._suspends && i._uncachedOpcode != null && i.Name != i._uncachedOpcode))
			{
				string baseName = _instructions.First(i => i.Name == inst._uncachedOpcode).CppCapturesName;
				s.Append($"static_assert(sizeof({inst.CppCapturesName}) == sizeof({baseName}) && alignof({inst.CppCapturesName}) == alignof({baseName}));\n");
			}
			s.Append('\n');

			s.Append("} // namespace Verse\n");

			return s.ToString();
		}

		private static void EmitReflectionMethods(StringBuilder s, Instruction inst, bool isSuspensionCapture)
		{
			s.Append("    template <typename FunctionType>\n");
			s.Append("    void ForEachOperand(FunctionType&& Function)\n");
			s.Append("    {\n");
			foreach (Argument arg in inst.Args)
			{
				s.Append($"        Function({arg.Role.ToCpp()}, {arg.Name}, TEXT(\"{arg.Name}\"));\n");
			}
			if (isSuspensionCapture)
			{
				if (inst._capturesIncomingEffectToken)
				{
					s.Append($"        Function({Role.Use.ToCpp()}, IncomingEffectToken, TEXT(\"IncomingEffectToken\"));\n");
				}
				if (inst._capturesReturnEffectToken)
				{
					s.Append($"        Function({Role.UnifyDef.ToCpp()}, ReturnEffectToken, TEXT(\"ReturnEffectToken\"));\n");
				}
			}
			s.Append("    }\n");
		}

		string EmitMakeCapturesFunctions()
		{
			StringBuilder s = new();
			s.Append(Preamble());

			foreach (Instruction inst in _instructions.Where(i => i._suspends))
			{
				s.Append($"AUTORTFM_DISABLE FORCEINLINE {inst.CppCapturesName} MakeCaptures({inst.CppName}& Op)\n{{\n");

				if (inst._capturesIncomingEffectToken)
				{
					s.Append("    VValue IncomingEffectToken = EffectToken.Get(Context);\n");
					s.Append("    BumpEffectEpoch();\n");
				}
				if (inst._capturesReturnEffectToken)
				{
					s.Append("    VValue ReturnEffectToken = EffectToken.Get(Context);\n");
				}
				foreach (Argument arg in inst.Args.Where(a => a.Arity == Arity.Variadic))
				{
					if (arg.Role == Role.Immediate)
					{
						s.Append($"    TArray<TWriteBarrier<{arg.DefCppType()}>> Array{arg.Name};\n");
						s.Append($"    for (auto& CurrentValue : GetOperands(Op.{arg.Name}))\n");
						s.Append($"    {{\n");
						if (arg.CppTypeName == "VValue")
						{
							s.Append($"        Array{arg.Name}.Add({{Context, CurrentValue.Get()}});\n");
						}
						else
						{
							s.Append($"        Array{arg.Name}.Add({{Context, *CurrentValue}});\n");
						}
						s.Append($"    }}\n");
					}
					else
					{
						s.Append($"    TArray<TWriteBarrier<VValue>> Array{arg.Name};\n");
						s.Append($"    for (auto& CurrentValue : GetOperands(Op.{arg.Name}))\n");
						s.Append($"    {{\n");
						s.Append($"        Array{arg.Name}.Add({{Context, GetOperand(CurrentValue)}});\n");
						s.Append($"    }}\n");
					}
				}
				// Save Use operands before writing a placeholder to ClobberDef operands.
				foreach (Argument arg in inst.Args.Where(a => a.Arity != Arity.Variadic && a.Role != Role.Immediate && a.Role != Role.ClobberDef))
				{
					s.Append($"    VValue Captured{arg.Name} = GetOperand(Op.{arg.Name});\n");
				}
				foreach (Argument arg in inst.Args.Where(a => a.Arity != Arity.Variadic && a.Role == Role.ClobberDef))
				{
					s.Append($"    VValue Captured{arg.Name} = MakeClobberedDestCapture(_FailureContext->Trail, Op.{arg.Name});\n");
				}
				s.Append($"    return {inst.CppCapturesName}(Context");
				foreach (Argument arg in inst.Args)
				{
					switch (arg.Arity)
					{
						case Arity.Fixed:
						case Arity.Optional:
							if (arg.Role == Role.Immediate)
							{
								if (arg.CppTypeName == "VValue")
								{
									s.Append($", Op.{arg.Name}.Get()");
								}
								else if (arg.Arity == Arity.Fixed)
								{
									s.Append($", *Op.{arg.Name}");
								}
								else
								{
									s.Append($", Op.{arg.Name}.Get()");
								}
							}
							else
							{
								s.Append($", Captured{arg.Name}");
							}
							break;
						case Arity.Variadic:
							s.Append($", MoveTemp(Array{arg.Name})");
							break;
					}
				}
				if (inst._capturesIncomingEffectToken)
				{
					s.Append(", IncomingEffectToken");
				}
				if (inst._capturesReturnEffectToken)
				{
					s.Append(", ReturnEffectToken");
				}
				foreach (Constant constant in inst.Consts)
				{
					s.Append($", Op.{constant.Name}");
				}
				s.Append(");\n");

				s.Append("}\n\n");
			}

			return s.ToString();
		}

		string EmitCaptureSwitch()
		{
			StringBuilder s = new();
			s.Append(Preamble());

			s.Append("// IWYU pragma: private, include \"VVMCaptureSwitch.h\"\n\n");

			s.Append("namespace Verse {\n");
			s.Append("template <typename TFunc>\n");
			s.Append("void VBytecodeSuspension::CaptureSwitch(const TFunc& Func)\n");
			s.Append("{\n");
			s.Append("    switch (Opcode)\n");
			s.Append("    {\n");
			foreach (Instruction inst in _instructions.Where(i => i._suspends))
			{
				s.Append($"        case EOpcode::{inst.Name}:\n");
				s.Append("        {\n");
				s.Append($"            Func(GetCaptures<{inst.CppCapturesName}>());\n");
				s.Append("            break;\n");
				s.Append("        }\n");
			}
			s.Append("        default:\n");
			s.Append("        {\n");
			s.Append("            V_DIE(\"Opcode doesn't have a captures\");\n");
			s.Append("            break;\n");
			s.Append("        }\n");
			s.Append("    }\n");
			s.Append("}\n");
			s.Append("} // namespace Verse\n");

			return s.ToString();
		}

		VerseVMBytecodeGenerator(ILogger logger, DirectoryReference genDirectory)
		{
			DefineOps();

			Action<string, Func<string>> genFile = (fileName, method) =>
			{
				FileReference file = FileReference.Combine(genDirectory, fileName);
				bool written = FileReference.WriteAllTextIfDifferent(file, method());
				logger.LogDebug("\tWriting out generated header file. Changed:{Changed} Path:'{Path}'", written, file);
			};

			genFile("VVMBytecodeOps.gen.h", EmitBytecodeMacroList);
			genFile("VVMBytecodesAndCaptures.gen.h", EmitBytecodeAndCaptureDefs);
			genFile("VVMMakeCapturesFuncs.gen.h", EmitMakeCapturesFunctions);
			genFile("VVMCaptureSwitch.gen.h", EmitCaptureSwitch);
		}

		/// <summary>
		/// Entrypoint to generate the bytecode. Generated code will go in Directory.
		/// </summary>
		public static void Generate(ILogger logger, DirectoryReference directory)
		{
			logger.LogDebug("VerseVMBytecodeGenerator.Generate, generating CPP headers in: '{OutputDirectory}'", directory);
			_ = new VerseVMBytecodeGenerator(logger, directory);
		}

		void DefineOps()
		{
			string[] binOps =
			[
				"Add", "Sub", "Mul", "Div", "Mod"
			];
			foreach (string op in binOps)
			{
				Inst(op)
					.Arg("Dest", Role.ClobberDef)
					.Arg("LeftSource", Role.Use)
					.Arg("RightSource", Role.Use)
					.Suspends();
			}

			Inst("CanFastAppendToArrayFastFail")
				.Arg("LeniencyIndicator", Role.UnifyDef)
				.Arg("Ref", Role.Use)
				.Arg("MaybeMutableArray", Role.Use)
				.Jump("OnFailure")
				.Suspends();

			Inst("FastAppendToArray")
				.Arg("LeftSource", Role.Use)
				.Arg("RightSource", Role.Use)
				.CapturesReturnEffectToken()
				.Suspends();

			Inst("MutableAdd")
				.Arg("Dest", Role.ClobberDef)
				.Arg("LeftSource", Role.Use)
				.Arg("RightSource", Role.Use)
				.Suspends();

			string[] unaryOps =
			[
				"Neg",
				"Query"
			];
			foreach (string op in unaryOps)
			{
				Inst(op)
					.Arg("Dest", Role.ClobberDef)
					.Arg("Source", Role.Use)
					.Suspends();
			}

			Inst("Err");
			Inst("Tracepoint")
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString");  // Essentially a no-op but allows for inserting debug markers in the bytecode.

			Inst("Move")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Source", Role.Use);

			Inst("Unify")
				.Arg("Left", Role.Use)
				.Arg("Right", Role.Use);
			Inst("UnifyNonComparable")
				.Arg("Left", Role.Use)
				.Arg("Right", Role.Use);

			// Reset and ResetNonTrailed must have identical layout.  See
			// AnalyzeAndTransformResets.
			Inst("Reset")
				.Arg("Dest", Role.ClobberDef)
				.Const("LiveRange", "BytecodeAnalysis::FLiveRange", "{}");
			Inst("ResetNonTrailed")
				.Arg("Dest", Role.ClobberDef)
				.Const("LiveRange", "BytecodeAnalysis::FLiveRange", "{}");

			Inst("Jump")
				.Jump("JumpOffset");

			Inst("JumpIfInitialized")
				.Arg("Source", Role.Use)
				.Jump("JumpOffset");

			Inst("Switch")
				.Arg("Which", Role.Use)
				.Jump("JumpOffsets", Arity.Variadic);

			string[] fastFailBinaryOps = [
				"LtFastFail",
				"LteFastFail",
				"GtFastFail",
				"GteFastFail",
				"EqFastFail",
				"NeqFastFail",
			];
			foreach (string op in fastFailBinaryOps)
			{
				Inst(op)
					.Arg("Dest", Role.ClobberDef)
					.Arg("LeniencyIndicator", Role.UnifyDef)
					.Arg("Lhs", Role.Use)
					.Arg("Rhs", Role.Use)
					.Jump("OnFailure")
					.Suspends();
			}

			Inst("ArrayIndexFastFail")
				.Arg("Dest", Role.ClobberDef)
				.Arg("LeniencyIndicator", Role.UnifyDef)
				.Arg("Array", Role.Use)
				.Arg("Index", Role.Use)
				.Jump("OnFailure")
				.Suspends();

			Inst("TypeCastFastFail")
				.Arg("Dest", Role.ClobberDef)
				.Arg("LeniencyIndicator", Role.UnifyDef)
				.Arg("Type", Role.Use)
				.Arg("Value", Role.Use)
				.Jump("OnFailure")
				.Suspends();

			Inst("QueryFastFail")
				.Arg("Dest", Role.ClobberDef)
				.Arg("LeniencyIndicator", Role.UnifyDef)
				.Arg("Source", Role.Use)
				.Jump("OnFailure")
				.Suspends();

			Inst("EndFastFailureContext")
				.Arg("Dest", Role.ClobberDef, Arity.Optional)
				.Arg("OuterLeniencyIndicator", Role.UnifyDef)
				.Arg("LeniencyIndicator", Role.Use)
				.Jump("OnDone");

			// These labels are needed for lenient execution.
			// On success, EndFailureContext falls through.
			// On failure, it jumps to OnFailure.
			// When there are still unresolved suspensions in this failure context,
			// we jump to "Done" to continue lenient execution.
			Inst("BeginFailureContext")
				.Jump("OnFailure")
				.Const("Id", "FFailureContextId");
			Inst("EndFailureContext")
				.Arg("Dest", Role.ClobberDef, Arity.Optional)
				.Jump("Done")
				.Const("Id", "FFailureContextId");

			// Exits a failure context's then/else branch.
			// Jumps to Done unless the failure context finished leniently.
			Inst("EndBranch")
				.Arg("Dest", Role.ClobberDef, Arity.Optional)
				.Arg("Source", Role.Use, Arity.Optional)
				.Jump("Done");

			Inst("SelfTask")
				.Arg("Dest", Role.ClobberDef);

			Inst("BeginTask")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Parent", Role.Use)
				.Const("bAddToTaskGroup", "bool")
				.Jump("OnYield");
			Inst("CallTask")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Parent", Role.Use)
				.Arg("Callee", Role.Use)
				.Arg("Arguments", Role.Use, Arity.Variadic);
			Inst("EndTask")
				.Arg("Write", Role.ClobberDef, Arity.Optional)
				.Arg("Switch", Role.ClobberDef, Arity.Optional)
				.Arg("Value", Role.Use)
				.Arg("Which", Role.Use)
				.Arg("Signal", Role.Use, Arity.Optional)
				.Yields();

			Inst("BeginAwait")
				.CapturesReturnEffectToken()
				.Suspends();
			Inst("AwaitSuccess")
				.CapturesReturnEffectToken()
				.Suspends()
				.Const("bArmAndFail", "bool");
			Inst("EndAwait")
				.CapturesReturnEffectToken()
				.Suspends();

			Inst("BeginBatch")
				.CapturesReturnEffectToken()
				.Suspends();
			Inst("EndBatch")
				.CapturesReturnEffectToken()
				.Suspends();

			Inst("Yield")
				.Jump("ResumeOffset")
				.Yields();

			Inst("NewSemaphore")
				.Arg("Dest", Role.ClobberDef);
			Inst("WaitSemaphore")
				.Arg("Source", Role.Use)
				.Const("Count", "int32")
				.Yields();

			Inst("Call")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Callee", Role.Use)
				.Arg("Arguments", Role.Use, Arity.Variadic)
				.Arg("NamedArguments", Role.Immediate, Arity.Variadic, "VUniqueString")
				.Arg("NamedArgumentValues", Role.Use, Arity.Variadic)
				.Const("bCalleeYields", "bool", "true")
				.CapturesEffectTokens()
				.Suspends();

			Inst("CallWithSelf")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Callee", Role.Use)
				.Arg("Self", Role.Use)
				.Arg("Arguments", Role.Use, Arity.Variadic)
				.Arg("NamedArguments", Role.Immediate, Arity.Variadic, "VUniqueString")
				.Arg("NamedArgumentValues", Role.Use, Arity.Variadic)
				.Const("bCalleeYields", "bool")
				.CapturesEffectTokens()
				.Suspends();

			Inst("Return")
				.Arg("Value", Role.Use);
			Inst("ReturnTrailed")
				.Arg("Value", Role.Use);
			Inst("ResumeUnwind");

			Inst("NewRef")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Domain", Role.Use, Arity.Optional);
			Inst("NewPersistentOrSessionWeakMapRef")
				.Arg("Dest", Role.ClobberDef);

			Inst("RefGet")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Ref", Role.Use)
				.CapturesReturnEffectToken()
				.Suspends();

			Inst("RefSet")
				.Arg("Ref", Role.Use)
				.Arg("Value", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("RefSetLive")
				.Arg("Ref", Role.Use)
				.Arg("Value", Role.Use)
				.Arg("Task", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("RefCallDomain")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Ref", Role.Use)
				.Arg("Argument", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("Freeze")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Value", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("FreezeIfAccessor")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Value", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("Melt")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Value", Role.Use)
				.Suspends();

			Inst("Length")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Container", Role.Use)
				.Suspends();

			Inst("LengthWithEffects")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Container", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("CallSet")
				.Arg("Container", Role.Use)
				.Arg("Index", Role.Use)
				.Arg("ValueToSet", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("CallSetLive")
				.Arg("Container", Role.Use)
				.Arg("Index", Role.Use)
				.Arg("ValueToSet", Role.Use)
				.Arg("Task", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			// Removes the key Index from the map Container and wakes tasks that read it (`set M[K] : false`)
			Inst("CallRemove")
				.Arg("Container", Role.Use)
				.Arg("Index", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("NewArray")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Values", Role.Use, Arity.Variadic)
				.Suspends();

			Inst("NewMutableArray")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Values", Role.Use, Arity.Variadic)
				.Suspends();

			Inst("NewMutableArrayWithCapacity")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Size", Role.Use)
				.Suspends();

			// This is used by for loops to populate their resulting array.
			Inst("ArrayAdd")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Container", Role.Use)
				.Arg("ValueToAdd", Role.Use)
				.Const("bTransactional", "bool")
				.Suspends();

			// This in place converts a VMutableArray into a VArray.
			// This can get away with being non-transactional because we
			// call it on data structures before they become observable
			// to user code.
			Inst("InPlaceMakeImmutable")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Container", Role.Use)
				.Suspends();

			Inst("NewOption")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Value", Role.Use)
				.Suspends();

			Inst("NewUnionVariant")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Tag", Role.Use)
				.Arg("Payload", Role.Use)
				.Suspends();

			Inst("GetUnionVariantPayload")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Source", Role.Use)
				.Suspends();

			Inst("GetUnionVariantTag")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Source", Role.Use)
				.Suspends();

			Inst("NewMap")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Keys", Role.Use, Arity.Variadic)
				.Arg("Values", Role.Use, Arity.Variadic)
				.Suspends();

			Inst("MapKey")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Map", Role.Use)
				.Arg("Index", Role.Use)
				.Suspends();

			Inst("MapValue")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Map", Role.Use)
				.Arg("Index", Role.Use)
				.Suspends();

			Inst("NewClass")
				.Arg("ClassDest", Role.ClobberDef)
				.Arg("ScopeDest", Role.ClobberDef)
				.Arg("ArchetypeDest", Role.ClobberDef)
				.Arg("ConstructorDest", Role.ClobberDef)
				.Arg("BlocksDest", Role.ClobberDef)
				.Arg("Package", Role.Immediate, Arity.Fixed, "VPackage")
				.Arg("RelativePath", Role.Immediate, Arity.Fixed, "VArray")
				.Arg("ClassName", Role.Immediate, Arity.Fixed, "VArray")
				.Arg("AttributeIndices", Role.Immediate, Arity.Variadic, "VValue")
				.Arg("Attributes", Role.Use, Arity.Variadic)
				.Arg("ImportStruct", Role.Immediate, Arity.Optional, "VValue")
				.Const("bNativeBound", "bool")
				.Const("ClassKind", "VClass::EKind")
				.Const("Flags", "VClass::EFlags")
				.Const("ExtraFlags", "VClass::EExtraFlags")
				.Arg("Inherited", Role.Use, Arity.Variadic)
				.Arg("Archetype", Role.Immediate, Arity.Fixed, "VArchetype")
				// This is the `VProcedure` that actually contains the bytecode for creating/initializing the class fields.
				.Arg("ConstructorBody", Role.Immediate, Arity.Optional, "VProcedure")
				.Arg("Blocks", Role.Immediate, Arity.Optional, "VProcedure")
				.Suspends();

			Inst("BindNativeClass")
				.Arg("Class", Role.Use)
				.Const("bImported", "bool")
				.Suspends();
			Inst("ConstructNativeDefaultObject")
				.Arg("Class", Role.Use);
			Inst("LoadImport")
				.Arg("Class", Role.Use)
				.Arg("ImportPath", Role.Use)
				.Yields();
			Inst("JumpIfDefaultSubObject")
				.Arg("Object", Role.Use)
				.Jump("OnDefaultSubObject");
			Inst("BeginModule")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Package", Role.Use)
				.Arg("ModuleName", Role.Immediate, Arity.Fixed, "VUniqueString");
			Inst("EndModule")
				.Arg("Module", Role.Use);
			Inst("EndModuleData")
				.Arg("FieldName", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("Value", Role.Use)
				.Suspends();

			string[] newObjectOps = ["NewObject", "NewObjectICClass"];
			foreach (string op in newObjectOps)
			{
				Inst(op)
					.Cached("NewObject")
					.Arg("Dest", Role.ClobberDef)
					.Arg("Archetype", Role.Use)
					.Arg("Class", Role.Use)
					.InlineCache("CachedEmergentType", "VEmergentType*")
					.CapturesEffectTokens()
					.Suspends();
			}

			// Each LoadField form, its base opcode, and the cache entry kind its hit path accepts.
			(string, string, string)[] loadFieldOps =
			[
				("LoadField", "LoadField", ""),
				("LoadFieldICOffset", "LoadField", "Offset"),
				("LoadFieldICConstant", "LoadField", "ConstantValue"),
				("LoadFieldICFunction", "LoadField", "ConstantFunction"),
				("LoadFieldICNativeFunction", "LoadField", ""),
				("LoadFieldICAccessor", "LoadField", "Accessor"),
				("LoadFieldForCall", "LoadFieldForCall", ""),
				("LoadFieldForCallICFunction", "LoadFieldForCall", "Method"),
			];
			foreach ((string op, string uncachedOp, string kind) in loadFieldOps)
			{
				Inst(op)
					.Cached(uncachedOp, kind.Length > 0 ? $"FLoadFieldCacheCase::EKind::{kind}" : "")
					.Arg("Dest", Role.ClobberDef)
					.Arg("Object", Role.Use)
					.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
					.InlineCache("Cache", "const VLoadFieldCacheEntry*")
					.Suspends();
			}

			Inst("LoadFieldFromSuper")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Scope", Role.Use)
				.Arg("Self", Role.Use)
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Suspends();

			// Creates a field on an object, or fails if it already exists.
			// Threads through an effect-like token to ensure archetype and subclass CreateFields run before superclass CreateFields.
			string[] createFieldOps = ["CreateField", "CreateFieldICValueObjectConstant", "CreateFieldICValueObjectField", "CreateFieldICNativeStruct", "CreateFieldICUObject"];
			foreach (string op in createFieldOps)
			{
				Inst(op)
					.Cached("CreateField")
					.Arg("LeniencyIndicator", Role.UnifyDef)
					.Arg("Token", Role.Use)
					.Arg("Object", Role.Use)
					.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
					.CapturesReturnEffectToken()
					.Jump("OnFailure")
					.InlineCache("Cache", "const VCreateFieldCacheEntry*")
					.Suspends();
			}
			Inst("UnifyField")
				.Arg("Object", Role.Use)
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("Value", Role.Use)
				.CapturesReturnEffectToken()
				.Suspends();
			Inst("InitializeVar")
				.Arg("TokenDest", Role.ClobberDef)
				.Arg("Token", Role.Use)
				.Arg("Object", Role.Use)
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("Value", Role.Use)
				.Arg("ValueDomain", Role.Use, Arity.Optional)
				.Const("bCheckIfVariableAllocationIsAllowed", "bool")
				.CapturesEffectTokens()
				.Suspends();

			Inst("SetField")
				.Arg("Object", Role.Use)
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("Value", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("SetFieldLive")
				.Arg("Object", Role.Use)
				.Arg("Name", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("Value", Role.Use)
				.Arg("Task", Role.Use)
				.CapturesEffectTokens()
				.Suspends();

			Inst("UnifyNativeObject")
				.Arg("Token", Role.Use)
				.Arg("Object", Role.Use)
				.CapturesEffectTokens()
				.Suspends();
			Inst("UnwrapNativeConstructorWrapper")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Object", Role.Use)
				.Suspends();
			Inst("InitializerSelf")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Object", Role.Use)
				.Suspends();

			Inst("NewScope")
				.Arg("Dest", Role.ClobberDef)
				.Arg("ParentScope", Role.Use)
				.Arg("Captures", Role.Use, Arity.Variadic)
				.Suspends();

			Inst("NewFunction")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Procedure", Role.Use)
				.Arg("Self", Role.Use)
				.Arg("ParentScope", Role.Use)
				.Suspends();

			Inst("LoadParentScope")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Scope", Role.Use)
				.Suspends();

			Inst("LoadCapture")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Scope", Role.Use)
				.Const("Index", "uint32")
				.Suspends();

			Inst("BeginProfileBlock")
				.Arg("Dest", Role.ClobberDef)
				.Suspends();
			Inst("EndProfileBlock")
				.Arg("WallTimeStart", Role.Use)
				.Arg("UserTag", Role.Use)
				// Locus Info
				.Arg("SnippetPath", Role.Immediate, Arity.Fixed, "VUniqueString")
				.Arg("BeginRow", Role.Use)
				.Arg("BeginColumn", Role.Use)
				.Arg("EndRow", Role.Use)
				.Arg("EndColumn", Role.Use)
				.Suspends();
			Inst("LoadConstructor")
				.Arg("Dest", Role.ClobberDef)
				.Arg("Class", Role.Use)
				.Suspends();

			string[] comparisonOps =
			[
				"Neq", "Lt", "Lte", "Gt", "Gte"
			];
			foreach (string op in comparisonOps)
			{
				Inst(op)
					.Arg("Dest", Role.ClobberDef)
					.Arg("LeftSource", Role.Use)
					.Arg("RightSource", Role.Use)
					.Suspends();
			}
		}
	}
}
