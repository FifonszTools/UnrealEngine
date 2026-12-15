// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SStreamingFiltersOutliner.h"

#include "Editor.h"
#include "SceneOutlinerStandaloneTypes.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersMode.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

void SStreamingFiltersOutliner::CustomAddToToolbar(TSharedPtr<SHorizontalBox> Toolbar)
{
	// Same place, icons and order as the actor Data Layers Outliner's buttons.
	Toolbar->AddSlot()
		.VAlign(VAlign_Center)
		.AutoWidth()
		.Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(SButton)
			.IsEnabled(this, &SStreamingFiltersOutliner::CanEditSelectedEntitiesInSelectedFilters)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ToolTipText(LOCTEXT("AddSelectedEntitiesTooltip", "Add selected entities to selected Streaming Filters"))
			.OnClicked(this, &SStreamingFiltersOutliner::OnAddSelectedEntitiesClicked)
			[
				SNew(SImage)
				.ColorAndOpacity(FSlateColor::UseForeground())
				.Image(FAppStyle::Get().GetBrush("DataLayerBrowser.AddSelection"))
			]
		];

	Toolbar->AddSlot()
		.VAlign(VAlign_Center)
		.AutoWidth()
		[
			SNew(SButton)
			.IsEnabled(this, &SStreamingFiltersOutliner::CanEditSelectedEntitiesInSelectedFilters)
			.ButtonStyle(FAppStyle::Get(), "SimpleButton")
			.ToolTipText(LOCTEXT("RemoveSelectedEntitiesTooltip", "Remove selected entities from selected Streaming Filters"))
			.OnClicked(this, &SStreamingFiltersOutliner::OnRemoveSelectedEntitiesClicked)
			[
				SNew(SImage)
				.ColorAndOpacity(FSlateColor::UseForeground())
				.Image(FAppStyle::Get().GetBrush("DataLayerBrowser.RemoveSelection"))
			]
		];
}

TArray<UClass*> SStreamingFiltersOutliner::GetSelectedFilterClasses() const
{
	const FStreamingFiltersMode* FiltersMode = static_cast<const FStreamingFiltersMode*>(GetMode());
	return FiltersMode ? FiltersMode->GetSelectedFilterClasses() : TArray<UClass*>();
}

bool SStreamingFiltersOutliner::CanEditSelectedEntitiesInSelectedFilters() const
{
	const UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	return Subsystem && !(GEditor && GEditor->PlayWorld) && !GetSelectedFilterClasses().IsEmpty() && Subsystem->CanEditSelectedEntities();
}

FReply SStreamingFiltersOutliner::OnAddSelectedEntitiesClicked()
{
	UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (Subsystem && CanEditSelectedEntitiesInSelectedFilters())
	{
		const TArray<verse::entity*> SelectedEntities(Subsystem->GetSelectedEntities());
		Subsystem->AddFiltersToEntities(SelectedEntities, GetSelectedFilterClasses());
	}
	return FReply::Handled();
}

FReply SStreamingFiltersOutliner::OnRemoveSelectedEntitiesClicked()
{
	UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get();
	if (Subsystem && CanEditSelectedEntitiesInSelectedFilters())
	{
		const TArray<verse::entity*> SelectedEntities(Subsystem->GetSelectedEntities());
		Subsystem->RemoveFiltersFromEntities(SelectedEntities, GetSelectedFilterClasses());
	}
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE
