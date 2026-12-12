// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "RHIShaderPlatform.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Logging/LogMacros.h"
#include "Math/MathFwd.h"
#include "Misc/GeneratedTypeName.h"
#include "Misc/MemStack.h"
#include "MIR/MIRUtils.h"

#if WITH_EDITOR

#define UE_API MATERIALBUILD_API

UE_API DECLARE_LOG_CATEGORY_EXTERN(LogMIR, Log, All);

//------------------------------------------------------------------------
//                          Forward declarations
//------------------------------------------------------------------------

class FMemStackBase;
class USparseVolumeTexture;
class UTexture;
class UTextureCollection;

namespace UE::Shader { struct FValue; }

namespace MIR
{
	class FEmitter;
	class FModule;
	struct FAggregate;
	struct FBlock;
	struct FExtern;
	struct FExternImpl;
	struct FExternPrinterHLSL;
	struct FInstruction;
	struct FPrimitive;
	struct FRootOutput;
	struct FTupleType;
	struct FType;
	struct FValue;
	struct FValueRef;
	struct FUserData;
	struct FPreshaderEmitter;

	namespace Internal
	{
		struct FModuleAnalyzer;
	}
}

namespace MIR
{

// Identifies the block of execution in which an instruction runs.
// Note: If you introduce a new stage, make sure you update EValueFlags accordingly.
enum EStage
{
	Stage_Vertex,
	Stage_Pixel,
	Stage_Compute,
	NumStages
};

// Bitmask of execution stages, aligned with EStage indices.
enum class EStageMask : uint8
{
	None    = 0,
	Vertex  = 1 << 0,
	Pixel   = 1 << 1,
	Compute = 1 << 2,
	PixelAndCompute = Pixel | Compute,
	Any     = Vertex | Pixel | Compute
};

ENUM_CLASS_FLAGS(EStageMask);

// Gets the mask from the specified stage.
static inline EStageMask StageToMask(EStage Stage)
{
	return (EStageMask)(1 << (uint32)Stage);
}

// Returns whether given Stage is in given Mask.
static inline bool IsStageInMask(EStage Stage, EStageMask Mask)
{
	return (1 << (uint32)Stage & (uint32)Mask) != 0;
}

// Returns the string representation of given stage.
static inline const TCHAR* LexToString(EStage Stage)
{
	switch (Stage)
	{
		case Stage_Vertex:	return TEXT("Vertex");
		case Stage_Pixel: 	return TEXT("Pixel");
		case Stage_Compute: return TEXT("Compute");
		case NumStages: 	check(false);
	}
	return nullptr;
}

// A collection of graph properties used by a value.
//
// If a graph property is true, it generally means that either the value itself has that property,
// or one of its dependencies (direct or indirect) has it. These flags are automatically propagated
// (OR-union) from a value's uses up to itself during analysis. For example, if "ReadsPixelNormal"
// is true on a specific value it means that either that value itself or some other upstream value
// it depends on reads the pixel normal.
enum class EGraphProperties : uint8
{
	None = 0,

	// This value is only meaningful and available in the pixel stage.
	PixelStageOnly = 1 << 0,

	// Some value reads the pixel normal. TODO: Remove from Core MIR.
	ReadsPixelNormal = 1 << 1,

	// Some value is impure (see FInstruction::IsPure), so this value is evaluated where its users are.
	Impure = 1 << 2,

	// Some value a material layer cannot read. TODO: Remove from Core MIR.
	DisabledInLayers = 1 << 3,
};

ENUM_CLASS_FLAGS(EGraphProperties);

// A collection of precision related flags.
enum class EPrecisionFlags : uint8
{
	None = 0,

	// User requested half precision.
	HalfRequested = 1 << 0,

	// User requested full precision.  Note that both half and full can be set if the same node appears with different precision markup.
	FullRequested = 1 << 1,

	// Set for expressions that are unbounded, and therefore not representable as half precision.  These values cannot be cast to half,
	// except by passing them through a bounded-output operation (sin/cos/fmod/frac/saturate/smoothstep/etc), which implicitly reduce the
	// value to a known range, regardless of the input magnitude.  Use cases for this are Time, which requires precision proportional
	// to the frame delta (~0.016s at 60 fps), which is lost within a few seconds at half precision, and world position.  Propagated by
	// the analyzer until a bounded-output operator is reached, at which point EValueFlags::Analysis_BoundedOutput is set, indicating
	// that the instruction in question should run on its inputs at full precision, but its output can be demoted to half precision.
	// fmod / modulo are the exception to "regardless of the input magnitude": their output range is their divisor, so they only stop
	// the propagation when that divisor is a constant, and only demote to half when it is within
	// r.Material.Translator.PrecisionFmodMaxHalfConstant (see GetFmodOutputKind in MIRModuleAnalyzer.cpp).
	// The flag is seeded by frontends on the leaf values that produce these (for materials, see FMaterialEmitter::GameTime(),
	// RealTime() and WorldPosition()).  If the user wants to prevent the resulting auto-demotion at a bounded-output operator,
	// they can manually override precision on the relevant node.
	Unbounded = 1 << 2,

	// Scratch flags written by PerformBackwardPrecisionPropagation. A consumer's resolved precision stamps one of these onto each of its
	// float operands while the pass walks in reverse topological order; when the operand itself is processed, it consults these flags
	// to decide whether to promote/demote.
	BackwardVotedHalf = 1 << 3,
	BackwardVotedFull = 1 << 4,

	// Marks a value that is fed directly into an FRootOutput (i.e. it is the Arg of an entry point output). The flag
	// is set when the output instruction is emitted, and consumed by PerformBackwardPrecisionPropagation.
	RootOutput = 1 << 5,
};

ENUM_CLASS_FLAGS(EPrecisionFlags);

// Specifies the axis for computing screen-space derivatives.
//
// This enum is used to indicate whether a partial derivative should be taken
// along the X or Y screen-space direction, corresponding to HLSL's ddx and ddy
// functions.
enum class EDerivativeAxis : unsigned char
{
	X, Y,
};

namespace Private
{
	// Whether Name starts with Prefix.
	constexpr bool TypeNameStartsWith(UETypeName_Private::FSubstr Name, const char* Prefix)
	{
		uint32 Index = 0;
		for (; Prefix[Index]; ++Index)
		{
			if (Index >= Name.Len() || Name[Index] != Prefix[Index])
			{
				return false;
			}
		}
		return true;
	}

	// Whether Name contains Needle.
	constexpr bool TypeNameContains(UETypeName_Private::FSubstr Name, const char* Needle)
	{
		for (uint32 Start = 0; Start < Name.Len(); ++Start)
		{
			if (TypeNameStartsWith(Name.PopFront(Start), Needle))
			{
				return true;
			}
		}
		return false;
	}

	// Length of the class, struct, enum or union keyword followed by a space that Name starts with, 0 if none.
	constexpr uint32 TypeKeywordLength(UETypeName_Private::FSubstr Name)
	{
		return TypeNameStartsWith(Name, "class ") ? 6
			: TypeNameStartsWith(Name, "struct ") ? 7
			: TypeNameStartsWith(Name, "enum ") ? 5
			: TypeNameStartsWith(Name, "union ") ? 6
			: 0;
	}

	// The 64-bit FNV-1a hash of Name without the class, struct, enum or union keywords MSVC puts in front of the type and
	// of each type in its template arguments. Those keywords come from the declarations the compiling file sees, which can differ
	// between files, so they are left out of the hash.
	constexpr uint64 HashTypeNameWithoutKeywords(UETypeName_Private::FSubstr Name)
	{
		uint64 Hash = 0xcbf29ce484222325ull;
		bool bAtNameStart = true;
		for (uint32 Index = 0; Index < Name.Len();)
		{
			if (bAtNameStart)
			{
				Index += TypeKeywordLength(Name.PopFront(Index));
				bAtNameStart = false;
				continue;
			}
			const char Char = Name[Index++];
			Hash = (Hash ^ uint8(Char)) * 0x100000001b3ull;
			bAtNameStart = Char == '<' || Char == ',' || Char == '(' || Char == ' ';
		}
		return Hash;
	}

	// Whether the compiler names a type in an anonymous namespace, as MSVC, clang or GCC spell it.
	constexpr bool IsInAnonymousNamespace(UETypeName_Private::FSubstr Name)
	{
		return TypeNameContains(Name, "anonymous namespace") || TypeNameContains(Name, "{anonymous}");
	}

	// The token of T, held in a variable so that it is computed at compile time.
	template <typename T>
	inline constexpr uint64 TypeToken = HashTypeNameWithoutKeywords(UETypeName_Private::GetTypeSubstr<T>());
}

// Returns the token GetTypeToken gives a type the compiler names Name, e.g. "MIR::FNamedUserType".
template <uint32 N>
constexpr uint64 HashTypeName(const char (&Name)[N])
{
	return Private::HashTypeNameWithoutKeywords({ Name, N - 1 });
}

// Returns a per-type token, which identifies T in type checks without RTTI: the hash of its name (HashTypeName), computed
// at compile time, so it is the same in every module. Values one module tags are found by the others. Uses Core's
// UETypeName_Private, the parser behind GetGeneratedTypeName, to get the name.
// Two types of the same name share a token. Types in anonymous namespaces are rejected, since two files can each declare
// one of the same name; give them a named namespace instead. Types local to a function are named after it, so two only
// share a token if their functions have the same full name.
template <typename T>
constexpr uint64 GetTypeToken()
{
	static_assert(!Private::IsInAnonymousNamespace(UETypeName_Private::GetTypeSubstr<T>()),
		"MIR type tokens hash the type name, so a type in an anonymous namespace could share its token with a type of the same name in another file. Use a named namespace.");
	return Private::TypeToken<T>;
}

// Generic HLSL print tags. Streamed with Printer << TagName to emit the corresponding chunk.
namespace PrintTokens {

	// No-op tag. Useful as a "return nothing" sentinel from a function that expects a printer chain element.
	enum ENoOp { NoOp };

	// Emits a newline followed by current-line indentation.
	enum ENewLine { NewLine };

	// Terminates an HLSL statement: adds ';' if not already present (and not after '}') then breaks the line.
	enum EEndOfStatement { EndOfStatement };

	// Opens a new indented HLSL block: '{' on a new line, then increases indent.
	enum EOpenBlock { OpenBlock };

	// Closes the current HLSL block: decreases indent, writes '}'.
	enum ECloseBlock { CloseBlock };

	// Writes the current line indentation (tabs).
	enum EIndentation { Indentation };

	// Argument-list tags. Use the typical pattern:
	//   Printer << TEXTVIEW("MyFunc") << BeginArgs << ListSeparator << ArgA << ListSeparator << ArgB << EndArgs;
	enum EBeginArgs { BeginArgs };
	enum EEndArgs { EndArgs };
	enum EListSeparator { ListSeparator };

} // namespace PrintTokens

} // namespace MIR

#undef UE_API

#endif // #if WITH_EDITOR
