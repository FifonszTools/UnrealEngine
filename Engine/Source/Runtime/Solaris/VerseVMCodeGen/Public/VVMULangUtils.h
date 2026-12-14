// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

class FProperty;
class FString;
class UStruct;

namespace uLang
{
class CClass;
class CDataDefinition;
class CDefinition;
class CDiagnostics;
class CHeapRawAllocator;
class CScope;
class CSemanticProgram;
class CTypeBase;
template <class AllocatorType, class... AllocatorArgsType>
class TUTF8String;
using CUTF8String = TUTF8String<CHeapRawAllocator>;
struct SBuildParams;
} // namespace uLang

namespace Verse
{
namespace uLangUtils
{

enum class EImportAsResults : uint8
{
	NA,
	Failure,
	ScriptSuccess,
	ScriptDelay,
	UHTSuccess,
};

template <typename TClass>
struct TImportAs;

AUTORTFM_DISABLE VERSEVMCODEGEN_API void ImportAsResolve(
	uLang::CDiagnostics* Diagnostics,
	const uLang::CSemanticProgram* Program,
	const uLang::CDefinition* Definition,
	const uLang::CScope* Scope,
	const uLang::CScope* ParametricScope,
	UClass* TypeClass,
	TImportAs<UObject>& ImportAs);

template <typename TClass>
struct AUTORTFM_DISABLE TImportAs
{
	EImportAsResults Results = EImportAsResults::NA;
	TClass* Type = nullptr;
	bool bIsBlueprint = false;
	FString ImportPath = {};

	TImportAs() = default;

	TImportAs(
		uLang::CDiagnostics* Diagnostics,
		const uLang::CSemanticProgram* Program,
		const uLang::CDefinition* Definition,
		const uLang::CScope* Scope,
		const uLang::CScope* ParametricScope)
	{
		TImportAs<UObject> Scratch;
		ImportAsResolve(Diagnostics, Program, Definition, Scope, ParametricScope, TClass::StaticClass(), Scratch);
		Results = Scratch.Results;
		Type = (TClass*)Scratch.Type;
		bIsBlueprint = Scratch.bIsBlueprint;
		ImportPath = MoveTemp(Scratch.ImportPath);
	}
};

VERSEVMCODEGEN_API FProperty* ValidateImportAsProperty(
	uLang::CDiagnostics* Diagnostics,
	const uLang::CDefinition* ClassDefinition,
	const uLang::CDataDefinition* DataDefDefinition,
	const FString& ImportPath,
	UStruct* Struct,
	TFunction<bool(FProperty* Property)> Validator);

/**
 * Returns true if properties should be generated using explicit instanced reference semantics (backcompat).
 */
VERSEVMCODEGEN_API bool ShouldUseInstancedReferenceSemantics(
	const uLang::SBuildParams& BuildParams);

/**
 * Returns true if the given definition is one of the new VM's types that is native in BPVM but not in the new VM
 */
VERSEVMCODEGEN_API bool IsHybridNativeDefinition(
	const uLang::CSemanticProgram* Program,
	const uLang::CDefinition* Definition);

/** Returns true if the class or a superclass overrides the Scene Graph component.OnReceive method. */
VERSEVMCODEGEN_API bool DoesClassOverrideSceneEventOnReceive(const uLang::CClass& Class);

/** Returns true if the effective Scene Graph OnReceive is native, Epic-scope, <predicts>, or the default no-op; false outside the component hierarchy. */
VERSEVMCODEGEN_API bool IsSceneEventOnReceiveClientRunnable(const uLang::CClass& Class);
} // namespace uLangUtils

namespace Private
{
// Temp hack - exposed here to we can call it from FSolClassGenerator, remove when we remove FSolClassGenerator
VERSEVMCODEGEN_API uLang::CUTF8String GenerateValidFNameStringFromType(const uLang::CTypeBase* Type);

// Like GenerateValidFNameStringFromType, but classes, structs, enums and interfaces are spelled with their Verse path,
// so same-named types from different modules get different names. Types without them get the same name from both.
VERSEVMCODEGEN_API uLang::CUTF8String GenerateQualifiedFNameStringFromType(const uLang::CTypeBase* Type);
} // namespace Private

} // namespace Verse
