// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetOperations/NiagaraStatelessAssetOperations.h"

#include "Engine/Engine.h"
#include "NiagaraEditorUtilities.h"
#include "NiagaraEmitterEditorData.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraStackEditorData.h"
#include "NiagaraSystem.h"
#include "ScopedTransaction.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessEmitterTemplate.h"
#include "Stateless/NiagaraStatelessModule.h"
#include "Stateless/NiagaraStatelessSpawnInfo.h"
#include "ViewModels/Stack/NiagaraStackStatelessEmitterSimulateGroup.h"

#define LOCTEXT_NAMESPACE "NiagaraStatelessAssetOperations"

namespace UE::Niagara::AssetOperations
{
namespace Private
{
	/** The stack editor data the lightweight stack reads, held by the handle's standard emitter. */
	UNiagaraStackEditorData* FindStackEditorData(const UNiagaraStatelessModule& Module)
	{
		const UNiagaraStatelessEmitter* Emitter = Module.GetTypedOuter<UNiagaraStatelessEmitter>();
		UNiagaraSystem* System = Emitter ? Emitter->GetTypedOuter<UNiagaraSystem>() : nullptr;
		if (System == nullptr)
		{
			return nullptr;
		}
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (Handle.GetStatelessEmitter() == Emitter)
			{
				// GetEmitterData is null in stateless mode; the emitter view model reads the instance directly.
				const FVersionedNiagaraEmitterData* EmitterData = Handle.GetInstance().GetEmitterData();
				const UNiagaraEmitterEditorData* EditorData = EmitterData ? Cast<UNiagaraEmitterEditorData>(EmitterData->GetEditorData()) : nullptr;
				return EditorData ? &EditorData->GetStackEditorData() : nullptr;
			}
		}
		return nullptr;
	}

	void RequestCompileFor(UNiagaraStatelessEmitter& Emitter)
	{
		if (UNiagaraSystem* System = Emitter.GetTypedOuter<UNiagaraSystem>())
		{
			System->RequestCompile(false);
		}
	}
} // namespace Private

FOnStatelessEmitterChanged& OnStatelessEmitterChanged()
{
	static FOnStatelessEmitterChanged Delegate;
	return Delegate;
}

void FinishStatelessEmitterChange(UNiagaraStatelessEmitter& Emitter)
{
	// Compile first: a listening view model's refresh compiles only when no request is outstanding.
	Private::RequestCompileFor(Emitter);
	OnStatelessEmitterChanged().Broadcast(Emitter);
}

void FinishSpawnInfosChange(UNiagaraStatelessEmitter& Emitter)
{
	// Rows rebuild before the post, which makes the details panel read them; a resize left the old rows on freed storage.
	FinishStatelessEmitterChange(Emitter);

	// Dispatched through UObject so the call cannot bind directly to the emitter's unexported override.
	FPropertyChangedEvent ChangeEvent(FindFProperty<FProperty>(UNiagaraStatelessEmitter::StaticClass(), TEXT("SpawnInfos")), EPropertyChangeType::ValueSet);
	static_cast<UObject&>(Emitter).PostEditChangeProperty(ChangeEvent);
}

FText MakeSpawnInfoTransactionText(const FText& Action, const UNiagaraStatelessEmitter& Emitter, ENiagaraStatelessSpawnInfoType Type)
{
	return FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(Action, &Emitter, StaticEnum<ENiagaraStatelessSpawnInfoType>()->GetDisplayNameTextByValue(int64(Type)));
}

FGuid CreateSpawnInfo(UNiagaraStatelessEmitter& Emitter, const FNiagaraStatelessSpawnInfo& InitialValue, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(MakeSpawnInfoTransactionText(LOCTEXT("CreateSpawnInfo", "Add new spawn data"), Emitter, InitialValue.Type), bShouldTransact);
	Emitter.Modify();
	FNiagaraStatelessSpawnInfo& SpawnInfo = Emitter.AddSpawnInfo();
	const FGuid NewSourceId = SpawnInfo.SourceId;
	SpawnInfo = InitialValue;
	SpawnInfo.SourceId = NewSourceId;
	if (bFinishChange)
	{
		FinishSpawnInfosChange(Emitter);
	}
	return NewSourceId;
}

void SetSpawnInfo(UNiagaraStatelessEmitter& Emitter, FNiagaraStatelessSpawnInfo& Target, const FNiagaraStatelessSpawnInfo& NewValue, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(MakeSpawnInfoTransactionText(LOCTEXT("SetSpawnInfo", "Change spawn data"), Emitter, NewValue.Type), bShouldTransact);
	Emitter.Modify();
	const FGuid SourceId = Target.SourceId;
	Target = NewValue;
	Target.SourceId = SourceId;
	if (bFinishChange)
	{
		FinishSpawnInfosChange(Emitter);
	}
}

bool RemoveSpawnInfo(UNiagaraStatelessEmitter& Emitter, const FGuid& SourceId, bool bShouldTransact, bool bFinishChange)
{
	const FNiagaraStatelessSpawnInfo* SpawnInfo = Emitter.FindSpawnInfoBySourceId(SourceId);
	if (SpawnInfo == nullptr)
	{
		return false;
	}
	const FScopedTransaction Transaction(MakeSpawnInfoTransactionText(LOCTEXT("RemoveSpawnInfo", "Delete spawn data"), Emitter, SpawnInfo->Type), bShouldTransact);
	Emitter.Modify();
	FGuid SourceIdToRemove = SourceId;
	Emitter.RemoveSpawnInfoBySourceId(SourceIdToRemove);
	if (bFinishChange)
	{
		FinishSpawnInfosChange(Emitter);
	}
	return true;
}

void SetEmitterTemplate(UNiagaraStatelessEmitter& Emitter, UNiagaraStatelessEmitterTemplate& Template, bool bShouldTransact)
{
	const FScopedTransaction Transaction(FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(LOCTEXT("SetEmitterTemplate", "Set emitter template"), &Emitter, FText()), bShouldTransact);
	Emitter.Modify();
	Emitter.SetEmitterTemplate(&Template);
}

void SetEmitterState(UNiagaraStatelessEmitter& Emitter, const FNiagaraEmitterStateData& State, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(LOCTEXT("SetEmitterState", "Change emitter state"), &Emitter, FText()), bShouldTransact);
	Emitter.Modify();
	Emitter.SetEmitterState(State);
	if (bFinishChange)
	{
		FinishStatelessEmitterChange(Emitter);
	}
}

void SetModuleEnabled(UNiagaraStatelessModule& Module, bool bEnabled, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(LOCTEXT("SetModuleEnabled", "Change module enabled"), &Module, FText()), bShouldTransact);
	Module.Modify();
	Module.SetIsModuleEnabled(bEnabled);
	FPropertyChangedEvent ChangeEvent(FindFProperty<FProperty>(UNiagaraStatelessModule::StaticClass(), UNiagaraStatelessModule::PrivateMemberNames::bModuleEnabled), EPropertyChangeType::ValueSet);
	Module.PostEditChangeProperty(ChangeEvent);
	if (bFinishChange)
	{
		if (UNiagaraStatelessEmitter* Emitter = Module.GetTypedOuter<UNiagaraStatelessEmitter>())
		{
			FinishStatelessEmitterChange(*Emitter);
		}
	}
}

void RemoveModule(UNiagaraStatelessModule& Module, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(LOCTEXT("RemoveModule", "Delete module"), &Module, FText()), bShouldTransact);
	// Hidden before the notification rebuilds the stack, so the module leaves it and returns to the add menu for every caller.
	if (UNiagaraStackEditorData* StackEditorData = Private::FindStackEditorData(Module))
	{
		StackEditorData->Modify();
		StackEditorData->SetStatelessModuleShowWhenDisabled(UNiagaraStackStatelessModuleItem::GenerateStackEditorDataKey(&Module), false);
	}
	Module.Modify();
	UEngine::FCopyPropertiesForUnrelatedObjectsParams CopyParams;
	CopyParams.bDoDelta = false;
	UEngine::CopyPropertiesForUnrelatedObjects(Module.GetClass()->GetDefaultObject(), &Module, CopyParams);
	// Reset state may depend on what PostInitProperties derives.
	Module.PostInitProperties();
	Module.SetIsModuleEnabled(false);
	Module.PostEditChange();
	if (bFinishChange)
	{
		if (UNiagaraStatelessEmitter* Emitter = Module.GetTypedOuter<UNiagaraStatelessEmitter>())
		{
			FinishStatelessEmitterChange(*Emitter);
		}
	}
}

void EditDistribution(UObject& Owner, FProperty& RootProperty, FProperty& DistributionProperty, const FText& Action, TFunctionRef<void()> Edit, bool bShouldTransact, bool bFinishChange)
{
	const FScopedTransaction Transaction(FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(Action, &Owner, DistributionProperty.GetDisplayNameText()), bShouldTransact);
	Owner.Modify();
	Edit();
	// Named as the details panel names a nested edit, so the distribution's own post-edit (array time ranges) finds it.
	FPropertyChangedEvent ChangeEvent(&DistributionProperty, EPropertyChangeType::ValueSet);
	ChangeEvent.SetActiveMemberProperty(&RootProperty);
	Owner.PostEditChangeProperty(ChangeEvent);
	if (!bFinishChange)
	{
		return;
	}
	UNiagaraStatelessEmitter* Emitter = Cast<UNiagaraStatelessEmitter>(&Owner);
	Emitter = Emitter ? Emitter : Owner.GetTypedOuter<UNiagaraStatelessEmitter>();
	if (Emitter != nullptr)
	{
		FinishStatelessEmitterChange(*Emitter);
	}
	else if (UNiagaraSystem* System = Owner.GetTypedOuter<UNiagaraSystem>())
	{
		System->RequestCompile(false);
	}
}

} // namespace UE::Niagara::AssetOperations

#undef LOCTEXT_NAMESPACE
