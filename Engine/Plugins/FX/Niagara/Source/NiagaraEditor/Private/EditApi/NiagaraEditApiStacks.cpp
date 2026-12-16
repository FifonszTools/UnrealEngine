// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EditApi/NiagaraEditApiStacks.h"

#include "Algo/Transform.h"
#include "AssetOperations/NiagaraCodeModuleAssetOperations.h"
#include "AssetOperations/NiagaraHandleConversions.h"
#include "AssetOperations/NiagaraStackAssetOperations.h"
#include "EditApi/NiagaraEditApiLiterals.h"
#include "EditApi/NiagaraEditApiUtilities.h"
#include "NiagaraConstants.h"
#include "NiagaraDataInterface.h"
#include "NiagaraEditorSettings.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraGraph.h"
#include "NiagaraNodeAssignment.h"
#include "NiagaraNodeCustomHlsl.h"
#include "NiagaraNodeFunctionCall.h"
#include "NiagaraNodeOutput.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "ViewModels/Stack/NiagaraStackGraphUtilities.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraEditApiStacks)

namespace NiagaraEditApiStacksPrivate
{
	using UE::Niagara::EditApi::FormatId;
	using UE::Niagara::EditApi::RaiseError;

	/** Reading looks a call up without changing the system, which the native operations take as the one they may edit. */
	UNiagaraSystem& AsEditable(const UNiagaraSystem& System)
	{
		return const_cast<UNiagaraSystem&>(System);
	}

	/** A stack handle resolved against the current system. */
	struct FResolvedStack
	{
		const UNiagaraSystem* System = nullptr;
		const FNiagaraEmitterHandle* Handle = nullptr;
		/** A copy of Handle, empty for the system's own scripts, as the native operations take it. */
		FNiagaraEmitterHandle EmitterHandle;
		UNiagaraNodeOutput* Output = nullptr;
	};

	FString GetUsageName(const FNiagaraStackHandle& Stack)
	{
		return StaticEnum<ENiagaraEditApiScriptUsage>()->GetNameStringByValue(static_cast<int64>(UE::Niagara::EditApi::ToApiUsage(Stack.GetUsage())));
	}

	FString DescribeStack(const FNiagaraStackHandle& Stack, const FNiagaraEmitterHandle* Emitter)
	{
		return Emitter == nullptr
			? FString::Printf(TEXT("the system's %s stack"), *GetUsageName(Stack))
			: FString::Printf(TEXT("the %s stack of emitter '%s'"), *GetUsageName(Stack), *Emitter->GetName().ToString());
	}

	/** A standard emitter's handle in System, or null with OutError set. */
	const FNiagaraEmitterHandle* FindStandardEmitterHandle(const UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle, FString& OutError)
	{
		const FNiagaraEmitterHandle* Handle = UE::Niagara::EditApi::FindEmitterHandle(System, EmitterHandle, OutError);
		// A lightweight handle still carries an empty standard emitter, so its data alone would not tell.
		if (Handle != nullptr && (Handle->GetEmitterMode() == ENiagaraEmitterMode::Stateless || Handle->GetEmitterData() == nullptr))
		{
			OutError = Handle->GetEmitterMode() == ENiagaraEmitterMode::Stateless
				? FString::Printf(TEXT("Emitter '%s' is lightweight; lightweight emitters have no module stacks."), *Handle->GetName().ToString())
				: FString::Printf(TEXT("Emitter '%s' has no emitter data, so it has no stacks."), *Handle->GetName().ToString());
			return nullptr;
		}
		return Handle;
	}

	UNiagaraNodeOutput* FindOutput(const UNiagaraSystem& System, const FNiagaraEmitterHandle& EmitterHandle, ENiagaraScriptUsage Usage, FGuid UsageId)
	{
		return UE::Niagara::AssetOperations::FindStackOutputNode(AsEditable(System), EmitterHandle, Usage, UsageId);
	}

	bool ResolveStack(const UNiagaraSystem& System, const FNiagaraStackHandle& Stack, FResolvedStack& OutStack, FString& OutError)
	{
		OutStack.System = &System;
		if (!Stack.IsValid())
		{
			OutError = TEXT("The stack handle is not valid, so it names no stack; read stacks with get_system_stacks or get_emitter_stacks.");
			return false;
		}
		if (!Stack.IsSystemStack())
		{
			const FNiagaraEmitterHandle* Emitter = UE::Niagara::AssetOperations::Private::FindEmitterHandle(System, Stack);
			if (Emitter == nullptr)
			{
				OutError = FString::Printf(TEXT("'%s' does not have the emitter the stack handle names; read its stacks again with get_emitter_stacks."), *System.GetPathName());
				return false;
			}
			OutStack.Handle = FindStandardEmitterHandle(System, *Emitter, OutError);
			if (OutStack.Handle == nullptr)
			{
				return false;
			}
			OutStack.EmitterHandle = *OutStack.Handle;
		}
		const FGuid UsageId = Stack.GetUsageId().Get(FGuid());
		OutStack.Output = FindOutput(System, OutStack.EmitterHandle, Stack.GetUsage(), UsageId);
		if (OutStack.Output == nullptr)
		{
			OutError = FString::Printf(TEXT("'%s' no longer has %s with usage id %s, as its event handlers or simulation stages changed; read its stacks again."), *System.GetPathName(), *DescribeStack(Stack, OutStack.Handle), *FormatId(UsageId));
			return false;
		}
		return true;
	}

	bool IsInherited(const FResolvedStack& Stack, UNiagaraNodeFunctionCall& Module)
	{
		const FVersionedNiagaraEmitterData* EmitterData = Stack.Handle != nullptr ? Stack.Handle->GetEmitterData() : nullptr;
		return EmitterData != nullptr && !UE::Niagara::AssetOperations::CanMoveAndDeleteModule(AsEditable(*Stack.System), UE::Niagara::AssetOperations::Private::MakeModuleHandle(*Stack.System, Module), EmitterData->GetParent());
	}

	FNiagaraApiModuleData MakeModuleData(const FResolvedStack& Stack, UNiagaraNodeFunctionCall& Module, int32 Index)
	{
		FNiagaraApiModuleData Result;
		Result.Index = Index;
		if (!Module.IsA<UNiagaraNodeAssignment>())
		{
			Result.Script = Module.FunctionScript;
			const bool bIsVersioned = Module.FunctionScript != nullptr && Module.FunctionScript->IsVersioningEnabled();
			Result.ScriptVersion = FNiagaraApiScriptVersionId(bIsVersioned ? Module.SelectedScriptVersion : FGuid());
		}
		const TOptional<bool> bEnabled = FNiagaraStackGraphUtilities::GetModuleIsEnabled(Module);
		Result.bEnabled = bEnabled.Get(false);
		Result.bInherited = IsInherited(Stack, Module);
		if (const UNiagaraNodeAssignment* Assignment = Cast<UNiagaraNodeAssignment>(&Module))
		{
			Algo::Transform(Assignment->GetAssignmentTargets(), Result.Targets, [](const FNiagaraVariable& Target) { return FNiagaraApiVariableDescriptor::FromVariable(Target); });
		}
		return Result;
	}

	/** The module the handle names, with its stack and its place in it, or null with OutError set. */
	UNiagaraNodeFunctionCall* FindModule(const UNiagaraSystem& System, const FNiagaraModuleHandle& ModuleHandle, FResolvedStack& OutStack, int32& OutIndex, FString& OutError)
	{
		if (!ModuleHandle.IsValid())
		{
			OutError = TEXT("The module handle is not valid, so it names no module; read module handles with get_modules.");
			return nullptr;
		}

		if (!ResolveStack(System, ModuleHandle.GetStack(), OutStack, OutError))
		{
			return nullptr;
		}

		UNiagaraNodeFunctionCall* Module = UE::Niagara::AssetOperations::Private::FindScriptCall(AsEditable(System), ModuleHandle);
		TArray<UNiagaraNodeFunctionCall*> Modules;
		FNiagaraStackGraphUtilities::GetOrderedModuleNodes(*OutStack.Output, Modules);
		OutIndex = Module != nullptr ? Modules.IndexOfByKey(Module) : INDEX_NONE;
		if (OutIndex == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("%s does not have the module the handle names; it was removed or never in this stack. Read the stack's modules again with get_modules."), *DescribeStack(ModuleHandle.GetStack(), OutStack.Handle));
			return nullptr;
		}

		return Module;
	}

	/** The Set Parameters module the handle names, if its entries can be edited, or null with OutError set. */
	UNiagaraNodeAssignment* FindEditableSetParameters(const UNiagaraSystem& System, const FNiagaraModuleHandle& ModuleHandle, FResolvedStack& OutStack, FString& OutError)
	{
		int32 Index = INDEX_NONE;
		UNiagaraNodeFunctionCall* Module = FindModule(System, ModuleHandle, OutStack, Index, OutError);
		if (Module == nullptr)
		{
			return nullptr;
		}
		UNiagaraNodeAssignment* Assignment = Cast<UNiagaraNodeAssignment>(Module);
		if (Assignment == nullptr)
		{
			OutError = FString::Printf(TEXT("Module '%s' in %s calls a script, so it has no entries; only a Set Parameters module, whose data has no script, does."), *Module->GetFunctionName(), *DescribeStack(ModuleHandle.GetStack(), OutStack.Handle));
			return nullptr;
		}
		if (IsInherited(OutStack, *Assignment))
		{
			OutError = FString::Printf(TEXT("Module '%s' in %s comes from the emitter's parent, so only the parent can change its entries."), *Module->GetFunctionName(), *DescribeStack(ModuleHandle.GetStack(), OutStack.Handle));
			return nullptr;
		}
		return Assignment;
	}

	FString JoinErrors(const TArray<FText>& Errors)
	{
		return FString::JoinBy(Errors, TEXT("\n"), [](const FText& Error) { return Error.ToString(); });
	}

	/** An input handle resolved against the current system. */
	struct FResolvedInput
	{
		const UNiagaraNodeFunctionCall* Module = nullptr;
		FNiagaraScriptCallInputValue Value;
	};

	FString GetInputName(const FNiagaraScriptCallInputHandle& Input)
	{
		FString Name = Input.GetName().ToString();
		Name.RemoveFromStart(FNiagaraConstants::ModuleNamespaceString + TEXT("."));
		return Name;
	}

	FString DescribeInput(const UNiagaraNodeFunctionCall& ScriptCall, const FNiagaraScriptCallInputHandle& Input)
	{
		return FString::Printf(TEXT("Input '%s' of '%s'"), *GetInputName(Input), *ScriptCall.GetFunctionName());
	}

	FString GetModeName(ENiagaraScriptCallInputValueMode Mode)
	{
		return StaticEnum<ENiagaraScriptCallInputValueMode>()->GetNameStringByValue(static_cast<int64>(Mode));
	}

	/** The node of the call whose inputs a handle names, wherever the call is placed, or null with OutError set. */
	const UNiagaraNodeFunctionCall* FindInputOwner(const UNiagaraSystem& System, const FNiagaraScriptCallHandle& ScriptCall, FString& OutError)
	{
		if (!ScriptCall.IsValid())
		{
			OutError = TEXT("The script call handle is not valid, so it names no module or dynamic input; read handles with get_modules or get_input_data.");
			return nullptr;
		}

		const UNiagaraNodeFunctionCall* FunctionCall = UE::Niagara::AssetOperations::Private::FindScriptCall(AsEditable(System), ScriptCall);
		if (FunctionCall == nullptr)
		{
			OutError = FString::Printf(TEXT("'%s' does not have the module or dynamic input the handle names: it was removed, or the handle was read from another system. Read handles again with get_modules or get_input_data."), *System.GetPathName());
		}

		return FunctionCall;
	}

	FNiagaraApiDynamicInputData MakeDynamicInputData(const UNiagaraSystem& System, const FNiagaraDynamicInputHandle& Handle, const UNiagaraNodeFunctionCall& DynamicInput)
	{
		FNiagaraApiDynamicInputData Result;
		Result.Target = UE::Niagara::AssetOperations::GetDynamicInputTarget(System, Handle);
		Result.Script = DynamicInput.FunctionScript;
		const bool bIsVersioned = DynamicInput.FunctionScript != nullptr && DynamicInput.FunctionScript->IsVersioningEnabled();
		Result.ScriptVersion = FNiagaraApiScriptVersionId(bIsVersioned ? DynamicInput.SelectedScriptVersion : FGuid());
		return Result;
	}

	bool ResolveInput(const UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Input, FResolvedInput& OutInput, FString& OutError)
	{
		if (!Input.IsValid())
		{
			OutError = TEXT("The input handle is not valid, so it names no input; read an input's handle from get_inputs.");
			return false;
		}

		OutInput.Module = FindInputOwner(System, Input.GetScriptCall(), OutError);
		if (OutInput.Module == nullptr)
		{
			return false;
		}

		TOptional<FNiagaraScriptCallInputValue> Value = UE::Niagara::AssetOperations::GetInputValue(System, Input);
		if (!Value.IsSet())
		{
			OutError = FString::Printf(TEXT("'%s' of '%s' no longer declares input '%s' with the handle's type, as after its script or script version changed; read its inputs again with get_inputs."), *OutInput.Module->GetFunctionName(), *System.GetPathName(), *GetInputName(Input));
			return false;
		}

		OutInput.Value = MoveTemp(*Value);
		return true;
	}

	/** A transient copy, as the input's own data interface can be the called script's object, which Python must not edit. */
	UNiagaraDataInterface* CopyDataInterface(const UNiagaraDataInterface& DataInterface)
	{
		UNiagaraDataInterface* Copy = NewObject<UNiagaraDataInterface>(GetTransientPackage(), DataInterface.GetClass());
		DataInterface.CopyTo(Copy);
		return Copy;
	}

	/**
	 * Empty for a value that is neither a constant, an object nor a data interface. A literal has no static type, and a static value has its value
	 * type's layout. A data interface is copied, so editing the literal's changes nothing the system holds.
	 */
	FNiagaraApiLiteral MakeValueLiteral(const FNiagaraScriptCallInputHandle& Input, const FNiagaraScriptCallInputValue& Value)
	{
		const FNiagaraTypeDefinition Type = Input.GetType().RemoveStaticDef();
		switch (Value.Mode)
		{
		case ENiagaraScriptCallInputValueMode::Local:
			return UE::Niagara::EditApi::MakeLiteral(Type, Value.LocalValue);
		case ENiagaraScriptCallInputValueMode::Object:
			return FNiagaraApiLiteral(Type, FNiagaraVariant(Value.Object));
		case ENiagaraScriptCallInputValueMode::DataInterface:
		{
			if (Value.DataInterface == nullptr)
			{
				return FNiagaraApiLiteral();
			}

			UNiagaraDataInterface* Copy = CopyDataInterface(*Value.DataInterface);
			return FNiagaraApiLiteral(FNiagaraTypeDefinition(Copy->GetClass()), FNiagaraVariant(Copy));
		}
		default:
			return FNiagaraApiLiteral();
		}
	}

	FNiagaraApiInputData MakeInputData(const UNiagaraSystem& System, const FNiagaraScriptCallInputHandle& Handle, const FResolvedInput& Input)
	{
		FNiagaraApiInputData Result;
		Result.Name = FName(GetInputName(Handle));
		Result.Type = FNiagaraApiTypeDescriptor::FromTypeDefinition(Handle.GetType());
		const UNiagaraGraph* CalledGraph = Input.Module->GetCalledGraph();
		Result.bStaticSwitch = CalledGraph != nullptr && CalledGraph->IsStaticSwitch(FNiagaraVariable(Handle.GetVariable())).Get(false);
		Result.Value = Input.Value;
		if (Input.Value.DataInterface != nullptr)
		{
			Result.Value.DataInterface = CopyDataInterface(*Input.Value.DataInterface);
		}

		if (Input.Value.Mode == ENiagaraScriptCallInputValueMode::Linked)
		{
			Result.LinkedParameter = FNiagaraApiVariableDescriptor::FromVariable(Input.Value.LinkedParameter);
		}

		Result.OwnerKind = UE::Niagara::AssetOperations::GetScriptCallKind(System, Handle.GetScriptCall()).Get(ENiagaraScriptCallKind::Module);
		Result.OwnerModule = UE::Niagara::AssetOperations::AsModule(System, Handle.GetScriptCall());
		Result.OwnerDynamicInput = UE::Niagara::AssetOperations::AsDynamicInput(System, Handle.GetScriptCall());
		Result.bCanReset = UE::Niagara::AssetOperations::CanResetInput(AsEditable(System), Handle);
		Result.bCanResetToBase = UE::Niagara::AssetOperations::CanResetInputToBase(AsEditable(System), Handle);
		return Result;
	}
}

TArray<FNiagaraStackHandle> UNiagaraEditApiStacks::GetSystemStacks(const UNiagaraSystem* System) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraStackHandle>>(TEXT("System is null."));
	}
	return UE::Niagara::AssetOperations::GetSystemStacks(*System);
}

TArray<FNiagaraStackHandle> UNiagaraEditApiStacks::GetEmitterStacks(const UNiagaraSystem* System, const FNiagaraEmitterHandle& EmitterHandle) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraStackHandle>>(TEXT("System is null."));
	}
	FString Error;
	if (FindStandardEmitterHandle(*System, EmitterHandle, Error) == nullptr)
	{
		return RaiseError<TArray<FNiagaraStackHandle>>(Error);
	}
	return UE::Niagara::AssetOperations::GetEmitterStacks(*System, EmitterHandle);
}

TArray<FNiagaraModuleHandle> UNiagaraEditApiStacks::GetModules(const UNiagaraSystem* System, const FNiagaraStackHandle& Stack) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraModuleHandle>>(TEXT("System is null."));
	}
	FResolvedStack Resolved;
	FString Error;
	if (!ResolveStack(*System, Stack, Resolved, Error))
	{
		return RaiseError<TArray<FNiagaraModuleHandle>>(Error);
	}
	return UE::Niagara::AssetOperations::GetModules(AsEditable(*System), Stack);
}

FNiagaraApiModuleData UNiagaraEditApiStacks::GetModuleData(const UNiagaraSystem* System, const FNiagaraModuleHandle& Module) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraApiModuleData>(TEXT("System is null."));
	}
	FResolvedStack Resolved;
	FString Error;
	int32 Index = INDEX_NONE;
	UNiagaraNodeFunctionCall* Node = FindModule(*System, Module, Resolved, Index, Error);
	if (Node == nullptr)
	{
		return RaiseError<FNiagaraApiModuleData>(Error);
	}
	return MakeModuleData(Resolved, *Node, Index);
}

TArray<FNiagaraApiScriptVersion> UNiagaraEditApiStacks::GetScriptVersions(const UNiagaraScript* Script) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (Script == nullptr)
	{
		return RaiseError<TArray<FNiagaraApiScriptVersion>>(TEXT("Script is null."));
	}
	TArray<FNiagaraApiScriptVersion> Versions;
	if (!Script->IsVersioningEnabled())
	{
		return Versions;
	}
	TArray<FNiagaraAssetVersion> AssetVersions = Script->GetAllAvailableVersions();
	AssetVersions.Sort();
	const FGuid ExposedVersion = Script->GetExposedVersion().VersionGuid;
	for (const FNiagaraAssetVersion& AssetVersion : AssetVersions)
	{
		FNiagaraApiScriptVersion& Version = Versions.AddDefaulted_GetRef();
		Version.Id = FNiagaraApiScriptVersionId(AssetVersion.VersionGuid);
		Version.MajorVersion = AssetVersion.MajorVersion;
		Version.MinorVersion = AssetVersion.MinorVersion;
		Version.bExposed = AssetVersion.VersionGuid == ExposedVersion;
		Version.bVisibleInVersionSelector = AssetVersion.bIsVisibleInVersionSelector;
		const FVersionedNiagaraScriptData* ScriptData = Script->GetScriptData(AssetVersion.VersionGuid);
		Version.ChangeDescription = ScriptData != nullptr ? ScriptData->VersionChangeDescription.ToString() : FString();
	}
	return Versions;
}

FNiagaraModuleHandle UNiagaraEditApiStacks::AddModule(UNiagaraSystem* System, const FNiagaraStackHandle& Stack, UNiagaraScript* Script, int32 Index, const FNiagaraApiScriptVersionId& Version, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr || Script == nullptr)
	{
		return RaiseError<FNiagaraModuleHandle>(System == nullptr ? TEXT("System is null.") : TEXT("Script is null."));
	}
	FResolvedStack Resolved;
	FString Error;
	if (!ResolveStack(*System, Stack, Resolved, Error))
	{
		return RaiseError<FNiagaraModuleHandle>(Error);
	}
	FText Reason;
	if (!UE::Niagara::AssetOperations::CanAddModule(*System, Stack, *Script, Index, Reason, Version.GetGuid()))
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add '%s' to %s:\n%s"), *Script->GetName(), *DescribeStack(Stack, Resolved.Handle), *Reason.ToString()));
	}
	TArray<FText> Errors;
	if (!UE::Niagara::AssetOperations::CanWriteCodeModuleOutputs(*System, Resolved.EmitterHandle, Stack.GetUsage(), Stack.GetUsageId().Get(FGuid()), *Script, Errors, Version.GetGuid()))
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add '%s' to %s:\n%s"), *Script->GetName(), *DescribeStack(Stack, Resolved.Handle), *JoinErrors(Errors)));
	}

	UE::Niagara::AssetOperations::FAddModuleOptions Options;
	Options.Version = Version.GetGuid();
	const FNiagaraModuleHandle Module = UE::Niagara::AssetOperations::AddModule(*System, Stack, *Script, Index, Options, bShouldTransact);
	if (!Module.IsValid())
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add '%s' to %s."), *Script->GetName(), *DescribeStack(Stack, Resolved.Handle)));
	}

	return Module;
}

FNiagaraModuleHandle UNiagaraEditApiStacks::AddSetParameters(UNiagaraSystem* System, const FNiagaraStackHandle& Stack, const TArray<FNiagaraApiAssignmentEntry>& Entries, int32 Index, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraModuleHandle>(TEXT("System is null."));
	}
	FResolvedStack Resolved;
	FString Error;
	if (!ResolveStack(*System, Stack, Resolved, Error))
	{
		return RaiseError<FNiagaraModuleHandle>(Error);
	}
	if (Entries.IsEmpty())
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add Set Parameters to %s: it needs at least one entry to write."), *DescribeStack(Stack, Resolved.Handle)));
	}
	TArray<UE::Niagara::AssetOperations::FSetParametersEntry> NativeEntries;
	for (const FNiagaraApiAssignmentEntry& Entry : Entries)
	{
		UE::Niagara::AssetOperations::FSetParametersEntry& NativeEntry = NativeEntries.AddDefaulted_GetRef();
		FNiagaraTypeDefinition ValueType;
		if (!Entry.Target.ToVariable(NativeEntry.Target, Error) || !Entry.Value.ToStorage(ValueType, NativeEntry.Value, Error))
		{
			return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add Set Parameters to %s, entry %d:\n%s"), *DescribeStack(Stack, Resolved.Handle), NativeEntries.Num() - 1, *Error));
		}
		if (ValueType != NativeEntry.Target.GetType())
		{
			return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add Set Parameters to %s, entry %d: the value must have exactly the type of '%s', %s."), *DescribeStack(Stack, Resolved.Handle), NativeEntries.Num() - 1, *NativeEntry.Target.GetName().ToString(), *Entry.Target.Type.ToDisplayString()));
		}
	}
	FText Reason;
	if (!UE::Niagara::AssetOperations::CanAddSetParametersModule(*System, Stack, NativeEntries, Index, Reason))
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add Set Parameters to %s:\n%s"), *DescribeStack(Stack, Resolved.Handle), *Reason.ToString()));
	}

	UE::Niagara::AssetOperations::FAddSetParametersModuleOptions Options;
	const FNiagaraModuleHandle Module = UE::Niagara::AssetOperations::AddSetParametersModule(*System, Stack, NativeEntries, Index, Options, bShouldTransact);
	if (!Module.IsValid())
	{
		return RaiseError<FNiagaraModuleHandle>(FString::Printf(TEXT("Cannot add Set Parameters to %s."), *DescribeStack(Stack, Resolved.Handle)));
	}

	return Module;
}

void UNiagaraEditApiStacks::AddSetParametersEntry(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, const FNiagaraApiAssignmentEntry& Entry, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	const FNiagaraStackHandle& Stack = Module.GetStack();
	FResolvedStack Resolved;
	FString Error;
	UNiagaraNodeAssignment* Node = FindEditableSetParameters(*System, Module, Resolved, Error);
	if (Node == nullptr)
	{
		return RaiseError<void>(Error);
	}

	UE::Niagara::AssetOperations::FSetParametersEntry NativeEntry;
	FNiagaraTypeDefinition ValueType;
	if (!Entry.Target.ToVariable(NativeEntry.Target, Error) || !Entry.Value.ToStorage(ValueType, NativeEntry.Value, Error))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot add an entry to '%s' in %s:\n%s"), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), *Error));
	}

	if (ValueType != NativeEntry.Target.GetType())
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot add an entry to '%s' in %s: the value must have exactly the type of '%s', %s."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), *NativeEntry.Target.GetName().ToString(), *Entry.Target.Type.ToDisplayString()));
	}

	FText Reason;
	if (!UE::Niagara::AssetOperations::CanAddSetParametersEntry(*System, Module, NativeEntry, Reason))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot add an entry to '%s' in %s:\n%s"), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), *Reason.ToString()));
	}

	UE::Niagara::AssetOperations::FAddSetParametersEntryOptions Options;
	if (!UE::Niagara::AssetOperations::AddSetParametersEntry(*System, Module, NativeEntry, Options, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot add an entry to '%s' in %s."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle)));
	}
}

void UNiagaraEditApiStacks::RemoveSetParametersEntry(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, const FNiagaraApiVariableDescriptor& Target, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	const FNiagaraStackHandle& Stack = Module.GetStack();
	FResolvedStack Resolved;
	FString Error;
	UNiagaraNodeAssignment* Node = FindEditableSetParameters(*System, Module, Resolved, Error);
	FNiagaraVariableBase NativeTarget;
	if (Node == nullptr || !Target.ToVariable(NativeTarget, Error))
	{
		return RaiseError<void>(Error);
	}

	FText Reason;
	if (!UE::Niagara::AssetOperations::CanRemoveSetParametersEntry(*System, Module, NativeTarget, Reason))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot remove an entry from '%s' in %s:\n%s"), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), *Reason.ToString()));
	}

	if (!UE::Niagara::AssetOperations::RemoveSetParametersEntry(*System, Module, NativeTarget, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot remove an entry from '%s' in %s."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle)));
	}

	System->RequestCompile(false);
}

void UNiagaraEditApiStacks::SetModuleEnabled(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, bool bEnabled, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedStack Resolved;
	FString Error;
	int32 Index = INDEX_NONE;
	if (FindModule(*System, Module, Resolved, Index, Error) == nullptr)
	{
		return RaiseError<void>(Error);
	}

	UE::Niagara::AssetOperations::SetModuleEnabled(*System, Module, bEnabled, bShouldTransact);
	System->RequestCompile(false);
}

void UNiagaraEditApiStacks::RemoveModule(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	const FNiagaraStackHandle& Stack = Module.GetStack();
	FResolvedStack Resolved;
	FString Error;
	int32 Index = INDEX_NONE;
	UNiagaraNodeFunctionCall* Node = FindModule(*System, Module, Resolved, Index, Error);
	if (Node == nullptr)
	{
		return RaiseError<void>(Error);
	}

	if (IsInherited(Resolved, *Node))
	{
		return RaiseError<void>(FString::Printf(TEXT("Module '%s' in %s comes from the emitter's parent, so only the parent can remove it; disable it with set_module_enabled instead."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle)));
	}

	if (!UE::Niagara::AssetOperations::RemoveModule(*System, Module, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot remove module '%s' from %s."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle)));
	}

	System->RequestCompile(false);
}

void UNiagaraEditApiStacks::MoveModule(UNiagaraSystem* System, const FNiagaraModuleHandle& Module, int32 Index, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	const FNiagaraStackHandle& Stack = Module.GetStack();
	FResolvedStack Resolved;
	FString Error;
	int32 SourceIndex = INDEX_NONE;
	UNiagaraNodeFunctionCall* Node = FindModule(*System, Module, Resolved, SourceIndex, Error);
	if (Node == nullptr)
	{
		return RaiseError<void>(Error);
	}

	if (IsInherited(Resolved, *Node))
	{
		return RaiseError<void>(FString::Printf(TEXT("Module '%s' in %s comes from the emitter's parent, so only the parent can move it; a merge from the parent would put it back."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle)));
	}

	const int32 ModuleCount = UE::Niagara::AssetOperations::GetModules(*System, Stack).Num();
	if (Index < INDEX_NONE || Index >= ModuleCount)
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot move module '%s' in %s to %d: the stack has %d modules, so the index is -1 for last or 0 to %d."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), Index, ModuleCount, ModuleCount - 1));
	}

	const int32 TargetIndex = Index == INDEX_NONE ? ModuleCount - 1 : Index;
	if (TargetIndex == SourceIndex)
	{
		return;
	}

	if (!UE::Niagara::AssetOperations::MoveModule(*System, Module, Index, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("Cannot move module '%s' in %s to %d."), *Node->GetFunctionName(), *DescribeStack(Stack, Resolved.Handle), Index));
	}

	System->RequestCompile(false);
}

TArray<FNiagaraScriptCallInputHandle> UNiagaraEditApiStacks::GetInputs(const UNiagaraSystem* System, const FNiagaraScriptCallHandle& ScriptCall) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraScriptCallInputHandle>>(TEXT("System is null."));
	}

	FString Error;
	if (FindInputOwner(*System, ScriptCall, Error) == nullptr)
	{
		return RaiseError<TArray<FNiagaraScriptCallInputHandle>>(Error);
	}

	TArray<FNiagaraScriptCallInputHandle> Inputs = UE::Niagara::AssetOperations::GetInputs(AsEditable(*System), ScriptCall);
	Inputs.RemoveAll([System](const FNiagaraScriptCallInputHandle& Input)
	{
		return !UE::Niagara::AssetOperations::GetInputValue(*System, Input).IsSet();
	});
	return Inputs;
}

FNiagaraApiInputData UNiagaraEditApiStacks::GetInputData(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraApiInputData>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	return ResolveInput(*System, Input, Resolved, Error) ? MakeInputData(*System, Input, Resolved) : RaiseError<FNiagaraApiInputData>(Error);
}

FNiagaraApiDynamicInputData UNiagaraEditApiStacks::GetDynamicInputData(const UNiagaraSystem* System, const FNiagaraDynamicInputHandle& DynamicInput) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraApiDynamicInputData>(TEXT("System is null."));
	}

	FString Error;
	const UNiagaraNodeFunctionCall* Node = FindInputOwner(*System, DynamicInput, Error);
	return Node != nullptr ? MakeDynamicInputData(*System, DynamicInput, *Node) : RaiseError<FNiagaraApiDynamicInputData>(Error);
}

FNiagaraApiLiteral UNiagaraEditApiStacks::GetInputValue(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<FNiagaraApiLiteral>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<FNiagaraApiLiteral>(Error);
	}

	const ENiagaraScriptCallInputValueMode Mode = Resolved.Value.Mode;
	if (Mode != ENiagaraScriptCallInputValueMode::Local && Mode != ENiagaraScriptCallInputValueMode::Object && Mode != ENiagaraScriptCallInputValueMode::DataInterface)
	{
		return RaiseError<FNiagaraApiLiteral>(FString::Printf(TEXT("%s holds a %s value, which is neither a constant, an object nor a data interface; get_input_data reports the mode of its value."), *DescribeInput(*Resolved.Module, Input), *GetModeName(Mode)));
	}

	const FNiagaraApiLiteral Literal = MakeValueLiteral(Input, Resolved.Value);
	if (Literal.Type.ClassStructOrEnum == nullptr)
	{
		return RaiseError<FNiagaraApiLiteral>(FString::Printf(TEXT("%s holds no readable %s constant."), *DescribeInput(*Resolved.Module, Input), *FNiagaraApiTypeDescriptor::FromTypeDefinition(Input.GetType()).ToDisplayString()));
	}

	return Literal;
}

void UNiagaraEditApiStacks::SetInputValue(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiLiteral& Value, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<void>(Error);
	}

	const FString InputName = DescribeInput(*Resolved.Module, Input);
	const FNiagaraTypeDefinition InputType = Input.GetType().RemoveStaticDef();
	FNiagaraTypeDefinition LiteralType;
	FNiagaraVariant LiteralValue;
	if (!Value.ToStorage(LiteralType, LiteralValue, Error))
	{
		return RaiseError<void>(FString::Printf(TEXT("%s cannot be set: %s"), *InputName, *Error));
	}

	if (InputType.IsDataInterface())
	{
		const UNiagaraDataInterface* DataInterface = LiteralType.IsDataInterface() ? LiteralValue.GetDataInterface() : nullptr;
		if (DataInterface == nullptr || !UE::Niagara::AssetOperations::SetDataInterfaceInputValue(*System, Input, *DataInterface, bShouldTransact))
		{
			return RaiseError<void>(FString::Printf(TEXT("%s takes a data interface literal of %s (literals.make_data_interface), not %s."), *InputName, *FNiagaraApiTypeDescriptor::FromTypeDefinition(InputType).ToDisplayString(), *Value.Type.ToDisplayString()));
		}

		System->RequestCompile(false);
		return;
	}

	// Any object literal can carry an object of the input's class, so an object input checks the object rather than the literal's declared type.
	const bool bIsObject = InputType.IsUObject();
	const bool bTypeMatches = bIsObject ? LiteralType.IsUObject() && !LiteralType.IsDataInterface() : LiteralType == InputType;
	if (!bTypeMatches)
	{
		return RaiseError<void>(FString::Printf(TEXT("%s takes a %s value, not %s."), *InputName, *UNiagaraEditApiLiterals::DescribeType(InputType), *Value.Type.ToDisplayString()));
	}

	if (bIsObject)
	{
		UObject* Object = LiteralValue.GetUObject().Get();
		if (!UE::Niagara::AssetOperations::SetObjectInputValue(*System, Input, Object, bShouldTransact))
		{
			return RaiseError<void>(FString::Printf(TEXT("%s takes a %s value; '%s' is a %s."), *InputName, *UNiagaraEditApiLiterals::DescribeType(InputType), *GetNameSafe(Object), *GetNameSafe(Object != nullptr ? Object->GetClass() : nullptr)));
		}
	}
	else
	{
		const FConstStructView StructValue = UE::Niagara::EditApi::MakeStructView(InputType, LiteralValue);
		if (!StructValue.IsValid() || !UE::Niagara::AssetOperations::SetLocalInputValue(*System, Input, StructValue, bShouldTransact))
		{
			return RaiseError<void>(FString::Printf(TEXT("%s cannot hold a %s constant."), *InputName, *Value.Type.ToDisplayString()));
		}
	}

	System->RequestCompile(false);
}

void UNiagaraEditApiStacks::SetInputExpression(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FString& Expression, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<void>(Error);
	}

	const FString InputName = DescribeInput(*Resolved.Module, Input);
	if (!GetDefault<UNiagaraEditorSettings>()->IsCustomCodeAllowed<UNiagaraNodeCustomHlsl>())
	{
		return RaiseError<void>(FString::Printf(TEXT("%s cannot be set to an expression: the editor's settings disallow custom HLSL."), *InputName));
	}

	if (!UE::Niagara::AssetOperations::SetExpressionInputValue(*System, Input, Expression, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("%s, of type %s, cannot hold an expression: static switches, objects and data interfaces take none."), *InputName, *FNiagaraApiTypeDescriptor::FromTypeDefinition(Input.GetType()).ToDisplayString()));
	}

	System->RequestCompile(false);
}

FNiagaraDynamicInputHandle UNiagaraEditApiStacks::SetDynamicInput(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, UNiagaraScript* Script, const FNiagaraApiScriptVersionId& Version, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr || Script == nullptr)
	{
		return RaiseError<FNiagaraDynamicInputHandle>(System == nullptr ? TEXT("System is null.") : TEXT("Script is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<FNiagaraDynamicInputHandle>(Error);
	}

	FText Reason;
	if (!UE::Niagara::AssetOperations::CanSetDynamicInputValue(*System, Input, *Script, Reason, Version.GetGuid()))
	{
		return RaiseError<FNiagaraDynamicInputHandle>(FString::Printf(TEXT("%s cannot take '%s' as its dynamic input:\n%s"), *DescribeInput(*Resolved.Module, Input), *Script->GetName(), *Reason.ToString()));
	}

	UE::Niagara::AssetOperations::FSetDynamicInputOptions Options;
	Options.Version = Version.GetGuid();
	const FNiagaraDynamicInputHandle DynamicInput = UE::Niagara::AssetOperations::SetDynamicInputValue(*System, Input, *Script, Options, bShouldTransact);
	if (!DynamicInput.IsValid())
	{
		return RaiseError<FNiagaraDynamicInputHandle>(FString::Printf(TEXT("%s cannot take '%s' as its dynamic input."), *DescribeInput(*Resolved.Module, Input), *Script->GetName()));
	}

	System->RequestCompile(false);
	return DynamicInput;
}

TArray<FNiagaraApiVariableDescriptor> UNiagaraEditApiStacks::GetLinkableParameters(const UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input) const
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<TArray<FNiagaraApiVariableDescriptor>>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<TArray<FNiagaraApiVariableDescriptor>>(Error);
	}

	TArray<FNiagaraApiVariableDescriptor> Parameters;
	Algo::Transform(UE::Niagara::AssetOperations::GetLinkableParameters(*System, Input), Parameters, &FNiagaraApiVariableDescriptor::FromVariable);
	return Parameters;
}

void UNiagaraEditApiStacks::SetInputLink(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, const FNiagaraApiVariableDescriptor& Parameter, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	FNiagaraVariableBase NativeParameter;
	if (!ResolveInput(*System, Input, Resolved, Error) || !Parameter.ToVariable(NativeParameter, Error))
	{
		return RaiseError<void>(Error);
	}

	if (!UE::Niagara::AssetOperations::SetLinkedInputValue(*System, Input, NativeParameter, bShouldTransact))
	{
		return RaiseError<void>(FString::Printf(TEXT("%s cannot read %s: the input is a static switch or cannot take the parameter's type."), *DescribeInput(*Resolved.Module, Input), *Parameter.ToDisplayString()));
	}

	System->RequestCompile(false);
}

void UNiagaraEditApiStacks::ResetInput(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<void>(Error);
	}

	if (UE::Niagara::AssetOperations::CanResetInput(*System, Input))
	{
		if (!UE::Niagara::AssetOperations::ResetInput(*System, Input, bShouldTransact))
		{
			return RaiseError<void>(FString::Printf(TEXT("%s could not be reset to its script's default."), *DescribeInput(*Resolved.Module, Input)));
		}

		System->RequestCompile(false);
	}
}

void UNiagaraEditApiStacks::ResetInputToBase(UNiagaraSystem* System, const FNiagaraScriptCallInputHandle& Input, bool bShouldTransact)
{
	using namespace NiagaraEditApiStacksPrivate;
	if (System == nullptr)
	{
		return RaiseError<void>(TEXT("System is null."));
	}

	FResolvedInput Resolved;
	FString Error;
	if (!ResolveInput(*System, Input, Resolved, Error))
	{
		return RaiseError<void>(Error);
	}

	if (UE::Niagara::AssetOperations::CanResetInputToBase(*System, Input))
	{
		if (!UE::Niagara::AssetOperations::ResetInputToBase(*System, Input, bShouldTransact))
		{
			return RaiseError<void>(FString::Printf(TEXT("%s could not be reset to the parent emitter's value."), *DescribeInput(*Resolved.Module, Input)));
		}

		System->RequestCompile(false);
	}
}

