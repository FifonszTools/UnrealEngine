// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ViewModels/Stack/NiagaraStackStatelessEmitterSpawnGroup.h"

#include "AssetOperations/NiagaraStatelessAssetOperations.h"
#include "NiagaraTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "IDetailTreeNode.h"
#include "NiagaraEditorStyle.h"
#include "NiagaraEditorUtilities.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Stateless/NiagaraDistributionPropertyCustomization.h"
#include "Stateless/NiagaraDistributionIntPropertyCustomization.h"
#include "Stateless/NiagaraSpawnInfoPropertyCustomization.h"
#include "Stateless/NiagaraStatelessDistribution.h"
#include "Stateless/NiagaraStatelessEmitter.h"
#include "Stateless/NiagaraStatelessModule.h"
#include "Styling/AppStyle.h"
#include "ViewModels/NiagaraParameterPanelViewModel.h"
#include "ViewModels/NiagaraSystemSelectionViewModel.h"
#include "ViewModels/NiagaraSystemViewModel.h"
#include "ViewModels/Stack/NiagaraStackItemPropertyHeaderValueShared.h"
#include "ViewModels/Stack/NiagaraStackObject.h"
#include "ViewModels/Stack/NiagaraStackStatelessCommon.h"
#include "NiagaraClipboard.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraStackStatelessEmitterSpawnGroup)

#define LOCTEXT_NAMESPACE "NiagaraEmitterStatelessSpawnGroup"

namespace NiagaraStackStatelessEmitterSpawnGroupPrivate
{
	TOptional<FNiagaraStatelessSpawnInfo> ConvertPortableValue(const FNiagaraClipboardPortableValue& PortableValue)
	{
		TOptional<FNiagaraStatelessSpawnInfo> ReturnValue;

		FNiagaraStatelessSpawnInfo TempSpawnInfo;
		if (PortableValue.TryUpdateStructValue(*FNiagaraStatelessSpawnInfo::StaticStruct(), reinterpret_cast<uint8*>(&TempSpawnInfo)))
		{
			ReturnValue = TempSpawnInfo;
		}
		return ReturnValue;
	}

	bool TestCanPaste(UNiagaraStatelessEmitter* StatelessEmitter, const UNiagaraClipboardContent* ClipboardContent, FText& OutMessage)
	{
		if (StatelessEmitter)
		{
			for (const FNiagaraClipboardPortableValue& PortableValue : ClipboardContent->PortableValues)
			{
				if (ConvertPortableValue(PortableValue).IsSet())
				{
					OutMessage = LOCTEXT("CanPasteSpawnInfo", "Paste spawn info(s).");
					return true;
				}
			}
		}

		OutMessage = LOCTEXT("CanPasteSpawnInfoUnsupported", "Incompatible or no data to paste.");
		return false;
	}

	TArray<ENiagaraDistributionMode> GetDistributionModes(const FNiagaraStatelessSpawnInfo& SpawnInfo)
	{
		TArray<ENiagaraDistributionMode> Modes;
		FNiagaraDistributionBase::ForEachDistribution(FNiagaraStatelessSpawnInfo::StaticStruct(), static_cast<const void*>(&SpawnInfo), [&Modes](const FNiagaraDistributionBase& Distribution) { Modes.Add(Distribution.Mode); });
		return Modes;
	}

	FText GetPasteTransactionText(const UNiagaraStatelessEmitter* StatelessEmitter)
	{
		return FNiagaraEditorUtilities::MakeEmitterObjectTransactionText(LOCTEXT("PasteSpawnInfoTransaction", "Paste spawn info(s)"), StatelessEmitter, FText());
	}

	bool Paste(UNiagaraStatelessEmitter* StatelessEmitter, const UNiagaraClipboardContent* ClipboardContent)
	{
		bool bHasPastedValues = false;
		if (StatelessEmitter)
		{
			for (const FNiagaraClipboardPortableValue& PortableValue : ClipboardContent->PortableValues)
			{
				TOptional<FNiagaraStatelessSpawnInfo> NewSpawnInfo = ConvertPortableValue(PortableValue);
				if (NewSpawnInfo.IsSet())
				{
					bHasPastedValues = true;
					UE::Niagara::AssetOperations::CreateSpawnInfo(*StatelessEmitter, NewSpawnInfo.GetValue(), false, false);
				}
			}

			if (bHasPastedValues)
			{
				UE::Niagara::AssetOperations::FinishSpawnInfosChange(*StatelessEmitter);
			}
		}

		return bHasPastedValues;
	}
}

class FNiagaraStatelessEmitterAddSpawnInfoAction : public INiagaraStackItemGroupAddAction
{
public:
	explicit FNiagaraStatelessEmitterAddSpawnInfoAction(ENiagaraStatelessSpawnInfoType InSpawnInfoType)
		: SpawnInfoType(InSpawnInfoType)
		, DisplayName(UNiagaraStackStatelessEmitterSpawnItem::GetDisplayName(InSpawnInfoType))
	{
	}

	ENiagaraStatelessSpawnInfoType GetSpawnInfoType() const { return SpawnInfoType; }

	virtual TArray<FString> GetCategories() const override { return Categories; }
	virtual FText GetDisplayName() const override { return DisplayName; }
	virtual FText GetDescription() const override { return FText(); }
	virtual FText GetKeywords() const override { return FText(); }
	virtual TOptional<FNiagaraFavoritesActionData> GetFavoritesData() const override { return TOptional<FNiagaraFavoritesActionData>(); }
	virtual bool IsInLibrary() const override { return true; }
	virtual FNiagaraActionSourceData GetSourceData() const override { return FNiagaraActionSourceData(); }
	virtual TOptional<FSoftObjectPath> GetPreviewMoviePath() const override { return {}; }

private:
	ENiagaraStatelessSpawnInfoType SpawnInfoType;
	TWeakObjectPtr<UNiagaraStatelessModule> StatelessModuleWeak;
	TArray<FString> Categories;
	FText DisplayName;
};

class FNiagaraStackStatelessEmitterSpawnGroupAddUtilities : public TNiagaraStackItemGroupAddUtilities<FGuid>
{
public:
	FNiagaraStackStatelessEmitterSpawnGroupAddUtilities(UNiagaraStatelessEmitter* StatelessEmitter, TSharedRef<FNiagaraSystemViewModel> SystemViewModel, FOnItemAdded InOnItemAdded)
		: TNiagaraStackItemGroupAddUtilities(LOCTEXT("AddUtilitiesName", "Spawn Data"), EAddMode::AddFromAction, true, false, InOnItemAdded)
	{
		StatelessEmitterWeak = StatelessEmitter;
		SystemViewModelWeak = SystemViewModel;
	}

	virtual void AddItemDirectly() override 
	{ 
		unimplemented();
	}

	virtual void GenerateAddActions(TArray<TSharedRef<INiagaraStackItemGroupAddAction>>& OutAddActions, const FNiagaraStackItemGroupAddOptions& AddProperties) const override
	{
		OutAddActions.Emplace(MakeShared<FNiagaraStatelessEmitterAddSpawnInfoAction>(ENiagaraStatelessSpawnInfoType::Burst));
		OutAddActions.Emplace(MakeShared<FNiagaraStatelessEmitterAddSpawnInfoAction>(ENiagaraStatelessSpawnInfoType::Rate));
	}

	virtual void ExecuteAddAction(TSharedRef<INiagaraStackItemGroupAddAction> AddAction, int32 TargetIndex) override
	{
		UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
		if (StatelessEmitter != nullptr)
		{
			TSharedRef<FNiagaraStatelessEmitterAddSpawnInfoAction> AddSpawnInfoAction = StaticCastSharedRef<FNiagaraStatelessEmitterAddSpawnInfoAction>(AddAction);

			FNiagaraStatelessSpawnInfo InitialValue;
			InitialValue.Type = AddSpawnInfoAction->GetSpawnInfoType();
			FScopedTransaction ScopedTransaction(UE::Niagara::AssetOperations::MakeSpawnInfoTransactionText(LOCTEXT("AddNewSpawnInfoTransaction", "Add new spawn data"), *StatelessEmitter, InitialValue.Type));
			const FGuid AddedId = UE::Niagara::AssetOperations::CreateSpawnInfo(*StatelessEmitter, InitialValue, false);
			// Selected here because the add's notification can rebuild the stack, finalizing the group.
			if (TSharedPtr<FNiagaraSystemViewModel> SystemViewModel = SystemViewModelWeak.Pin())
			{
				SystemViewModel->GetSelectionViewModel()->EmptySelection();
				SystemViewModel->GetSelectionViewModel()->AddEntryToSelectionBySelectionIdDeferred(AddedId);
			}
			OnItemAdded.ExecuteIfBound(AddedId);
		}
	}

private:
	TWeakObjectPtr<UNiagaraStatelessEmitter> StatelessEmitterWeak;
	TWeakPtr<FNiagaraSystemViewModel> SystemViewModelWeak;
};

void UNiagaraStackStatelessEmitterSpawnGroup::Initialize(FRequiredEntryData InRequiredEntryData, UNiagaraStatelessEmitter* InStatelessEmitter)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackStatelessEmitterSpawnGroup::Initialize, NiagaraChannel);

	AddUtilities = MakeShared<FNiagaraStackStatelessEmitterSpawnGroupAddUtilities>(InStatelessEmitter, InRequiredEntryData.SystemViewModel,
		FNiagaraStackStatelessEmitterSpawnGroupAddUtilities::FOnItemAdded::CreateUObject(this, &UNiagaraStackStatelessEmitterSpawnGroup::OnSpawnInfoAdded));
	Super::Initialize(
		InRequiredEntryData,
		LOCTEXT("EmitterStatelessSpawningGroupDisplayName", "Spawn"),
		LOCTEXT("EmitterStatelessSpawningGroupToolTip", "Data related to spawning particles"),
		AddUtilities.Get());
	StatelessEmitterWeak = InStatelessEmitter;
}

const FSlateBrush* UNiagaraStackStatelessEmitterSpawnGroup::GetIconBrush() const
{
	return FNiagaraEditorStyle::Get().GetBrush("NiagaraEditor.Stateless.SpawnIcon");
}

void UNiagaraStackStatelessEmitterSpawnGroup::RefreshChildrenInternal(const TArray<UNiagaraStackEntry*>& CurrentChildren, TArray<UNiagaraStackEntry*>& NewChildren, TArray<FStackIssue>& NewIssues)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackStatelessEmitterSpawnGroup::RefreshChildrenInternal, NiagaraChannel);

	Super::RefreshChildrenInternal(CurrentChildren, NewChildren, NewIssues);

	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (StatelessEmitter != nullptr)
	{
		for (int32 SpawnInfoIndex = 0; SpawnInfoIndex < StatelessEmitter->GetNumSpawnInfos(); SpawnInfoIndex++)
		{
			UNiagaraStackStatelessEmitterSpawnItem* SpawningItem = FindCurrentChildOfTypeByPredicate<UNiagaraStackStatelessEmitterSpawnItem>(CurrentChildren,
				[StatelessEmitter, SpawnInfoIndex](const UNiagaraStackStatelessEmitterSpawnItem* CurrentChild)
			{ 
				return
					CurrentChild->GetStatelessEmitter() == StatelessEmitter &&
					CurrentChild->GetIndex() == SpawnInfoIndex &&
					CurrentChild->GetSourceId() == StatelessEmitter->GetSpawnInfoByIndex(SpawnInfoIndex)->SourceId;
			});
			if (SpawningItem == nullptr)
			{
				SpawningItem = NewObject<UNiagaraStackStatelessEmitterSpawnItem>(this);
				SpawningItem->Initialize(CreateDefaultChildRequiredData(), StatelessEmitter, SpawnInfoIndex);
				SpawningItem->OnRequestDelete().BindUObject(this, &UNiagaraStackStatelessEmitterSpawnGroup::OnChildRequestDelete);
			}
			NewChildren.Add(SpawningItem);
		}
	}
}

void UNiagaraStackStatelessEmitterSpawnGroup::OnSpawnInfoAdded(FGuid AddedItemId)
{
	// The add's notification may already have rebuilt the stack.
	if (IsFinalized())
	{
		return;
	}
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (StatelessEmitter != nullptr)
	{
		OnDataObjectModified().Broadcast({ StatelessEmitter }, ENiagaraDataObjectChange::Changed);
	}
	RefreshChildren();
}

void UNiagaraStackStatelessEmitterSpawnGroup::OnChildRequestDelete(FGuid DeleteItemId)
{
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (StatelessEmitter != nullptr)
	{
		if (UE::Niagara::AssetOperations::RemoveSpawnInfo(*StatelessEmitter, DeleteItemId, false) && !IsFinalized())
		{
			RefreshChildren();
		}
	}
}

bool UNiagaraStackStatelessEmitterSpawnGroup::TestCanPasteWithMessage(const UNiagaraClipboardContent* ClipboardContent, FText& OutMessage) const
{
	return NiagaraStackStatelessEmitterSpawnGroupPrivate::TestCanPaste(GetStatelessEmitter(), ClipboardContent, OutMessage);
}

FText UNiagaraStackStatelessEmitterSpawnGroup::GetPasteTransactionText(const UNiagaraClipboardContent* ClipboardContent) const
{
	return NiagaraStackStatelessEmitterSpawnGroupPrivate::GetPasteTransactionText(GetStatelessEmitter());
}

void UNiagaraStackStatelessEmitterSpawnGroup::Paste(const UNiagaraClipboardContent* ClipboardContent, FText& OutPasteWarning)
{
	UNiagaraStatelessEmitter* StatelessEmitter = GetStatelessEmitter();
	if (NiagaraStackStatelessEmitterSpawnGroupPrivate::Paste(StatelessEmitter, ClipboardContent) && !IsFinalized())
	{
		OnDataObjectModified().Broadcast({ StatelessEmitter }, ENiagaraDataObjectChange::Changed);
		RefreshChildren();
	}
}

void UNiagaraStackStatelessEmitterSpawnItem::Initialize(FRequiredEntryData InRequiredEntryData, UNiagaraStatelessEmitter* InStatelessEmitter, int32 InIndex)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackStatelessEmitterSpawnItem::Initialize, NiagaraChannel);

	Super::Initialize(InRequiredEntryData, FString::Printf(TEXT("StatelessEmitterSpawnItem-%i"), InIndex));
	StatelessEmitterWeak = InStatelessEmitter;
	Index = InIndex;
	if (const FNiagaraStatelessSpawnInfo* SpawnInfo = InStatelessEmitter->GetSpawnInfoByIndex(InIndex))
	{
		SourceId = SpawnInfo->SourceId;
	}
	OnDataObjectModified().AddUObject(this, &UNiagaraStackStatelessEmitterSpawnItem::OnSpawnInfoModified);
}

FText UNiagaraStackStatelessEmitterSpawnItem::GetDisplayName(ENiagaraStatelessSpawnInfoType SpawnInfoType)
{
	switch (SpawnInfoType)
	{
		case ENiagaraStatelessSpawnInfoType::Burst:	return LOCTEXT("EmitterSpawnBurstDisplayName", "Spawn Burst Instantaneous");
		case ENiagaraStatelessSpawnInfoType::Rate:	return LOCTEXT("EmitterSpawnRateDisplayName", "Spawn Rate");
		default:									checkNoEntry();	return LOCTEXT("EmitterSpawnUnknownDisplayName", "Unknown");
	}
}

FText UNiagaraStackStatelessEmitterSpawnItem::GetTooltipText(ENiagaraStatelessSpawnInfoType SpawnInfoType)
{
	switch (SpawnInfoType)
	{
		case ENiagaraStatelessSpawnInfoType::Burst:	return LOCTEXT("EmitterSpawnBurstTooltpText", "Spawns a burst of particles instantaneously.");
		case ENiagaraStatelessSpawnInfoType::Rate:	return LOCTEXT("EmitterSpawnRateTooltpText", "Spawns particles continuously at a particular rate.");
		default:									checkNoEntry();	return LOCTEXT("EmitterSpawnUnknownTooltpText", "Unknown");
	}
}


FText UNiagaraStackStatelessEmitterSpawnItem::GetDisplayName() const
{
	const FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	const ENiagaraStatelessSpawnInfoType SpawnInfoType = SpawnInfo ? SpawnInfo->Type : ENiagaraStatelessSpawnInfoType::Burst;
	return GetDisplayName(SpawnInfoType);
}

FText UNiagaraStackStatelessEmitterSpawnItem::GetTooltipText() const
{
	const FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	const ENiagaraStatelessSpawnInfoType SpawnInfoType = SpawnInfo ? SpawnInfo->Type : ENiagaraStatelessSpawnInfoType::Burst;
	return GetTooltipText(SpawnInfoType);
}

FGuid UNiagaraStackStatelessEmitterSpawnItem::GetSelectionId() const
{
	return SourceId;
}

bool UNiagaraStackStatelessEmitterSpawnItem::TestCanCopyWithMessage(FText& OutMessage) const
{
	if (FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo())
	{
		OutMessage = LOCTEXT("CanCopyStatelessSpawnInfo", "Copy spawn info to the clipboard.");
		return true;
	}
	OutMessage = LOCTEXT("CanCopyStatelessSpawnInfoUnsupported", "This spawn info does not support copy.");
	return false;
}

void UNiagaraStackStatelessEmitterSpawnItem::Copy(UNiagaraClipboardContent* ClipboardContent) const
{
	if (FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo())
	{
		ClipboardContent->PortableValues.Emplace(
			FNiagaraClipboardPortableValue::CreateFromStructValue(*FNiagaraStatelessSpawnInfo::StaticStruct(), reinterpret_cast<uint8*>(SpawnInfo))
		);
	}
}

bool UNiagaraStackStatelessEmitterSpawnItem::TestCanPasteWithMessage(const UNiagaraClipboardContent* ClipboardContent, FText& OutMessage) const
{
	return NiagaraStackStatelessEmitterSpawnGroupPrivate::TestCanPaste(GetStatelessEmitter(), ClipboardContent, OutMessage);
}

FText UNiagaraStackStatelessEmitterSpawnItem::GetPasteTransactionText(const UNiagaraClipboardContent* ClipboardContent) const
{
	return NiagaraStackStatelessEmitterSpawnGroupPrivate::GetPasteTransactionText(GetStatelessEmitter());
}

void UNiagaraStackStatelessEmitterSpawnItem::Paste(const UNiagaraClipboardContent* ClipboardContent, FText& OutPasteWarning)
{
	UNiagaraStatelessEmitter* StatelessEmitter = GetStatelessEmitter();
	if (NiagaraStackStatelessEmitterSpawnGroupPrivate::Paste(StatelessEmitter, ClipboardContent))
	{
		UNiagaraStackStatelessEmitterSpawnGroup* SpawnGroup = GetTypedOuter<UNiagaraStackStatelessEmitterSpawnGroup>();
		if (SpawnGroup && !SpawnGroup->IsFinalized())
		{
			SpawnGroup->OnDataObjectModified().Broadcast({ StatelessEmitter }, ENiagaraDataObjectChange::Changed);
			SpawnGroup->RefreshChildren();
		}
	}
}

bool UNiagaraStackStatelessEmitterSpawnItem::TestCanDeleteWithMessage(FText& OutCanDeleteMessage) const
{
	OutCanDeleteMessage = LOCTEXT("DeleteSpawnDataMessage", "Delete this spawn data.");
	return true;
}

FText UNiagaraStackStatelessEmitterSpawnItem::GetDeleteTransactionText() const
{
	const UNiagaraStatelessEmitter* StatelessEmitter = GetStatelessEmitter();
	const FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	const FText Action = LOCTEXT("DeleteSpawnTransaction", "Delete spawn data");
	return StatelessEmitter && SpawnInfo ? UE::Niagara::AssetOperations::MakeSpawnInfoTransactionText(Action, *StatelessEmitter, SpawnInfo->Type) : Action;
}

void UNiagaraStackStatelessEmitterSpawnItem::Delete()
{
	if (IsReadOnly() == false)
	{
		OnRequestDeleteDelegate.ExecuteIfBound(SourceId);
	}
}

bool UNiagaraStackStatelessEmitterSpawnItem::SupportsChangeEnabled() const
{
	return true;
}

bool UNiagaraStackStatelessEmitterSpawnItem::GetIsEnabled() const
{
	const FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	return SpawnInfo ? SpawnInfo->bEnabled : false;
}

void UNiagaraStackStatelessEmitterSpawnItem::GetHeaderValueHandlers(TArray<TSharedRef<INiagaraStackItemHeaderValueHandler>>& OutHeaderValueHandlers) const
{
	if (GetSpawnInfo() != nullptr)
	{
		OutHeaderValueHandlers.Append(HeaderValueHandlers);
	}
}

const UNiagaraStackEntry::FCollectedUsageData& UNiagaraStackStatelessEmitterSpawnItem::GetCollectedUsageData() const
{
	if (CachedCollectedUsageData.IsSet() == false)
	{
		CachedCollectedUsageData = FCollectedUsageData();

		INiagaraParameterPanelViewModel* ParamVM = GetSystemViewModel()->GetParameterPanelViewModel();
		FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
		UNiagaraStatelessEmitter* StatelessEmitter = GetStatelessEmitter();
		if (StatelessEmitter && SpawnInfo && ParamVM)
		{
			StatelessEmitter->GatherSimulationAttributeReferences(
				*SpawnInfo,
				[this, &ParamVM](FName WhereForm, const FNiagaraVariableBase& Variable, bool bRead, bool bWrite)
				{
					if (ParamVM->IsVariableSelected(Variable))
					{
						CachedCollectedUsageData.GetValue().bHasReferencedParameterRead |= bRead;
						CachedCollectedUsageData.GetValue().bHasReferencedParameterWrite |= bWrite;
					}
				}
			);
		}
	}

	return CachedCollectedUsageData.GetValue();
}
void UNiagaraStackStatelessEmitterSpawnItem::RefreshChildrenInternal(const TArray<UNiagaraStackEntry*>& CurrentChildren, TArray<UNiagaraStackEntry*>& NewChildren, TArray<FStackIssue>& NewIssues)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL(UNiagaraStackStatelessEmitterSpawnItem::RefreshChildrenInternal, NiagaraChannel);

	Super::RefreshChildrenInternal(CurrentChildren, NewChildren, NewIssues);

	FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	if (SpawnInfo != nullptr)
	{
		uint8* SpawnInfoPtr = reinterpret_cast<uint8*>(SpawnInfo);
		const bool bSpawnInfoMemoryChanged = SpawnInfoStructOnScope.IsValid() == false || SpawnInfoStructOnScope->GetStructMemory() != SpawnInfoPtr;
		if (bSpawnInfoMemoryChanged)
		{
			SpawnInfoStructOnScope = MakeShared<FStructOnScope>(FNiagaraStatelessSpawnInfo::StaticStruct(), SpawnInfoPtr);
		}

		// The distribution rows lay out their widgets for the mode they were built with, and an edit outside the row does not notify them.
		TArray<ENiagaraDistributionMode> DistributionModes = NiagaraStackStatelessEmitterSpawnGroupPrivate::GetDistributionModes(*SpawnInfo);

		UNiagaraStackObject* SpawnInfoObject = SpawnInfoObjectWeak.Get();
		UObject* StatelessEmitterObject = StatelessEmitterWeak.Get();
		if (SpawnInfoObject == nullptr || SpawnInfoObject->GetObject() != StatelessEmitterObject ||
			SpawnInfoObject->GetDisplayedStruct().IsValid() == false || SpawnInfoObject->GetDisplayedStruct()->GetStructMemory() != SpawnInfoPtr ||
			DistributionModes != SpawnInfoObjectDistributionModes)
		{
			const bool bIsInTopLevelStruct = true;
			const bool bHideTopLevelCategories = FNiagaraStackStatelessCommon::ShouldHideTopLevelCategories(FNiagaraStatelessSpawnInfo::StaticStruct());

			SpawnInfoObject = NewObject<UNiagaraStackObject>(this);
			SpawnInfoObject->Initialize(CreateDefaultChildRequiredData(), StatelessEmitterObject, SpawnInfoStructOnScope.ToSharedRef(), TEXT("SpawnInfo"), bIsInTopLevelStruct, bHideTopLevelCategories, GetStackEditorDataKey());
			SpawnInfoObject->SetOnFilterDetailNodes(
				FNiagaraStackObjectShared::FOnFilterDetailNodes::CreateStatic(&UNiagaraStackStatelessEmitterSpawnItem::FilterDetailNodes),
				UNiagaraStackObject::EDetailNodeFilterMode::FilterAllNodes);
			SpawnInfoObject->RegisterInstancedCustomPropertyLayout(FNiagaraStatelessSpawnInfo::StaticStruct(), FOnGetDetailCustomizationInstance::CreateStatic(&FNiagaraSpawnInfoDetailCustomization::MakeInstance));

			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionFloat::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeFloatInstance, StatelessEmitterObject));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionVector2::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeVector2Instance));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionVector3::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeVector3Instance));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionColor::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeColorInstance));
			SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionRangeFloat::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeFloatInstance, StatelessEmitterObject));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionRangeVector2::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeVector2Instance));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionRangeVector3::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeVector3Instance));
			//SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionRangeColor::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionPropertyCustomization::MakeColorInstance));
			SpawnInfoObject->RegisterInstancedCustomPropertyTypeLayout(FNiagaraDistributionRangeInt::StaticStruct()->GetFName(), FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FNiagaraDistributionIntPropertyCustomization::MakeIntInstance, StatelessEmitterObject));

			SpawnInfoObjectWeak = SpawnInfoObject;
			SpawnInfoObjectDistributionModes = MoveTemp(DistributionModes);
		}
		NewChildren.Add(SpawnInfoObject);

		// The handlers keep the struct memory they were generated with, so a reallocation has to regenerate them.
		if (bGeneratedHeaderValueHandlers == false || bSpawnInfoMemoryChanged)
		{
			bGeneratedHeaderValueHandlers = true;
			HeaderValueHandlers.Empty();
			FNiagaraStackItemPropertyHeaderValueShared::GenerateHeaderValueHandlers(*StatelessEmitterObject, (uint8*)SpawnInfo, *SpawnInfo->StaticStruct(), FSimpleDelegate::CreateUObject(this, &UNiagaraStackStatelessEmitterSpawnItem::OnHeaderValueChanged), HeaderValueHandlers);
		}
		else
		{
			for (TSharedRef<FNiagaraStackItemPropertyHeaderValue> HeaderValueHandler : HeaderValueHandlers)
			{
				HeaderValueHandler->Refresh();
			}
		}
	}
	else
	{
		SpawnInfoStructOnScope.Reset();
		SpawnInfoObjectWeak.Reset();
		SpawnInfoObjectDistributionModes.Reset();
		HeaderValueHandlers.Empty();
	}
}

void UNiagaraStackStatelessEmitterSpawnItem::SetIsEnabledInternal(bool bInIsEnabled)
{
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
	if (StatelessEmitter && SpawnInfo && SpawnInfo->bEnabled != bInIsEnabled)
	{
		FScopedTransaction ScopedTransaction(UE::Niagara::AssetOperations::MakeSpawnInfoTransactionText(LOCTEXT("ChangeStatelessSpawnInfoEnabledTransaction", "Change spawn info enabled"), *StatelessEmitter, SpawnInfo->Type));
		FNiagaraStatelessSpawnInfo NewValue = *SpawnInfo;
		NewValue.bEnabled = bInIsEnabled;
		// Finished locally, since the operation's notification rebuilds every stack, finalizing rows a multi-selection loop still holds;
		// a row an earlier edit in the loop already finalized has nothing local to refresh, so the notification must.
		const bool bRowFinalized = IsFinalized();
		UE::Niagara::AssetOperations::SetSpawnInfo(*StatelessEmitter, *SpawnInfo, NewValue, false, bRowFinalized);
		if (bRowFinalized)
		{
			return;
		}
		static_cast<UObject*>(StatelessEmitter)->PostEditChange();

		TArray<UObject*> ChangedObjects;
		ChangedObjects.Add(StatelessEmitter);
		OnDataObjectModified().Broadcast(ChangedObjects, ENiagaraDataObjectChange::Changed);

		RefreshChildren();
	}
}

FNiagaraStatelessSpawnInfo* UNiagaraStackStatelessEmitterSpawnItem::GetSpawnInfo() const
{
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (StatelessEmitter != nullptr && Index >= 0 && Index < StatelessEmitter->GetNumSpawnInfos())
	{
		return StatelessEmitter->GetSpawnInfoByIndex(Index);
	}
	return nullptr;
}

void UNiagaraStackStatelessEmitterSpawnItem::FilterDetailNodes(const TArray<TSharedRef<IDetailTreeNode>>& InSourceNodes, TArray<TSharedRef<IDetailTreeNode>>& OutFilteredNodes)
{
	for (const TSharedRef<IDetailTreeNode>& SourceNode : InSourceNodes)
	{
		bool bIncludeNode = true;
		if (SourceNode->GetNodeType() == EDetailNodeType::Item)
		{
			TSharedPtr<IPropertyHandle> NodePropertyHandle = SourceNode->CreatePropertyHandle();
			if (NodePropertyHandle.IsValid() && (NodePropertyHandle->HasMetaData("HideInStack") || NodePropertyHandle->HasMetaData("ShowInStackItemHeader")))
			{
				bIncludeNode = false;
			}
		}
		if (bIncludeNode)
		{
			OutFilteredNodes.Add(SourceNode);
		}
	}
}

void UNiagaraStackStatelessEmitterSpawnItem::OnHeaderValueChanged()
{
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (StatelessEmitter != nullptr)
	{
		TArray<UObject*> ChangedObjects;
		ChangedObjects.Add(StatelessEmitter);
		OnDataObjectModified().Broadcast(ChangedObjects, ENiagaraDataObjectChange::Changed);
	}
}

//-TODO:Stateless: There should be cleaner way of doing this
void UNiagaraStackStatelessEmitterSpawnItem::OnSpawnInfoModified(TArray<UObject*> Objects, ENiagaraDataObjectChange ChangeType)
{
	UNiagaraStatelessEmitter* StatelessEmitter = StatelessEmitterWeak.Get();
	if (Objects.Num() == 1 && Objects[0] == StatelessEmitter && StatelessEmitter)
	{
		FNiagaraStatelessSpawnInfo* SpawnInfo = GetSpawnInfo();
		if (SpawnInfo == nullptr)
		{
			return;
		}
		SpawnInfo->SpawnTime.UpdateValuesFromDistribution();
		SpawnInfo->Rate.UpdateValuesFromDistribution();
		SpawnInfo->SpawnProbability.UpdateValuesFromDistribution();
		// The rows already show a mode picked in their own widgets.
		SpawnInfoObjectDistributionModes = NiagaraStackStatelessEmitterSpawnGroupPrivate::GetDistributionModes(*SpawnInfo);

		FPropertyChangedEvent EmptyPropertyUpdateStruct(nullptr);
		StatelessEmitter->PostEditChangeProperty(EmptyPropertyUpdateStruct);
	}
}

#undef LOCTEXT_NAMESPACE
