// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The internals of the UMSL compiler: the types, symbols and scopes of the language, its builtins and its lexer. They
// are shared by UMSLCompiler.cpp (the parser), UMSLBuiltins.cpp (the builtins of the language) and UMSLCompletion.cpp
// (the vocabulary of the language and the completion of code).

#pragma once

#include "Materials/UMSLCompiler.h"

#if WITH_EDITOR
#include "Materials/Translation/MaterialEmitter.h"
#include "Materials/UMSLCodeUsage.h"
#include "MIR/MIREmitter.h"
#include "MIR/MIRUserData.h"
#include "MIR/MIRUtils.h"
#include "MIR/MIRValues.h"
#include "Misc/MemStack.h"
#include "Misc/Optional.h"
#include "Misc/StringBuilder.h"

#include <type_traits>

// A value of an enum: its name and its value, of the type of the enum.
struct FUMSLEnumValue
{
	FString Name;
	double Value = 0.0;
};

namespace UE::UMSL::Private
{
	struct FTypeSymbol;
}

// An enum, e.g. ESpace with ESpace::Tangent: a scalar type, int or float, whose values are named. Enums only exist in UMSL:
// their values are MIR constants of their type, and the parser checks that the code only compares the values of an enum
// with each other, and converts them explicitly, e.g. int(ESpace::Tangent).
struct FUMSLEnum
{
	FString Name;
	MIR::EScalarKind ScalarKind = MIR::EScalarKind::Integer;
	TArray<FUMSLEnumValue, TInlineAllocator<8>> Values;

	// The type the enum is declared as, which knows the scope it is in, e.g. UE; null until it is declared (see
	// DeclareType). Mutable, as declaring a builtin enum leaves it as it is.
	mutable const UE::UMSL::Private::FTypeSymbol* Symbol = nullptr;

	// How the code names the enum, qualified by the scopes it is in, e.g. "UE::ESpace".
	FString GetSpelling() const;

	MIR::FType GetType() const
	{
		return MIR::FType::MakeScalar(ScalarKind);
	}

	// How the code spells the type of the enum, e.g. "int".
	const TCHAR* GetTypeSpelling() const
	{
		return ScalarKind == MIR::EScalarKind::Float ? TEXT("float") : TEXT("int");
	}

	// The value named ValueName, null if none.
	const FUMSLEnumValue* FindValue(FStringView ValueName) const
	{
		return Values.FindByPredicate([ValueName](const FUMSLEnumValue& Value) { return ValueName.Equals(Value.Name, ESearchCase::CaseSensitive); });
	}

	// The value whose value is Number, null if none.
	const FUMSLEnumValue* FindValueOf(double Number) const
	{
		return Values.FindByPredicate([Number](const FUMSLEnumValue& Value) { return Value.Value == Number; });
	}

	// How the code spells Value, e.g. "UE::ESpace::Tangent".
	FString SpellValue(const FUMSLEnumValue& Value) const
	{
		return FString::Printf(TEXT("%s::%s"), *GetSpelling(), *Value.Name);
	}

	// The names of the values, e.g. "Tangent, Local, World".
	FString JoinValueNames() const
	{
		FString Names;
		for (const FUMSLEnumValue& Value : Values)
		{
			Names += Names.IsEmpty() ? TEXT("") : TEXT(", ");
			Names += Value.Name;
		}
		return Names;
	}

	MIR::FValueRef EmitValue(FMaterialEmitter& Em, const FUMSLEnumValue& Value) const
	{
		return ScalarKind == MIR::EScalarKind::Float ? Em.ConstantFloat(static_cast<MIR::TFloat>(Value.Value)) : Em.ConstantInt(static_cast<MIR::TInteger>(Value.Value));
	}
};

struct FUMSLFunction;

// The arguments of a call, one per parameter of the signature of the function, checked against it and converted to the
// types of the parameters; an omitted argument is its default. A string argument is a string constant (see
// MIR::FValue::TryGetConstantString).
using FUMSLArguments = TConstArrayView<MIR::FValueRef>;

// Emits a value: the value of a call of a function from its arguments, or the default of an omitted argument from the
// arguments before it. Returns null, or the poison value of an error (see MIR::FEmitter::Error), on error. Make one with
// MakeUMSLValueProvider.
using TUMSLValueProvider = TFunction<MIR::FValueRef(FMaterialEmitter& Em, FUMSLArguments Arguments)>;

// Makes the provider calling Callable. Callable captures at most 16 bytes, so that the provider stores it inline and never
// allocates; capture a pointer to larger state.
template <typename TCallable>
TUMSLValueProvider MakeUMSLValueProvider(TCallable&& Callable)
{
	using FCallable = std::decay_t<TCallable>;
	static_assert(sizeof(FCallable) <= 16 && alignof(FCallable) <= 8, "A UMSL value provider must capture at most 16 bytes, aligned to 8 at most, to never allocate.");
	return TUMSLValueProvider(Forward<TCallable>(Callable));
}

// A parameter of a function (see FUMSLFunctionSignature).
struct FUMSLParam
{
	FStringView Name;

	// The type the argument is converted to, and the enum it is a value of. A parameter of any type takes any value but a
	// value of an enum (see bKeepsEnum), as is, e.g. an operand whose type MIR checks where it is used.
	FUMSLType Type;

	// Whether the argument must be a constant, e.g. an index, or a value choosing the code to emit: a constant or a
	// composite of constant values at any depth, of any primitive or aggregate type.
	bool bConstant = false;

	// The default of an omitted argument, emitted from the arguments before it and cast to the type. Set, it makes the
	// parameter optional, the following ones too. DefaultSpelling shows it in signatures, e.g. "UE::PixelNormalWS"; an
	// optional parameter without one is shown between brackets, e.g. when its default is null, which the function replaces.
	TUMSLValueProvider Default;
	FString DefaultSpelling;

	// Where the builtin the default reads is, if it names one (see DefaultsToValue); null otherwise.
	const FUMSLFunction* const* DefaultFunction = nullptr;

	// Whether a parameter of any type takes a value of an enum too, which it keeps: an 'auto' parameter of a function the
	// code declares, whose body compares it with the values of its enum. Those of the builtins take none.
	bool bKeepsEnum = false;

	// Whether the argument may be omitted.
	bool IsOptional() const { return static_cast<bool>(Default); }

	// A parameter of any type.
	static FUMSLParam Any(FStringView InName) { return { .Name = InName }; }

	// A parameter of type InType.
	static FUMSLParam Of(FStringView InName, FUMSLType InType) { return { .Name = InName, .Type = InType }; }

	// A parameter taking a value of InEnum.
	static FUMSLParam OfEnum(FStringView InName, const FUMSLEnum& InEnum);

	FUMSLParam Const() const { FUMSLParam Param = *this; Param.bConstant = true; return Param; }

	// Optional, defaulting to what Callable emits (see MakeUMSLValueProvider), spelled Spelling in signatures.
	template <typename TCallable>
	FUMSLParam DefaultsWith(TCallable&& Callable, FString Spelling = {}) const
	{
		FUMSLParam Param = *this;
		Param.Default = MakeUMSLValueProvider(Forward<TCallable>(Callable));
		Param.DefaultSpelling = MoveTemp(Spelling);
		return Param;
	}

	// Optional, defaulting to null, which the function replaces.
	FUMSLParam Optional() const;

	// Optional, defaulting to Number, spelled by the value of the enum of the parameter for one.
	FUMSLParam DefaultsTo(double Number) const;

	// Optional, defaulting to the builtin value named Value, qualified, e.g. UE::PixelNormalWS, or to the call of a builtin
	// with its defaults, e.g. UE::Position(). The builtin is resolved once.
	FUMSLParam DefaultsToValue(FStringView Value) const;
};

// What a function returns and takes. The parser checks the calls against it: the number of their arguments, their enums
// and that the constant ones are, and converts each argument to the type of its parameter but for parameters of any type.
struct FUMSLFunctionSignature
{
	// The type of the value, e.g. for its declaration; any if it depends on the arguments. ReturnTypeName spells it instead if
	// set, e.g. a struct only the object sampled knows.
	FUMSLType ReturnType;
	FStringView ReturnTypeName;

	// The parameters, the optional ones last.
	TArray<FUMSLParam> Params;
};

// How the code calls a function.
enum class EUMSLFunctionKind : uint8
{
	// Called with parentheses, e.g. BlackBody(X).
	Function,

	// Read without parentheses, e.g. GameTime. Its signature has no parameters.
	Value,

	// Called on an object, e.g. Sample in Tex.Sample(UV). The first parameter is the object, which the call doesn't list.
	Method,

	// Read on an object without parentheses, e.g. Count in Decals.Count. Its only parameter is the object.
	Property,
};

// A function the code calls: a builtin function or value, or a method of an object. A name has a single one: there are no
// overloads.
struct FUMSLFunction
{
	FStringView Name;
	const FUMSLFunctionSignature* Signature = nullptr;

	// Emits the value of a call from its arguments (see FUMSLArguments).
	TUMSLValueProvider Emit;

	EUMSLFunctionKind Kind = EUMSLFunctionKind::Function;

	// What the function reads that a material must know before the code is translated (see GetUMSLCodeUsage).
	EUMSLBuiltinUsage Usage = EUMSLBuiltinUsage::None;

	// Whether a method returns a sample of its object, whose components keep the names the host gives the channels of the
	// object (see FUMSLHostValue::Channels).
	bool bSamplesChannels = false;
};

namespace UE::UMSL::Private
{

// Packs a 2- or 3-character operator into an int32 constant, e.g. CharToken("+="), CharToken("<<="). Replaces
// multi-character character literals ('+=') which trigger -Wmultichar on Clang/GCC.
template <SIZE_T N>
constexpr int32 CharToken(const char (&Op)[N])
{
	static_assert(N == 3 || N == 4, "An operator has 2 or 3 characters.");
	return N == 3 ? (int32(Op[0]) << 8) | int32(Op[1]) : (int32(Op[0]) << 16) | (int32(Op[1]) << 8) | int32(Op[2]);
}

using FValueRef = MIR::FValueRef;
using MIR::FErrorContextScope;

// Case-sensitive key funcs for FStringView-keyed maps (UMSL identifiers match exactly, like C/HLSL).
template <typename TValue>
struct TStringViewCaseSensitiveKeyFuncs : BaseKeyFuncs<TPair<FStringView, TValue>, FStringView, false>
{
	static FStringView GetSetKey(const TPair<FStringView, TValue>& Element) { return Element.Key; }
	static bool Matches(FStringView A, FStringView B) { return A.Equals(B, ESearchCase::CaseSensitive); }
	static uint32 GetKeyHash(FStringView Key) { return FCrc::MemCrc32(Key.GetData(), Key.Len() * sizeof(TCHAR)); }
};

// Whether the type is an opaque object (e.g. a texture): bound as-is (not castable) and with no default value.
inline bool IsObjectType(MIR::FType Type)
{
	return !Type.IsPrimitive() && !Type.AsAggregate() && !Type.IsString() && !Type.IsVoid() && !Type.IsPoison();
}

using FEnumDesc = FUMSLEnum;

// The number Value is, if it is a constant int or float scalar.
inline TOptional<double> TryGetConstantScalar(MIR::FValueRef Value)
{
	if (const TOptional<MIR::TFloat> Float = Value->TryGetConstantFloat())
	{
		return static_cast<double>(*Float);
	}
	if (const TOptional<MIR::TInteger> Integer = Value->TryGetConstantInteger())
	{
		return static_cast<double>(*Integer);
	}
	return {};
}

// How the code spells Type (see FUMSLType::GetSpelling).
FString SpellType(const FUMSLType& Type);

// The index of the first parameter of Function that a call lists: 1 for a method or a property, whose first parameter is
// its object.
inline int32 GetFirstListedParam(const FUMSLFunction& Function)
{
	return Function.Kind == EUMSLFunctionKind::Method || Function.Kind == EUMSLFunctionKind::Property ? 1 : 0;
}

// Whether Function is read without parentheses: a value or a property.
inline bool IsReadWithoutParentheses(const FUMSLFunction& Function)
{
	return Function.Kind == EUMSLFunctionKind::Value || Function.Kind == EUMSLFunctionKind::Property;
}

// The HLSL-like spelling of Function, for errors and the vocabulary, e.g. "float3 BlackBody(float temperature)", named Name,
// e.g. its qualified name UE::BlackBody in the vocabulary, or by its own name. Optional parameters show their default, or
// are between brackets if it has no spelling. A method doesn't show its object.
inline FString SpellFunction(const FUMSLFunction& Function, FStringView Name = {})
{
	const FUMSLFunctionSignature& Signature = *Function.Signature;
	const FString ReturnType = Signature.ReturnTypeName.IsEmpty() ? SpellType(Signature.ReturnType) : FString(Signature.ReturnTypeName);
	const FStringView SpelledName = Name.IsEmpty() ? Function.Name : Name;
	FString Spelling = FString::Printf(TEXT("%s %.*s"), *ReturnType, SpelledName.Len(), SpelledName.GetData());
	if (IsReadWithoutParentheses(Function))
	{
		return Spelling;
	}

	Spelling += TEXT('(');
	int32 NumBrackets = 0;
	const int32 FirstParam = GetFirstListedParam(Function);
	for (int32 Index = FirstParam; Index < Signature.Params.Num(); ++Index)
	{
		const FUMSLParam& Param = Signature.Params[Index];
		if (Param.IsOptional() && Param.DefaultSpelling.IsEmpty())
		{
			Spelling += TEXT('[');
			++NumBrackets;
		}
		Spelling.Appendf(TEXT("%s%s%s %.*s"), Index > FirstParam ? TEXT(", ") : TEXT(""), Param.bConstant ? TEXT("const ") : TEXT(""), *SpellType(Param.Type), Param.Name.Len(), Param.Name.GetData());
		if (!Param.DefaultSpelling.IsEmpty())
		{
			Spelling.Appendf(TEXT(" = %s"), *Param.DefaultSpelling);
		}
	}
	Spelling += FString::ChrN(NumBrackets, TEXT(']'));
	Spelling += TEXT(')');
	return Spelling;
}

// The number of parameters of Function that a call lists and aren't optional, which come first.
inline int32 GetNumRequiredParams(const FUMSLFunction& Function)
{
	const TArray<FUMSLParam>& Params = Function.Signature->Params;
	const int32 FirstParam = GetFirstListedParam(Function);
	int32 End = FirstParam;
	while (End < Params.Num() && !Params[End].IsOptional())
	{
		++End;
	}
	return End - FirstParam;
}

// The function named Name in Functions, null if none.
inline const FUMSLFunction* FindFunction(TConstArrayView<FUMSLFunction> Functions, FStringView Name)
{
	return Functions.FindByPredicate([Name](const FUMSLFunction& Function) { return Name.Equals(Function.Name, ESearchCase::CaseSensitive); });
}

// The names of Functions, e.g. "Sample, SampleLevel".
inline FString JoinFunctionNames(TConstArrayView<FUMSLFunction> Functions)
{
	FString Names;
	for (const FUMSLFunction& Function : Functions)
	{
		Names += Names.IsEmpty() ? TEXT("") : TEXT(", ");
		Names += Function.Name;
	}
	return Names;
}

// The names of the attributes of Aggregate, e.g. "BaseColor, Metallic".
inline FString JoinAttributeNames(const MIR::FAggregate& Aggregate)
{
	FString Names;
	for (const MIR::FAggregateAttribute& Attribute : Aggregate.Attributes)
	{
		Names += Names.IsEmpty() ? TEXT("") : TEXT(", ");
		Names += Attribute.Name.ToString();
	}
	return Names;
}

// The index of the attribute among Attributes the code names Name, INDEX_NONE if none. The code names attributes exactly,
// like every identifier, though the FNames they are named by don't tell cases apart: the one found is checked for the case.
template <typename TAttribute>
inline int32 FindAttributeIndex(TConstArrayView<TAttribute> Attributes, FStringView Name)
{
	const FName AttributeName(Name, FNAME_Find);
	if (AttributeName.IsNone())
	{
		return INDEX_NONE;
	}
	const int32 Index = Attributes.IndexOfByPredicate([AttributeName](const TAttribute& Attribute) { return Attribute.Name == AttributeName; });
	if (Index == INDEX_NONE)
	{
		return INDEX_NONE;
	}
	TStringBuilder<128> Spelled;
	Attributes[Index].Name.AppendString(Spelled);
	return Name.Equals(Spelled.ToView(), ESearchCase::CaseSensitive) ? Index : INDEX_NONE;
}

inline int32 FindAttributeIndex(const MIR::FAggregate& Aggregate, FStringView Name)
{
	return FindAttributeIndex(Aggregate.Attributes, Name);
}

//------------------------------------------------------------------------------------------------------------------------
//                                                     SYMBOLS
//------------------------------------------------------------------------------------------------------------------------
//
// A name of the code refers to a symbol: a local, a function, a type, a value of an enum, a namespace or a value of the
// host. Every symbol is declared in a scope, its outer scope, and namespaces and types hold their members in a scope of
// their own, e.g. GameTime in UE::GameTime or World in UE::ESpace::World. A name is looked up from the innermost scope of
// the code out to the scope of the module, then the scope of the host, then the scope of the language (see FUMSLBuiltins);
// each '::' after it names a member (see FParser::ParseQualifiedName). A qualified name is derived
// from the outer scopes (see GetQualifiedName). Each kind of symbol derives from FSymbol, and As() casts to one.

// The kinds of symbols.
enum class ESymbolKind : uint8
{
	// A variable: a local or a parameter of a function, or an output (out[i]). Its value is part of the state of the
	// control flow (see FVariableSymbol).
	Variable,

	// A builtin function or value, an extern, or a function of the code.
	Function,

	// An object type (e.g. Texture2D), an enum, or a struct, of the language, the host or the code.
	Type,

	// A value of an enum, e.g. World in UE::ESpace::World.
	EnumValue,

	// A value the host declares, e.g. an input or a parameter (see FUMSLCompiler::DeclareValue).
	HostValue,

	// A named container of symbols, e.g. UE, which holds the builtins of the engine.
	Namespace,

	// The pins of the expression, indexed by the code: in[i] its inputs, out[i] its outputs (see FPinsSymbol).
	Pins,
};

struct FScope;

struct FSymbol
{
	ESymbolKind Kind;
	FStringView Name;

	// The scope the symbol is declared in, null until it is (see FScope::Add).
	const FScope* Outer = nullptr;

	// The scope of the members of a namespace or a type, named with '::'; null for the other symbols.
	const FScope* Members = nullptr;

	virtual ~FSymbol() = default;

	// This symbol as a TSymbol, null if it is of another kind.
	template <typename TSymbol>
	const TSymbol* As() const
	{
		return Kind == TSymbol::StaticKind ? static_cast<const TSymbol*>(this) : nullptr;
	}

	template <typename TSymbol>
	TSymbol* As()
	{
		return Kind == TSymbol::StaticKind ? static_cast<TSymbol*>(this) : nullptr;
	}

protected:
	FSymbol(ESymbolKind InKind, FStringView InName)
		: Kind(InKind)
		, Name(InName)
	{
	}
};

// A scope: the symbols declared in it, by name. A scope of the code is within its parent, the scope around it, up to the
// scope of the module; the members of a namespace or a type are in a scope it owns.
struct FScope
{
	// The scope around it, null for the scope of the module, of the language and of members.
	FScope* Parent = nullptr;

	// The namespace or the type whose members the scope holds, null for the scopes of the code and of the language.
	const FSymbol* Owner = nullptr;

	TMap<FStringView, FSymbol*, FDefaultSetAllocator, TStringViewCaseSensitiveKeyFuncs<FSymbol*>> Symbols;

	// The symbol named Name declared in this scope, null if none.
	FSymbol* Find(FStringView Name) const
	{
		FSymbol* const* Symbol = Symbols.Find(Name);
		return Symbol ? *Symbol : nullptr;
	}

	// Declares Symbol in this scope, its outer scope.
	void Add(FSymbol& Symbol)
	{
		Symbol.Outer = this;
		Symbols.Add(Symbol.Name, &Symbol);
	}
};

// The name of Symbol qualified by the namespaces and types it is in, e.g. UE::ESpace::World.
inline FString GetQualifiedName(const FSymbol& Symbol)
{
	const FSymbol* Owner = Symbol.Outer ? Symbol.Outer->Owner : nullptr;
	return Owner ? FString::Printf(TEXT("%s::%.*s"), *GetQualifiedName(*Owner), Symbol.Name.Len(), Symbol.Name.GetData()) : FString(Symbol.Name);
}

// A variable: a local or a parameter of a function, or an output (out[i]). The variables of a translation are its state,
// which the control flow tracks (see FParser::FState).
struct FVariableSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::Variable;

	// The declared type, the one of the initializer for an 'auto' local; any for the outputs, which take the type of the
	// value assigned to them.
	FUMSLType Type;

	// The value the variable holds at the point being parsed, null until assigned for an output.
	FValueRef Value;

	// The index of an output, i in out[i]; INDEX_NONE for a local.
	int32 OutputIndex = INDEX_NONE;

	// Whether it is a constant, e.g. const float Sigma = 3.0: its value is constant, and the code can't assign it.
	bool bConstant = false;

	// Whether it is the index of a 'for' loop, which the code can't assign.
	bool bLoopIndex = false;

	// Whether functions may read and assign it: their locals, not the outputs of the code.
	bool bFunctionsMayAccess = true;

	// A local of the code.
	FVariableSymbol(FStringView InName, FUMSLType InType, FValueRef InValue, bool bInConstant = false)
		: FSymbol(StaticKind, InName)
		, Type(InType)
		, Value(InValue)
		, bConstant(bInConstant)
	{
	}

	// The output out[Index].
	static FVariableSymbol MakeOutput(int32 Index)
	{
		FVariableSymbol Output(FStringView{}, FUMSLType{}, FValueRef{});
		Output.OutputIndex = Index;
		Output.bFunctionsMayAccess = false;
		return Output;
	}

	// How errors name it, e.g. "local 'Color'" or "out[1]".
	FString GetDisplayName() const
	{
		return OutputIndex == INDEX_NONE ? FString::Printf(TEXT("local '%.*s'"), Name.Len(), Name.GetData()) : FString::Printf(TEXT("out[%d]"), OutputIndex);
	}
};

// Where a function comes from, which errors tell.
enum class EFunctionOrigin : uint8
{
	Builtin,
	Extern,
	Code,
};

struct FFunctionSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::Function;

	const FUMSLFunction* Function;
	EFunctionOrigin Origin;

	FFunctionSymbol(const FUMSLFunction& InFunction, EFunctionOrigin InOrigin)
		: FSymbol(StaticKind, InFunction.Name)
		, Function(&InFunction)
		, Origin(InOrigin)
	{
	}
};

// The inputs, in, or the outputs, out, of the expression the code runs in, which the code indexes, e.g. in[0] or out[1];
// 'out' alone is the output of an expression with one. A name of the language, which each translation resolves to its
// own inputs and outputs (see FParser::ParsePins).
struct FPinsSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::Pins;

	bool bOutputs;

	FPinsSymbol(FStringView InName, bool bInOutputs)
		: FSymbol(StaticKind, InName)
		, bOutputs(bInOutputs)
	{
	}
};

// A value of an enum, a member of the type of the enum, e.g. World in UE::ESpace::World.
struct FEnumValueSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::EnumValue;

	const FUMSLEnum* Enum;
	const FUMSLEnumValue* Value;

	FEnumValueSymbol(const FUMSLEnum& InEnum, const FUMSLEnumValue& InValue)
		: FSymbol(StaticKind, InValue.Name)
		, Enum(&InEnum)
		, Value(&InValue)
	{
	}
};

// The kinds of types (see FTypeSymbol).
enum class ETypeKind : uint8
{
	// An object of HLSL or of the engine, e.g. Texture2D or UE::FSceneTexture, read by its members, or a string.
	Object,

	// An enum, converted from a scalar, whose values are its members.
	Enum,

	// A struct, constructed with braces, its aggregate giving its attributes and their defaults.
	Struct,
};

// A type of the language, the host or the code: an object type, an enum or a struct, each a type deriving from it. Its MIR
// type tells how a value of it is made (see FParser::ParseTypeConstruction).
struct FTypeSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::Type;

	ETypeKind TypeKind;

	// The type of its values: their MIR type, and the enum it is.
	FUMSLType Type;

	// The scope of its members, named with '::': the values of an enum, none for the other types.
	FScope MemberScope;

	// This type as a TType, null if it is of another kind.
	template <typename TType>
	const TType* AsType() const
	{
		return TypeKind == TType::StaticTypeKind ? static_cast<const TType*>(this) : nullptr;
	}

	// Whether a value of MIR type InType is of this type. The values of an enum are of a scalar type, which only their enum
	// tells apart.
	bool Matches(MIR::FType InType) const;

protected:
	FTypeSymbol(ETypeKind InTypeKind, FStringView InName, FUMSLType InType)
		: FSymbol(StaticKind, InName)
		, TypeKind(InTypeKind)
		, Type(InType)
	{
		MemberScope.Owner = this;
		Members = &MemberScope;
	}
};

// What an object type is (see FObjectTypeSymbol).
struct FObjectTypeDesc
{
	FStringView Name;
	FUMSLType Type;

	// Whether a value of a MIR type other than Type can stand in for this type as is, e.g. VirtualTexture accepts the
	// runtime, adaptive and mesh paint virtual textures, each its own MIR type. Null when only values of Type can.
	bool (*Accepts)(MIR::FType) = nullptr;

	// The methods and properties of its values, e.g. Sample in Tex.Sample(UV) (see EUMSLFunctionKind).
	TConstArrayView<FUMSLFunction> Methods;

	// Reads the member Member of Object, a value of the type whose members the language doesn't declare, e.g. a parameter
	// of a parameter collection in Weather.WindSpeed; returns the error it reports if Object has none. Null if the type has
	// no such members.
	FValueRef (*ReadMember)(FMaterialEmitter& Em, FValueRef Object, FStringView Member) = nullptr;

	// Reads the element at Index of Object, a value of the type, e.g. a texture of a collection in Decals[i]; returns the
	// error it reports if Index isn't one. Null if the type has no elements.
	FValueRef (*ReadElement)(FMaterialEmitter& Em, FValueRef Object, FValueRef Index) = nullptr;
};

// An object type, e.g. Texture2D, read by its members, or a string. An object converts from a texture of a collection.
struct FObjectTypeSymbol : FTypeSymbol
{
	static constexpr ETypeKind StaticTypeKind = ETypeKind::Object;

	// Whether a value of a MIR type other than Type can stand in for this type as is, e.g. VirtualTexture accepts the
	// runtime, adaptive and mesh paint virtual textures, each its own MIR type. Null when only values of Type can.
	bool (*Accepts)(MIR::FType);

	// The methods and properties of its values, e.g. Sample in Tex.Sample(UV).
	TConstArrayView<FUMSLFunction> Methods;

	// Reads a member the language doesn't declare, e.g. Weather.WindSpeed; null if it has none.
	FValueRef (*ReadMember)(FMaterialEmitter& Em, FValueRef Object, FStringView Member);

	// Reads an element, e.g. Decals[i]; null if it has none.
	FValueRef (*ReadElement)(FMaterialEmitter& Em, FValueRef Object, FValueRef Index);

	explicit FObjectTypeSymbol(const FObjectTypeDesc& Desc)
		: FTypeSymbol(StaticTypeKind, Desc.Name, Desc.Type)
		, Accepts(Desc.Accepts)
		, Methods(Desc.Methods)
		, ReadMember(Desc.ReadMember)
		, ReadElement(Desc.ReadElement)
	{
	}
};

// An enum, whose values are its members, e.g. UE::ESpace::World.
struct FEnumTypeSymbol : FTypeSymbol
{
	static constexpr ETypeKind StaticTypeKind = ETypeKind::Enum;

	// Its values, which MemberScope names. Reserved up front, as the scope points to them.
	TArray<FEnumValueSymbol> Values;

	FEnumTypeSymbol(FStringView InName, const FUMSLEnum& Enum)
		: FTypeSymbol(StaticTypeKind, InName, FUMSLType::OfEnum(Enum))
	{
		Values.Reserve(Enum.Values.Num());
		for (const FUMSLEnumValue& Value : Enum.Values)
		{
			MemberScope.Add(Values.Emplace_GetRef(Enum, Value));
		}
	}
};

// A struct, whose attributes and their defaults its aggregate gives, e.g. UE::FNoiseOptions.
struct FStructTypeSymbol : FTypeSymbol
{
	static constexpr ETypeKind StaticTypeKind = ETypeKind::Struct;

	// The enum of each attribute, null for an attribute that isn't an enum.
	TArray<const FUMSLEnum*> AttributeEnums;

	FStructTypeSymbol(FStringView InName, const MIR::FAggregate* Aggregate, TArray<const FUMSLEnum*> InAttributeEnums = {})
		: FTypeSymbol(StaticTypeKind, InName, MIR::FType::MakeAggregate(Aggregate))
		, AttributeEnums(MoveTemp(InAttributeEnums))
	{
	}

	const MIR::FAggregate& GetAggregate() const
	{
		return *Type.MIRType.AsAggregate();
	}

	// The enum of the attribute at AttributeIndex, null if none.
	const FUMSLEnum* GetAttributeEnum(int32 AttributeIndex) const
	{
		return AttributeEnums.IsValidIndex(AttributeIndex) ? AttributeEnums[AttributeIndex] : nullptr;
	}
};

inline bool FTypeSymbol::Matches(MIR::FType InType) const
{
	if (const FObjectTypeSymbol* Object = AsType<FObjectTypeSymbol>(); Object && Object->Accepts)
	{
		return Object->Accepts(InType);
	}
	return TypeKind != ETypeKind::Enum && Type.MIRType == InType;
}

// Declares Type in Scope and returns it. An enum then knows its type, which spells it (see FUMSLEnum::GetSpelling).
template <typename TType>
inline TType& DeclareType(FScope& Scope, TType& Type)
{
	if (const FUMSLEnum* Enum = Type.Type.Enum)
	{
		check(!Enum->Symbol);
		Enum->Symbol = &Type;
	}
	Scope.Add(Type);
	return Type;
}

// A value the host declares (see FUMSLCompiler::DeclareValue), read the first time the code reads it.
struct FHostSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::HostValue;

	FUMSLHostValue Desc;

	// Its value, as the code reads it, once read.
	mutable TOptional<MIR::FValueRef> Value;

	explicit FHostSymbol(FUMSLHostValue InDesc)
		: FSymbol(StaticKind, {})
		, Desc(MoveTemp(InDesc))
	{
		Name = Desc.Name;
	}
};

struct FNamespaceSymbol : FSymbol
{
	static constexpr ESymbolKind StaticKind = ESymbolKind::Namespace;

	// The members, e.g. GameTime in UE::GameTime.
	FScope MemberScope;

	explicit FNamespaceSymbol(FStringView InName)
		: FSymbol(StaticKind, InName)
	{
		MemberScope.Owner = this;
		Members = &MemberScope;
	}
};

// Functions, and the signatures they point to, which it owns.
struct FFunctionTable
{
	TArray<TUniquePtr<FUMSLFunctionSignature>> Signatures;
	TArray<FUMSLFunction> Functions;

	// The strings the table composes for its functions, e.g. the name SampleLevel, which they view.
	TArray<TUniquePtr<FString>> Strings;

	// What the function added next reads (see FUMSLFunction::Usage).
	EUMSLBuiltinUsage NextUsage = EUMSLBuiltinUsage::None;

	// Adds the function Name of Signature, of the given kind, emitted by Emit (see MakeUMSLValueProvider).
	template <typename TCallable>
	void Add(FStringView Name, FUMSLFunctionSignature Signature, TCallable&& Emit, EUMSLFunctionKind Kind = EUMSLFunctionKind::Function)
	{
		const FUMSLFunctionSignature* StoredSignature = Signatures.Add_GetRef(MakeUnique<FUMSLFunctionSignature>(MoveTemp(Signature))).Get();
		Functions.Add({ .Name = Name, .Signature = StoredSignature, .Emit = MakeUMSLValueProvider(Forward<TCallable>(Emit)), .Kind = Kind, .Usage = NextUsage });
		NextUsage = EUMSLBuiltinUsage::None;
	}

	// Stores String for the functions to view.
	FStringView Store(FString String)
	{
		return *Strings.Add_GetRef(MakeUnique<FString>(MoveTemp(String)));
	}
};

// What a call of Function may read: what the function reads, and what the builtins its optional arguments default to do
// (see FUMSLParam::DefaultsToValue), as a call may omit them.
EUMSLBuiltinUsage GetUsage(const FUMSLFunction& Function);

// Emits the call of Function, which takes no argument, with its defaults: the default of a parameter naming it (see
// FUMSLParam::DefaultsToValue).
FValueRef EmitWithDefaults(FMaterialEmitter& Em, const FUMSLFunction& Function);

// The symbols of the language, in its scope (see GetScope): global, the intrinsics of HLSL, which MIR operators implement,
// and the object types of HLSL, e.g. Texture2D; in the namespace UE, the builtins of the engine, implemented in code, its
// types, and the externs declared in BaseMaterialBuiltins.ini that the builtins don't name. Registered once, on first
// use.
class FUMSLBuiltins
{
public:
	static const FUMSLBuiltins& Get()
	{
		// The builtins being registered see the registry as it stands, e.g. the spellings of the enums.
		if (UnderConstruction)
		{
			return *UnderConstruction;
		}
		static const FUMSLBuiltins Builtins;
		return Builtins;
	}

	// The scope of the language, the outermost one.
	const FScope& GetScope() const
	{
		return GlobalScope;
	}

	// The symbol of the language a name names, qualified by the namespaces and the types it is in, e.g. UE::GameTime or
	// UE::ESpace::World. Null if none.
	const FSymbol* FindQualifiedSymbol(FStringView QualifiedName) const
	{
		const FScope* Outer = &GlobalScope;
		for (;;)
		{
			const int32 Separator = QualifiedName.Find(TEXT("::"));
			const FSymbol* Symbol = Outer->Find(Separator == INDEX_NONE ? QualifiedName : QualifiedName.Left(Separator));
			if (!Symbol || Separator == INDEX_NONE)
			{
				return Symbol;
			}
			Outer = Symbol->Members;
			if (!Outer)
			{
				return nullptr;
			}
			QualifiedName.RightChopInline(Separator + 2);
		}
	}

	// The qualified names of the members of the namespaces of the language named Name, e.g. UE::GameTime for GameTime,
	// which the code may have meant by Name.
	TArray<FString> FindQualifiedNames(FStringView Name) const
	{
		TArray<FString> QualifiedNames;
		for (const TPair<FStringView, FSymbol*>& Pair : GlobalScope.Symbols)
		{
			const FNamespaceSymbol* Namespace = Pair.Value->As<FNamespaceSymbol>();
			if (const FSymbol* Member = Namespace ? Namespace->MemberScope.Find(Name) : nullptr)
			{
				QualifiedNames.Add(GetQualifiedName(*Member));
			}
		}
		return QualifiedNames;
	}

	// The first type of the language declared that values of MIR type Type are of, null if none, e.g. for a primitive.
	const FTypeSymbol* FindType(MIR::FType Type) const
	{
		const FTypeSymbol* const* Found = Types.FindByPredicate([Type](const FTypeSymbol* Candidate) { return Candidate->Matches(Type); });
		return Found ? *Found : nullptr;
	}

	// What a call of a method named Name may read, whatever the type of its object is (see GetUsage).
	EUMSLBuiltinUsage GetMethodUsage(FStringView Name) const
	{
		EUMSLBuiltinUsage Usage = EUMSLBuiltinUsage::None;
		for (const FTypeSymbol* Type : Types)
		{
			const FObjectTypeSymbol* Object = Type->AsType<FObjectTypeSymbol>();
			if (const FUMSLFunction* Method = Object ? FindFunction(Object->Methods, Name) : nullptr)
			{
				Usage |= GetUsage(*Method);
			}
		}
		return Usage;
	}

	// Resolves the builtin a default names, qualified, e.g. UE::PixelNormalWS, or UE::Position() for its call with its
	// defaults (see FUMSLParam::DefaultsToValue). Returns where its function is: known now, or once the builtins are
	// registered for a default of a builtin.
	static const FUMSLFunction* const* ResolveDefault(FStringView Spelling)
	{
		if (UnderConstruction)
		{
			FPendingDefault* const Pending = UnderConstruction->Owned.New<FPendingDefault>(FPendingDefault{ .Spelling = UnderConstruction->Owned.NewString(Spelling) });
			UnderConstruction->PendingDefaults.Add(Pending);
			return &Pending->Function;
		}
		return &Get().FindDefault(Spelling).Function;
	}

private:
	FUMSLBuiltins();

	// Declares the types of the language, first, as the defaults of the builtins spell the values of the enums.
	void DeclareTypes();

	// Registers the externs, after the other builtins.
	void AddExterns();

	// Declares the TSymbol of Args in Scope, which has no symbol of its name yet.
	template <typename TSymbol, typename... TArgs>
	TSymbol& AddSymbol(FScope& Scope, TArgs&&... Args)
	{
		TSymbol& Added = *Owned.New<TSymbol>(Forward<TArgs>(Args)...);
		checkf(!Scope.Find(Added.Name), TEXT("Symbol '%.*s' declared twice."), Added.Name.Len(), Added.Name.GetData());
		Scope.Add(Added);
		return Added;
	}

	// The builtin a default names (see ResolveDefault), which takes no argument.
	const FFunctionSymbol& FindDefault(FStringView Spelling) const
	{
		const FStringView Name = Spelling.EndsWith(TEXT("()")) ? Spelling.LeftChop(2) : Spelling;
		const FSymbol* Symbol = FindQualifiedSymbol(Name);
		const FFunctionSymbol* Function = Symbol ? Symbol->As<FFunctionSymbol>() : nullptr;
		checkf(Function, TEXT("Unknown builtin '%.*s'."), Name.Len(), Name.GetData());
		for (const FUMSLParam& Param : Function->Function->Signature->Params)
		{
			checkf(Param.IsOptional(), TEXT("Builtin '%.*s' takes arguments, it can't be a default."), Name.Len(), Name.GetData());
		}
		return *Function;
	}

	FFunctionTable Table;

	// The number of builtins registered before the externs.
	int32 NumBuiltins = 0;

	// The number of intrinsics of HLSL, global, registered first; the builtins after them are in the namespace UE.
	int32 NumIntrinsics = 0;

	// The memory the symbols of the language and the names they view are in, e.g. those of the externs, which it owns.
	FMemStackBase Allocator;
	MIR::FUserData Owned{ Allocator };

	// The scope of the language, the namespace UE in it, and the types, in the order they are declared.
	FScope GlobalScope;
	FNamespaceSymbol* Engine = nullptr;
	TArray<const FTypeSymbol*> Types;

	// The defaults naming a builtin, which the builtins give while they are registered, resolved once they all are.
	struct FPendingDefault
	{
		FStringView Spelling;
		const FUMSLFunction* Function = nullptr;
	};
	TArray<FPendingDefault*> PendingDefaults;

	// The registry being constructed by this thread, null if none.
	static inline thread_local FUMSLBuiltins* UnderConstruction = nullptr;
};

// Token IDs for literals and keywords.
enum : int32
{
	TK_EndOfSource          = 0,
	TK_Identifier           = -1,
	TK_IntLiteral           = -2,
	TK_FloatLiteral         = -3,
	TK_true                 = -4,
	TK_false                = -5,
	TK_bool                 = -6,
	TK_int                  = -7,
	TK_float                = -8,
	TK_double               = -9,
	TK_auto                 = -11,
	TK_struct               = -14,
	TK_if                   = -15,
	TK_else                 = -16,
	TK_for                  = -17,
	TK_break                = -18,
	TK_continue             = -19,
	TK_enum                 = -21,
	TK_static               = -22,
	TK_return               = -23,
	TK_const                = -24,
	TK_StringLiteral        = -25,
};

// A keyword: its spelling and its token. The scalar types are also spelled with the number of components of their vectors,
// e.g. float3 (see ClassifyKeyword).
struct FKeyword
{
	const TCHAR* Spelling;
	int32 TokenId;
	bool bScalarType = false;
};

// The keywords; identifiers with these spellings are never host identifiers.
inline const FKeyword Keywords[] =
{
	{ TEXT("true"), TK_true }, { TEXT("false"), TK_false },
	{ TEXT("bool"), TK_bool, true }, { TEXT("int"), TK_int, true }, { TEXT("float"), TK_float, true }, { TEXT("double"), TK_double, true },
	{ TEXT("auto"), TK_auto }, { TEXT("struct"), TK_struct }, { TEXT("enum"), TK_enum },
	{ TEXT("if"), TK_if }, { TEXT("else"), TK_else }, { TEXT("for"), TK_for }, { TEXT("break"), TK_break }, { TEXT("continue"), TK_continue },
	{ TEXT("static"), TK_static }, { TEXT("return"), TK_return }, { TEXT("const"), TK_const },
};

// The keyword spelled Spelling, null if none.
inline const FKeyword* FindKeyword(FStringView Spelling)
{
	for (const FKeyword& Keyword : Keywords)
	{
		if (Spelling.Equals(Keyword.Spelling, ESearchCase::CaseSensitive))
		{
			return &Keyword;
		}
	}
	return nullptr;
}

// The token of the keyword Spelling spells, e.g. TK_for for for, or TK_float with OutArity 3 for float3; TK_Identifier for
// an identifier.
inline int32 ClassifyKeyword(FStringView Spelling, int32& OutArity)
{
	if (const FKeyword* Keyword = FindKeyword(Spelling))
	{
		return Keyword->TokenId;
	}
	const TCHAR Last = Spelling.IsEmpty() ? TEXT('\0') : Spelling[Spelling.Len() - 1];
	const FKeyword* Scalar = Last >= '1' && Last <= '4' ? FindKeyword(Spelling.LeftChop(1)) : nullptr;
	if (!Scalar || !Scalar->bScalarType)
	{
		return TK_Identifier;
	}
	OutArity = Last - '0';
	return Scalar->TokenId;
}

// How the compiler locates an error in the code: the text it starts the error with (see
// FUMSLCompiler::TryGetErrorLocation, which reads it back).
inline FString FormatErrorLocation(int32 Line, int32 Column)
{
	return FString::Printf(TEXT("at %d:%d: "), Line, Column);
}

// Returns a human-readable string representation of a token ID (for error reporting).
inline const TCHAR* TokenIdToString(int32 TokenId)
{
	// Note: we only need to support tokens the parser Expect() or Consume().
	switch (TokenId)
	{
		case TK_Identifier:   return TEXT("identifier");
		case TK_IntLiteral:   return TEXT("integer literal");
		case TK_StringLiteral: return TEXT("string literal");
		case '(':             return TEXT("'('");
		case ')':             return TEXT("')'");
		case '{':             return TEXT("'{'");
		case '}':             return TEXT("'}'");
		case '[':             return TEXT("'['");
		case ']':             return TEXT("']'");
		case ';':             return TEXT("';'");
		case ',':             return TEXT("','");
		case ':':             return TEXT("':'");
		case CharToken("::"):   return TEXT("'::'");
		case '=':             return TEXT("'='");
		default:              break;
	}
	for (const FKeyword& Keyword : Keywords)
	{
		if (Keyword.TokenId == TokenId)
		{
			return Keyword.Spelling;
		}
	}
	return TEXT("unknown");
}

// The lexer of UMSL: splits the code into tokens, the lookahead being the next one, which Scan() advances. TDerived reports
// its errors, with Errorf (see FParser).
template <typename TDerived>
struct TLexer
{
	// The source code being lexed.
	FStringView Code;

	explicit TLexer(FStringView InCode)
		: Code(InCode)
	{
	}

	TDerived& Self()
	{
		return static_cast<TDerived&>(*this);
	}

	// Positions the lexer at the start of the code and scans the first token.
	void Setup()
	{
		CurrOffset = -1;
		CurrLine = 1;
		CurrColumn = 0;
		CurrRune = '\0';
		NextRune();
		Scan();
	}

	// Whether a token scanned once is replayed when the lexer scans from its offset again (see Scan). TDerived turns it on.
	static constexpr bool bReplaysTokens = false;

	// Scans the next token from the source code and updates lookahead state (Id, Str, Float/Int, Line, Column). Skips whitespace and comments.
	void Scan()
	{
		if constexpr (TDerived::bReplaysTokens)
		{
			// The token is the same each time the lexer starts from an offset, so replay it when lexed before.
			if (ScannedTokenIndices.IsEmpty())
			{
				ScannedTokenIndices.SetNumZeroed(Code.Len() + 1);
			}
			const int32 StartOffset = CurrOffset;
			if (const int32 Index = ScannedTokenIndices[StartOffset])
			{
				RestoreLexer(ScannedTokens[Index - 1]);
				return;
			}
			bScanFailed = false;
			ScanToken();
			// A token with an error isn't kept: its error must be reported if it is scanned again.
			if (!bScanFailed)
			{
				ScannedTokens.Add(SaveLexer());
				ScannedTokenIndices[StartOffset] = ScannedTokens.Num();
			}
		}
		else
		{
			ScanToken();
		}
	}

	// Lexes the next token from the code, as Scan does without replaying.
	void ScanToken()
	{
		LookaheadId = TK_EndOfSource;
		LookaheadStr = {};
		LookaheadArity = 0;

		for (;;)
		{
			LookaheadLine = CurrLine;
			LookaheadColumn = CurrColumn;

			switch (CurrRune)
			{
				case 0:
					// The end of the source is an empty token at the end of the code, so spans up to the lookahead stay valid.
					LookaheadStr = FStringView(Code.GetData() + CurrOffset, 0);
					return;

				case ' ':
				case '\t':
				case '\r':
				case '\n':
					NextRune();
					continue;

				case '/':
					PushRune();
					if (CurrRune == '/')
					{
						// Line comment: skip until end of line.
						while (CurrRune != 0 && CurrRune != '\n')
						{
							NextRune();
						}
						LookaheadStr = {};
						continue;
					}
					else if (CurrRune == '*')
					{
						// Block comment: skip until */.
						NextRune();
						bool bClosed = false;
						while (CurrRune != 0 && !bClosed)
						{
							const bool bIsStar = CurrRune == '*';
							NextRune();
							bClosed = bIsStar && CurrRune == '/';
						}
						if (!bClosed)
						{
							bScanFailed = true;
							Self().Errorf(TEXT("The block comment has no closing '*/'."));
							return;
						}
						NextRune();
						LookaheadStr = {};
						continue;
					}
					else
					{
						LookaheadId = '/';
						if (AcceptRune('='))
						{
							LookaheadId = CharToken("/=");
						}
						return;
					}

				// single-character tokens
				case '(': case ')': case '{': case '}': case '[': case ']': case ';': case ',': case '?':
					LookaheadId = CurrRune;
					PushRune();
					return;

				case ':':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune(':'))
					{
						LookaheadId = CharToken("::");
					}
					return;

				case '.':
					PushRune();
					// If followed by a digit, it's a float literal like .5.
					if (FChar::IsDigit(CurrRune))
					{
						ScanNumber();
						return;
					}
					LookaheadId = '.';
					return;

				case '*':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("*=");
					}
					return;

				case '%':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("%=");
					}
					return;

				case '^':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("^=");
					}
					return;

				case '!':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("!=");
					}
					return;

				case '=':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("==");
					}
					return;

				case '~':
					LookaheadId = CurrRune;
					PushRune();
					return;

				case '<':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken("<=");
					}
					else if (AcceptRune('<'))
					{
						LookaheadId = CharToken("<<");
						if (AcceptRune('='))
						{
							LookaheadId = CharToken("<<=");
						}
					}
					return;

				case '>':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('='))
					{
						LookaheadId = CharToken(">=");
					}
					else if (AcceptRune('>'))
					{
						LookaheadId = CharToken(">>");
						if (AcceptRune('='))
						{
							LookaheadId = CharToken(">>=");
						}
					}
					return;

				case '&':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('&'))
					{
						LookaheadId = CharToken("&&");
					}
					else if (AcceptRune('='))
					{
						LookaheadId = CharToken("&=");
					}
					return;

				case '|':
					LookaheadId = CurrRune;
					PushRune();
					if (AcceptRune('|'))
					{
						LookaheadId = CharToken("||");
					}
					else if (AcceptRune('='))
					{
						LookaheadId = CharToken("|=");
					}
					return;

				case '+':
				case '-':
				{
					TCHAR Op = CurrRune;
					PushRune();
					LookaheadId = Op;
					if (AcceptRune('='))
					{
						LookaheadId = (Op == '+') ? CharToken("+=") : CharToken("-=");
					}
					else if (AcceptRune(Op))
					{
						LookaheadId = (Op == '+') ? CharToken("++") : CharToken("--");
					}
					return;
				}

				// A string literal, as written with its quotes, escapes included (see FParser::DecodeStringLiteral); one
				// without its closing quote ends with its line.
				case '"':
				{
					PushRune();
					while (CurrRune && CurrRune != '"' && CurrRune != '\n')
					{
						if (CurrRune == '\\')
						{
							PushRune();
						}
						PushRune();
					}
					if (CurrRune == '"')
					{
						PushRune();
					}
					LookaheadId = TK_StringLiteral;
					return;
				}

				case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8': case '9':
					ScanNumber();
					return;

				default:
					if (!PeekIdentifierRune(true))
					{
						bScanFailed = true;
						Self().Errorf(TEXT("Unexpected character '%c'."), CurrRune);
						return;
					}
					do
					{
						PushRune();
					} while (PeekIdentifierRune(false));
					ClassifyIdentifier();
					return;
			}
		}
	}

	// Scans a number literal, an int or a float, whose first rune is the current one, or its decimal point, already scanned,
	// e.g. 42, 3.14, .5, 1.5e3 or 2.0f.
	void ScanNumber()
	{
		// Scan digits before decimal point.
		while (FChar::IsDigit(CurrRune))
		{
			PushRune();
		}

		// A literal starting with its decimal point, like .5, is a float.
		bool bIsFloat = LookaheadStr[0] == TEXT('.');

		// Decimal point.
		if (CurrRune == '.')
		{
			bIsFloat = true;
			PushRune();
			while (FChar::IsDigit(CurrRune))
			{
				PushRune();
			}
		}

		// Exponent.
		if (CurrRune == 'e' || CurrRune == 'E')
		{
			bIsFloat = true;
			PushRune();
			if (CurrRune == '+' || CurrRune == '-')
			{
				PushRune();
			}
			if (!FChar::IsDigit(CurrRune))
			{
				bScanFailed = true;
				Self().Errorf(TEXT("Expected digit in exponent."));
				return;
			}
			while (FChar::IsDigit(CurrRune))
			{
				PushRune();
			}
		}

		// Float suffix (f or F).
		if (CurrRune == 'f' || CurrRune == 'F')
		{
			bIsFloat = true;
			PushRune();
		}

		// LookaheadStr is a view into Code, not null-terminated.
		const FString Literal(LookaheadStr);
		if (bIsFloat)
		{
			LookaheadId = TK_FloatLiteral;
			LookaheadFloat = FCString::Atod(*Literal);
		}
		else
		{
			LookaheadId = TK_IntLiteral;
			LookaheadInt = FCString::Atoi64(*Literal);
		}
	}

	// Sets the token of the identifier scanned: a keyword, e.g. for, or a vector type, e.g. float3, or an identifier.
	void ClassifyIdentifier()
	{
		LookaheadId = ClassifyKeyword(LookaheadStr, LookaheadArity);
	}

	// Advances to the next rune if the current rune matches; returns true if matched.
	bool AcceptRune(TCHAR Rune)
	{
		if (CurrRune == Rune)
		{
			PushRune();
			return true;
		}
		return false;
	}

	// Returns true if the current rune is valid in an identifier (letter, digit, or underscore).
	// If bFirst is true, only letters and underscores are allowed (no leading digits).
	bool PeekIdentifierRune(bool bFirst)
	{
		if (!bFirst && FChar::IsDigit(CurrRune))
		{
			return true;
		}
		return CurrRune == '_' || FChar::IsAlpha(CurrRune);
	}

	// Extends the lookahead view to include the current rune and advances to the next rune.
	void PushRune()
	{
		if (CurrRune)
		{
			if (LookaheadStr.IsEmpty())
			{
				LookaheadStr = FStringView(&Code[CurrOffset], 1);
			}
			else
			{
				LookaheadStr = FStringView(LookaheadStr.GetData(), LookaheadStr.Len() + 1);
			}
		}
		NextRune();
	}

	// Advances to the next rune in the source code, updating line and column tracking.
	void NextRune()
	{
		if (CurrRune == '\n')
		{
			++CurrLine;
			CurrColumn = 0;
		}

		++CurrOffset;
		++CurrColumn;

		if (CurrOffset >= Code.Len())
		{
			CurrOffset = Code.Len();
			CurrRune = 0;
		}
		else
		{
			CurrRune = Code[CurrOffset];
		}
	}

	// Saved position of the lexer, to parse some code again.
	struct FLexerState
	{
		int32 CurrOffset;
		int32 CurrLine;
		int32 CurrColumn;
		TCHAR CurrRune;
		int32 LookaheadId;
		int32 LookaheadLine;
		int32 LookaheadColumn;
		FStringView LookaheadStr;
		int32 LookaheadArity;
		MIR::TDouble LookaheadFloat;
		MIR::TInteger LookaheadInt;
	};

	FLexerState SaveLexer() const
	{
		return { CurrOffset, CurrLine, CurrColumn, CurrRune, LookaheadId, LookaheadLine, LookaheadColumn, LookaheadStr, LookaheadArity,
			LookaheadId == TK_FloatLiteral ? LookaheadFloat : MIR::TDouble{}, LookaheadId == TK_IntLiteral ? LookaheadInt : MIR::TInteger{} };
	}

	void RestoreLexer(const FLexerState& State)
	{
		CurrOffset = State.CurrOffset;
		CurrLine = State.CurrLine;
		CurrColumn = State.CurrColumn;
		CurrRune = State.CurrRune;
		LookaheadId = State.LookaheadId;
		LookaheadLine = State.LookaheadLine;
		LookaheadColumn = State.LookaheadColumn;
		LookaheadStr = State.LookaheadStr;
		LookaheadArity = State.LookaheadArity;
		if (LookaheadId == TK_FloatLiteral)
		{
			LookaheadFloat = State.LookaheadFloat;
		}
		else
		{
			LookaheadInt = State.LookaheadInt;
		}
	}

	// The lexer state after each token scanned, when TDerived replays tokens: the parser parses a function's body at each
	// call of it, and a loop's body twice, from a saved state.
	TArray<FLexerState> ScannedTokens;

	// For each offset of the code, one plus the index in ScannedTokens of the token scanned from it, or zero.
	TArray<int32> ScannedTokenIndices;

	// Whether the token being scanned reported an error.
	bool bScanFailed = false;

	// Token ID of the current lookahead token.
	int32 LookaheadId;

	// Line number where the current token starts.
	int32 LookaheadLine;

	// Column number where the current token starts.
	int32 LookaheadColumn;

	// Substring view of Code for the current token.
	FStringView LookaheadStr;

	// Arity suffix for type tokens (e.g., 3 for float3).
	int32 LookaheadArity;

	union
	{
		// Float literal value, in double precision, which a double expected keeps (see FExpr::FloatLiteral).
		MIR::TDouble LookaheadFloat;

		// Integer literal value.
		MIR::TInteger LookaheadInt;
	};

	// Character offset in the source string.
	int32 CurrOffset;

	// Current line number (1-based).
	int32 CurrLine;

	// Current column number (1-based).
	int32 CurrColumn;

	// Current character being lexed.
	TCHAR CurrRune;
};

// Lexes code without parsing it, to read its tokens: a lexical error ends them.
struct FTokenLexer : TLexer<FTokenLexer>
{
	using TLexer::TLexer;

	bool bFailed = false;

	template <typename... TArgs>
	void Errorf(const TCHAR* Format, TArgs... Args)
	{
		bFailed = true;
	}

	// Whether the tokens are over: at the end of the code, or at an error.
	bool IsAtEnd() const
	{
		return bFailed || LookaheadId == TK_EndOfSource;
	}
};

} // namespace UE::UMSL::Private

#endif // WITH_EDITOR
