// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_VM || defined(__INTELLISENSE__)

#include "AutoRTFM/Defines.h"
#include "HAL/Platform.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/TVariant.h"
#include "Templates/SharedPointer.h"
#include "Templates/TypeHash.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VVMBytecode.h"
#include "VerseVM/VVMBytecodeEmitter.h"
#include "VerseVM/VVMCell.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMNameValueMap.h"
#include "VerseVM/VVMPlaceholder.h"
#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Common/Text/UTF8String.h"

namespace uLang
{
class CAstPackage;
class CClass;
class CDefinition;
class CDiagnostics;
class CFunction;
class CModule;
class CScope;
class CSemanticProgram;
class CTupleType;
struct SBuildParams;
} // namespace uLang

namespace Verse
{
/**
 * Generate code
 */

struct VFunction;
struct VMutableArray;
struct VPackage;
struct VProgram;
struct VTupleType;

class CCodeResult;

// A number of useful code generation parameters bundled together
struct AUTORTFM_DISABLE FVmCodeGeneratorConfig
{
	FAllocationContext Context;
	uLang::CSemanticProgram& InProgram;
	VProgram& OutProgram;
	const uLang::SBuildParams& BuildParams;
	uLang::TSRef<uLang::CDiagnostics> Diagnostics;

	// We cache one unique VTupleType for each tuple type per package
	mutable TMap<const uLang::CTupleType*, VTupleType*> TupleTypeCache;

	// Set while compiling a package from before ConcurrencyAddScope. There `spawn` is a task scope inside its function,
	// so a function that cannot suspend can yield and needs a heap frame, and so do all of its callers.
	mutable bool bAllProceduresNeedHeapFrames{false};
};

/**
 * Will have it's own file in the future
 */
class CSymbolToResult;

class AUTORTFM_DISABLE CCodeResult
{
private:
	enum class ECodeResultTag : int8
	{
		Void,
		Value,
		// TODO: This is silly to distinguish ConstantIndex from RegisterIndex.
		// We should just use a FValueOperand which does exactly this.
		ConstantIndex,
		RegisterIndex,
	};
	ECodeResultTag Tag;
	VValue Value;
	uint32 Index{0};

public:
	CCodeResult()
		: Tag(ECodeResultTag::Void) {}
	CCodeResult(VValue Value)
		: Tag(ECodeResultTag::Value)
		, Value(Value)
	{
	}
	CCodeResult(FConstantIndex Constant)
		: Tag(ECodeResultTag::ConstantIndex)
		, Index(Constant.Index) {}
	CCodeResult(FRegisterIndex Register)
		: Tag(ECodeResultTag::RegisterIndex)
		, Index(Register.Index) {}
	CCodeResult(FValueOperand Operand)
		: Tag(Operand.IsRegister() ? ECodeResultTag::RegisterIndex : ECodeResultTag::ConstantIndex)
		, Index(Operand.IsRegister() ? Operand.AsRegister().Index : Operand.AsConstant().Index)
	{
		checkSlow(Operand);
	}

	bool IsVoid() const { return Tag == ECodeResultTag::Void; }
	bool IsValue() const { return Tag == ECodeResultTag::Value; }
	bool IsRegisterIndex() const { return Tag == ECodeResultTag::RegisterIndex; }

	VValue AsValue() const
	{
		switch (Tag)
		{
			case ECodeResultTag::Void:
				return GlobalFalse();
			case ECodeResultTag::Value:
				return VValue(Value).Follow();
			case ECodeResultTag::ConstantIndex:
			case ECodeResultTag::RegisterIndex:
			default:
				ULANG_ERRORF("Cannot retrieve a value from a constant/register code result!");
				return VValue();
		}
	}

	FRegisterIndex AsRegisterIndex() const
	{
		if (!IsRegisterIndex())
		{
			ULANG_ERRORF("AsRegisterIndex failed");
		}
		return FRegisterIndex{Index};
	}

	FValueOperand AsValueOperand(FOpEmitter& Emitter) const
	{
		switch (Tag)
		{
			case ECodeResultTag::Void:
				return Emitter.AllocateConstant(GlobalFalse());
			case ECodeResultTag::Value:
				return Emitter.AllocateConstant(AsValue());
			case ECodeResultTag::ConstantIndex:
				return FConstantIndex{Index};
			case ECodeResultTag::RegisterIndex:
				return FRegisterIndex{Index};
			default:
				ULANG_UNREACHABLE();
		}
		return FValueOperand(FConstantIndex{0}); // Dummy
	}
};

enum class ESymbolEntryType : uint8
{
	/// A regular definition that we lookup by name.
	Symbol,

	Scope,

	/// For more information on these types, refer to the comment in `VVMCodeGenerator.cpp`, under [Extra placeholders].
	Archetype,
	Constructor,
	Blocks,
};
ENUM_CLASS_FLAGS(ESymbolEntryType);

class AUTORTFM_DISABLE CSymbolEntry
{
public:
	// TODO: (yiliang.siew) Just make this take a reference instead of a pointer since there's no use case of
	// adding a `nullptr` entry to the symbol table.
	VERSEVMCODEGEN_API CSymbolEntry(const uLang::CDefinition* InSymbol, const ESymbolEntryType EntryType = ESymbolEntryType::Symbol);
	uLang::CDefinition* GetDefinition() const;
	ESymbolEntryType GetType() const;

	bool operator==(const CSymbolEntry& Other) const;

private:
	static constexpr uintptr_t TagMask = 0x7;
	void SetType(const ESymbolEntryType Type);

	const uLang::CDefinition* Definition; // The symbol entry type is stored in the lower 3 bits of this pointer.

	friend uint32 GetTypeHash(const CSymbolEntry&);
};

inline uint32 GetTypeHash(const CSymbolEntry& InEntry)
{
	// We're hashing the bits that we use for tagging here to avoid needing to collide for each class/constructor function.
	// For more details, see the comment in `VVMCodeGenerator.cpp`, in [Extra placeholders].
	return UE::MurmurFinalize32(static_cast<uint32>(reinterpret_cast<UPTRINT>(InEntry.Definition)));
}

/// Symbol table allowing the code generator to lookup previously-compiled definitions' bytecode so that definitions can be compiled out-of-order.
class AUTORTFM_DISABLE CSymbolToResult
{
public:
	CSymbolToResult(const FVmCodeGeneratorConfig& Config, CSymbolToResult* Outer)
		: _Outer(Outer)
		, _Config(Config)
	{
	}

	void Prepare(const CSymbolEntry& Entry, VValue Value);
	void Bind(const CSymbolEntry& Entry, CCodeResult Result);
	VERSEVMCODEGEN_API CCodeResult Lookup(const CSymbolEntry& Entry);

private:
	/// A mapping of symbols to their compiled results.
	TMap<CSymbolEntry, CCodeResult> _SymbolResults;

	/// A pointer to the outer-scoped symbol table. If this is the root-level scope, this will be `nullptr`.
	CSymbolToResult* _Outer;

	const FVmCodeGeneratorConfig& _Config;

	VERSEVMCODEGEN_API CCodeResult* LookupInternal(const CSymbolEntry& Entry, const bool bLookInExternalPackages);
};

// Information about how to schedule the initialization of a class or module.
struct AUTORTFM_DISABLE FGlobalInitializer
{
	enum
	{
		Initial,
		Active,
		Done,
	} State = Initial;

	FTopLevelAssetPath ImportPath;
	// Verse package declaring this class, stored with `ImportPath` to read its serialized prefab dependencies directly
	VPackage* Package = nullptr;
	// VClass for classes; VFunction for modules.
	VValue Value;
	TArray<const uLang::CScope*> Dependencies;
	// Classes named by class literals in the initializer.  They are dependencies only if the initializer
	// instantiates a class dynamically (see `bInstantiatesDynamically`), as the class instantiated may be
	// any of them.
	TArray<const uLang::CScope*> ClassLiteralDependencies;
	bool bInstantiatesDynamically = false;
};

class AUTORTFM_DISABLE FVmCodeGenerator
{
public:
	VERSEVMCODEGEN_API FVmCodeGenerator(const FVmCodeGeneratorConfig& Config);
	VERSEVMCODEGEN_API ~FVmCodeGenerator();

	VERSEVMCODEGEN_API static bool ShouldCompileDefinition(const uLang::CSemanticProgram& Program, const uLang::CDefinition& Definition);

	VERSEVMCODEGEN_API void PreparePackage(
		const TArray<const uLang::CDefinition*>& Definitions,
		VPackage& Package);
	VERSEVMCODEGEN_API VFunction& CompilePackage(
		const uLang::CAstPackage* AstPackage,
		const TArray<const uLang::CDefinition*>& Definitions,
		TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
		VPackage& Package,
		VMutableArray& AllProcedures);
	VERSEVMCODEGEN_API VFunction& CompileGlobalInitializers(
		TMap<const uLang::CScope*, FGlobalInitializer>& GlobalInitializers,
		VMutableArray& AllProcedures);

	VValue Lookup(const CSymbolEntry& Entry)
	{
		return Outer.Lookup(Entry).AsValue().Follow();
	}

private:
	const FVmCodeGeneratorConfig& Config;
	CSymbolToResult Outer;
};
} // namespace Verse

#endif
