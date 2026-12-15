// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SStreamingFiltersBrowser.h"

#include "DetailsViewArgs.h"
#include "Entity.h"
#include "Framework/Application/SlateApplication.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "SStreamingFiltersOutliner.h"
#include "SceneOutlinerPublicTypes.h"
#include "SceneOutlinerTextInfoColumn.h"
#include "StreamingFilterDetails.h"
#include "StreamingFiltersColumns.h"
#include "StreamingFiltersEditorSubsystem.h"
#include "StreamingFiltersMode.h"
#include "StreamingFiltersTreeItems.h"
#include "Styling/AppStyle.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "UObject/Package.h"
#include "Types/SlateEnums.h"

#define LOCTEXT_NAMESPACE "StreamingFiltersEditor"

void SStreamingFiltersBrowser::Construct(const FArguments& InArgs)
{
	FGetTextForItem IDNameText = FGetTextForItem::CreateLambda([](const ISceneOutlinerTreeItem& Item) -> FString
	{
		if (const FStreamingFilterTreeItem* FilterItem = Item.CastTo<FStreamingFilterTreeItem>())
		{
			return UStreamingFiltersEditorSubsystem::GetFilterPath(FilterItem->GetFilterClass());
		}
		if (const FStreamingFilterEntityTreeItem* EntityItem = Item.CastTo<FStreamingFilterEntityTreeItem>())
		{
			const verse::entity* Entity = EntityItem->GetEntity();
			return Entity ? Entity->GetFName().ToString() : FString();
		}
		if (const FStreamingFilterMemberTreeItem* MemberItem = Item.CastTo<FStreamingFilterMemberTreeItem>())
		{
			return UStreamingFiltersEditorSubsystem::GetFilterPath(MemberItem->GetMemberClass());
		}
		return FString();
	});

	FSceneOutlinerInitializationOptions InitOptions;
	InitOptions.OutlinerIdentifier = TEXT("StreamingFiltersEditorOutliner");
	InitOptions.bShowHeaderRow = true;
	InitOptions.bShowParentTree = true;
	InitOptions.bShowCreateNewFolder = false;
	InitOptions.bShowTransient = true;
	InitOptions.ModeFactory = FCreateSceneOutlinerMode::CreateLambda([this](SSceneOutliner* InOutliner) { return new FStreamingFiltersMode(InOutliner, this); });
	InitOptions.ColumnMap.Add(FStreamingFiltersVisibilityColumn::GetID(), FSceneOutlinerColumnInfo(ESceneOutlinerColumnVisibility::Visible, 0,
		FCreateSceneOutlinerColumn::CreateLambda([](ISceneOutliner& InOutliner) { return MakeShared<FStreamingFiltersVisibilityColumn>(InOutliner); })));
	InitOptions.ColumnMap.Add(FSceneOutlinerBuiltInColumnTypes::Label(), FSceneOutlinerColumnInfo(ESceneOutlinerColumnVisibility::Visible, 2,
		FCreateSceneOutlinerColumn(), false, TOptional<float>(), FSceneOutlinerBuiltInColumnTypes::Label_Localized()));
	InitOptions.ColumnMap.Add(FStreamingFiltersEntityCountColumn::GetID(), FSceneOutlinerColumnInfo(ESceneOutlinerColumnVisibility::Visible, 5,
		FCreateSceneOutlinerColumn::CreateLambda([](ISceneOutliner& InOutliner) { return MakeShared<FStreamingFiltersEntityCountColumn>(InOutliner); }),
		/*bCanBeHidden*/ true, TOptional<float>(), LOCTEXT("EntitiesColumn", "Entities")));
	InitOptions.ColumnMap.Add(FStreamingFiltersRemoveButtonColumn::GetID(), FSceneOutlinerColumnInfo(ESceneOutlinerColumnVisibility::Visible, 10,
		FCreateSceneOutlinerColumn::CreateLambda([](ISceneOutliner& InOutliner) { return MakeShared<FStreamingFiltersRemoveButtonColumn>(InOutliner); })));
	InitOptions.ColumnMap.Add("ID Name", FSceneOutlinerColumnInfo(ESceneOutlinerColumnVisibility::Invisible, 20,
		FCreateSceneOutlinerColumn::CreateStatic(&FTextInfoColumn::CreateTextInfoColumn, FName("ID Name"), IDNameText, LOCTEXT("IDNameToolTip", "ID Name: the Verse path of a filter, the name of an entity")),
		true, TOptional<float>(), LOCTEXT("IDName", "ID Name")));

	SAssignNew(Outliner, SStreamingFiltersOutliner, InitOptions)
		.IsEnabled(FSlateApplication::Get().GetNormalExecutionAttribute());

	// Same panel as the actor Data Layers Outliner's, read-only: a filter's properties are its Verse code.
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsArgs.bAllowSearch = true;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.ColumnWidth = 0.5f;
	DetailsView = PropertyModule.CreateDetailView(DetailsArgs);
	DetailsView->SetIsPropertyEditingEnabledDelegate(FIsPropertyEditingEnabled::CreateLambda([]() { return false; }));

	if (UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get())
	{
		FiltersChangedHandle = Subsystem->OnFiltersChanged().AddSP(this, &SStreamingFiltersBrowser::RefreshDetails);
	}

	ChildSlot
	[
		SNew(SBorder)
		.Padding(5.0f)
		.BorderImage(FAppStyle::GetBrush("NoBrush"))
		[
			SNew(SSplitter)
			.Orientation(Orient_Vertical)
			.Style(FAppStyle::Get(), "DetailsView.Splitter")
			+ SSplitter::Slot()
			[
				Outliner.ToSharedRef()
			]
			+ SSplitter::Slot()
			[
				SNew(SBox)
				.Padding(FMargin(2.0f, 4.0f, 0.0f, 0.0f))
				[
					DetailsView.ToSharedRef()
				]
			]
		]
	];
}

SStreamingFiltersBrowser::~SStreamingFiltersBrowser()
{
	if (UStreamingFiltersEditorSubsystem* Subsystem = UStreamingFiltersEditorSubsystem::Get())
	{
		Subsystem->OnFiltersChanged().Remove(FiltersChangedHandle);
	}
}

void SStreamingFiltersBrowser::OnFilterSelectionChanged(TConstArrayView<UClass*> InSelectedFilterClasses)
{
	SelectedFilterClasses.Reset(InSelectedFilterClasses.Num());
	for (UClass* FilterClass : InSelectedFilterClasses)
	{
		SelectedFilterClasses.Add(FilterClass);
	}
	RefreshDetails();
}

void SStreamingFiltersBrowser::RefreshDetails()
{
	DisplayedDetails.Reset();
	TArray<UObject*> Objects;
	for (const TWeakObjectPtr<UClass>& FilterClass : SelectedFilterClasses)
	{
		if (UClass* Class = FilterClass.Get())
		{
			TStrongObjectPtr<UStreamingFilterDetails> Details(NewObject<UStreamingFilterDetails>(GetTransientPackage()));
			Details->Initialize(Class);
			Objects.Add(Details.Get());
			DisplayedDetails.Add(MoveTemp(Details));
		}
	}
	if (DetailsView)
	{
		DetailsView->SetObjects(Objects, /*bForceRefresh*/ true);
	}
}

TArray<UStreamingFilterDetails*> SStreamingFiltersBrowser::GetDisplayedDetails() const
{
	TArray<UStreamingFilterDetails*> Details;
	for (const TStrongObjectPtr<UStreamingFilterDetails>& Displayed : DisplayedDetails)
	{
		Details.Add(Displayed.Get());
	}
	return Details;
}

void SStreamingFiltersBrowser::SyncToFilter(const UClass* FilterClass)
{
	if (TrySyncToFilter(FilterClass))
	{
		return;
	}

	// A tab opened for the sync fills its rows over the next frames: retry until the row exists, for a little while.
	TWeakObjectPtr<const UClass> WeakFilterClass = FilterClass;
	TSharedRef<int32> RemainingAttempts = MakeShared<int32>(30);
	RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateSPLambda(this, [this, WeakFilterClass, RemainingAttempts](double, float)
	{
		const bool bDone = !WeakFilterClass.IsValid() || TrySyncToFilter(WeakFilterClass.Get()) || --(*RemainingAttempts) <= 0;
		return bDone ? EActiveTimerReturnType::Stop : EActiveTimerReturnType::Continue;
	}));
}

bool SStreamingFiltersBrowser::TrySyncToFilter(const UClass* FilterClass)
{
	const FSceneOutlinerTreeItemPtr Item = Outliner->GetTreeItem(FStreamingFilterTreeItem::ComputeTreeItemID(FilterClass));
	if (!Item.IsValid())
	{
		return false;
	}
	Outliner->SetItemSelection(Item, true, ESelectInfo::OnMouseClick);
	Outliner->ScrollItemIntoView(Item);
	return true;
}

#undef LOCTEXT_NAMESPACE
