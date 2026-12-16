// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamingFilterDetails.h"

#include "EntityDataLayersTypes.h"
#include "StreamingFiltersEditorSubsystem.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StreamingFilterDetails)

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

namespace UE::StreamingFiltersEditor::Private
{
	static FText GetKindDisplayText(EStreamingFilterKind Kind)
	{
		switch (Kind)
		{
		case EStreamingFilterKind::GameplayDataLayer:
			return LOCTEXT("DetailsKindGameplay", "Gameplay Data Layer");
		case EStreamingFilterKind::AnyDataLayer:
			return LOCTEXT("DetailsKindAny", "Any Data Layer");
		case EStreamingFilterKind::AllDataLayer:
			return LOCTEXT("DetailsKindAll", "All Data Layer");
		case EStreamingFilterKind::ComputedDataLayer:
			return LOCTEXT("DetailsKindComputed", "Computed Data Layer");
		default:
			return LOCTEXT("DetailsKindOther", "Streaming Filter");
		}
	}

	static FText GetDataLayerStateText(Edata_layer_state State)
	{
		switch (State)
		{
		case Edata_layer_state::Activated:
			return LOCTEXT("InitialActivated", "Activated");
		case Edata_layer_state::Loaded:
			return LOCTEXT("InitialLoaded", "Loaded");
		default:
			return LOCTEXT("InitialUnloaded", "Unloaded");
		}
	}
}

void UStreamingFilterDetails::Initialize(UClass* InFilterClass)
{
	using namespace UE::StreamingFiltersEditor::Private;

	FilterClass = InFilterClass;
	const EStreamingFilterKind Kind = UStreamingFiltersEditorSubsystem::GetFilterKind(InFilterClass);
	Type = GetKindDisplayText(Kind);

	bIsDataLayer = Kind != EStreamingFilterKind::Other;
	if (const verse::gameplay_data_layer* GameplayLayer = InFilterClass ? Cast<verse::gameplay_data_layer>(InFilterClass->GetDefaultObject()) : nullptr)
	{
		InitialState = GetDataLayerStateText(GameplayLayer->GetInitialState());
	}
	else if (bIsDataLayer)
	{
		// Only gameplay layers declare a state to start in: the runtime starts the others Unloaded, then their Verse code
		// (or their member layers) decides.
		InitialState = FText::Format(LOCTEXT("InitialComputed", "{0} (then computed by its Verse code)"), GetDataLayerStateText(Edata_layer_state::Unloaded));
	}
	else
	{
		InitialState = FText::GetEmpty();
	}

	MemberLayers.Reset();
	for (const UClass* MemberClass : UStreamingFiltersEditorSubsystem::GetMemberLayers(InFilterClass))
	{
		MemberLayers.Add(UStreamingFiltersEditorSubsystem::GetFilterDisplayName(MemberClass));
	}
	bHasMemberLayers = Kind == EStreamingFilterKind::AnyDataLayer || Kind == EStreamingFilterKind::AllDataLayer;
}

#undef LOCTEXT_NAMESPACE
