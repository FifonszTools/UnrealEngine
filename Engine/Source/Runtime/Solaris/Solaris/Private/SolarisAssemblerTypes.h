// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "uLang/Common/Containers/SharedPointer.h"
#include "uLang/Diagnostics/Diagnostics.h"

class UStruct;

namespace Verse
{
struct FDiagnosticLocus;
}
using FSolDiagnosticLocus = Verse::FDiagnosticLocus;

namespace uLang
{
class CDataDefinition;
class CFunction;
class CAstNode;
class CAstPackage;
class CExpressionBase;
class CTypeBase;
}

enum class ESolarisImportType
{
	Verse,
	UHT,
	Script,
};

template<typename UEObjectType>
struct FSolarisScopeBindingDataBase
{
	// The AST node that can be used in errors to link to where this scope was defined.
	const uLang::CAstNode* DefinitionAstNode = nullptr;

	/// The UObject corresponds to this uLang type
	UEObjectType* UEObject = nullptr;

	// If set, the index in the object creator if the import_as must be delayed (i.e. blueprint UClasses)
	int DelayedImportAsIndex = INDEX_NONE;

	// Describes the type of import specified.
	ESolarisImportType ImportType = ESolarisImportType::Verse;

	// If set, this UEObject is native bound
	bool bIsNativeBound = false;

	// True if UEObject is a plain UE type reflected into Verse (see VerseScriptReflection.h): its members are not
	// generated but resolved by name to the UFunctions/FProperties it already has. Never set for hand-written digests.
	bool bIsReflected = false;

	// Name specified in the import_as attribute.
	FString ImportName;
};

/** Binding information to lookup with uLang classes */
struct FSolarisScopeBindingDataSimple : FSolarisScopeBindingDataBase<UStruct>
{
};

/** Binding for coroutine task classes */
struct FVerseTaskClassBinding : FSolarisScopeBindingDataSimple
{
	UFunction* TaskUpdateFunction = nullptr;
	FProperty* ParmProperty = nullptr;
};

/** Binding data for full classes */
struct FSolarisScopeBindingData : FSolarisScopeBindingDataSimple
{
	FSolarisScopeBindingData* SuperClassBindingData = nullptr;

	UFunction* InitCDOOrStructFactoryFunction = nullptr;
	UFunction* BlockFunction = nullptr;
	UFunction* InitInstanceFunction = nullptr;
	UFunction* StructOverrideFactoryFunction = nullptr;

	struct FDataMemberInitializer
	{
		const uLang::CDataDefinition* DataMember;
		const uLang::CExpressionBase* ValueExpr;
		FProperty* Property;

		FDataMemberInitializer(const uLang::CDataDefinition* DataMember, const uLang::CExpressionBase* ValueExpr, FProperty* Property)
			: DataMember(DataMember)
			, ValueExpr(ValueExpr)
			, Property(Property)
		{
		}
	};
	
	TArray<FDataMemberInitializer> DataMemberInitializers;
};

/// Binding information stored along with uLang methods
struct FSolarisFunctionBindingData
{
	/// Flags if the function is intended to have a native binding -- so we don't have to continuously query the semantic program
	bool bIsNative = false;

	/// True if this function is bound to a reflected (non-Verse) UFunction of a `/Script/`-imported type.
	/// Reflected functions use the standard UE calling convention -- one FProperty per parameter plus an
	/// optional return property -- and are invoked directly (EX_FinalFunction / EX_VirtualFunction / EX_CallMath)
	/// rather than through the Verse function-value dispatch.
	bool bIsReflected = false;

	FProperty* ParmProperty = nullptr;

	FProperty* InstancingGraphParmProperty = nullptr;

	FProperty* CurrentlyInstantiatedObjectParmProperty = nullptr;

	/// If this function is a coroutine, this is the binding for its task class.
	TOptional<FVerseTaskClassBinding> TaskClass;

	/// Which kind of entry stub `EntryStubFunction` is, if any.
	enum class EEntryStubKind : uint8
	{
		None,
		/// A Verse override of a reflected (non-Verse) UFunction: the stub has the reflected parent's name and parameter layout,
		/// and its bytecode converts the parameters, calls the Verse function and converts the results back, or spawns the task
		/// of a `<suspends>` override (FCodeGenerator::EmitReflectedOverride).
		ReflectedOverride,
		/// A `<suspends>` RPC (CSemanticProgram::IsRpcCoroutine): the stub has the method's ordinary mangled name and the plain
		/// calling convention (one `Argument` parameter, no result), carries the `@rpc_*` flags, and its bytecode spawns the task
		/// (FCodeGenerator::EmitRpcEntryStub). Verse callers call the stub, as the analyzer typed the call synchronous.
		RpcCoroutine,
	};
	EEntryStubKind EntryStubKind = EEntryStubKind::None;

	/// The UFunction the engine (or, for an RPC, any caller) enters instead of `UEFunction`, when `EntryStubKind` is not `None`.
	/// `UEFunction` is then the Verse function under a name of its own (`$Impl`, or `$Task` for a coroutine's task-init
	/// function), and this stub's bytecode forwards to it; see `EEntryStubKind` for the two shapes.
	UFunction* EntryStubFunction = nullptr;

	/// The UFunction a Verse call site invokes: the RPC entry stub for a `<suspends>` RPC, otherwise the Verse function itself.
	UFunction* GetCallTargetChecked() const
	{
		return EntryStubKind == EEntryStubKind::RpcCoroutine ? EntryStubFunction : GetUEFunctionChecked();
	}

	UFunction* GetUEFunctionChecked() const
	{
		ULANG_ASSERT(UEFunction);
		return UEFunction;
	}

	UFunction* GetUEFunctionNullable() const
	{
		return UEFunction;
	}

	void SetUEFunction(UFunction* InUEFunction)
	{
		UEFunction = InUEFunction;
	}

private:

	/// The UFunction that corresponds to this function.
	UFunction* UEFunction = nullptr;
};

/**
 * The coroutine that `spawn{ F(Args) }` spawns when F is a reflected Blueprint latent UFunction with results
 * (FCodeGenerator::EmitLatentReflectedInvocation). A spawned task is read through `task.Await()`, which takes the result
 * from the `_RetVal` property of the task's class; the one latent call task class (ULatentCallTask) has none. So the
 * spawn site makes an ordinary coroutine task instead, whose `Update` makes the latent call task, awaits it and stores
 * the converted results in `_RetVal`, exactly as a Verse `<suspends>` function wrapping the call would.
 *
 * The class generator creates one per (spawning class, latent UFunction) on demand (FindOrCreateLatentSpawnWrapper):
 * a static task-init UFunction on the spawning class, and a task class under the generic task class holding the
 * call's inputs (UE-typed, receiver first for an instance method), `_RetVal`, and a bytecode `Update`. The assembler
 * generates the bytecode of both after the package's own functions (TakeLatentSpawnWrappersPendingCode).
 */
struct FSolarisLatentSpawnWrapper
{
	// The reflected latent UFunction the wrapper calls.
	UFunction* LatentFunction = nullptr;
	// Its Verse declaration, the definition the wrapper's code is generated under.
	const uLang::CFunction* SemanticFunction = nullptr;
	// The package of the spawn site that first needed the wrapper.
	const uLang::CAstPackage* Package = nullptr;
	// The Verse result type of a call of LatentFunction: `_RetVal`'s type, and `task` of it is the init function's return.
	const uLang::CTypeBase* ResultType = nullptr;
	// Name of LatentFunction's world context parameter (None if it has none), found where the metadata exists.
	FName WorldContextParameterName;
	// Static on the spawning class: TaskMake of the task class, then the inputs copied in (FCodeGenerator::EmitTaskInitFunction).
	UFunction* InitFunction = nullptr;
	// The task class and its `Update`.
	FVerseTaskClassBinding TaskClass;
	// The task class's input properties in init-parameter order: the receiver of an instance method first, then each
	// Verse-visible input of LatentFunction with its UE type.
	TArray<FProperty*> InputProperties;
	// The receiver property (the first of InputProperties) for an instance method, null for a static function.
	FProperty* ReceiverProperty = nullptr;
};

struct FSolarisEnumerationBindingData : FSolarisScopeBindingDataBase<UEnum>
{
};
