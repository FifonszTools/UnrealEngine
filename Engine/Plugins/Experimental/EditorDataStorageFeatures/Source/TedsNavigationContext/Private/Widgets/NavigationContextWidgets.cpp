// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/NavigationContextWidgets.h"

#include "Widgets/NavigationPurposes.h"
#include "TedsNavigationContext.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Text.h"
#include "Layout/ArrangedChildren.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextStyle.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Elements/Framework/TedsSlateMetaData.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableText.h"
#include "Widgets/NavigationBreadcrumb.h"
#include "Widgets/NavigationBreadcrumbWell.h"
#include "Widgets/RotatedBox.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NavigationContextWidgets)

#define LOCTEXT_NAMESPACE "NavigationHistoryWidget"

FNavigationContextPaneConstructor::FNavigationContextPaneConstructor()
	: Super(FNavigationContextPaneConstructor::StaticStruct())
{
}

TSharedPtr<SWidget> FNavigationContextPaneConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	
	// In this case, the navigation context _is_ the owning scope.
	DataStorage->CreateRelation(
		DataStorage->FindRelationType(IUiProvider::WidgetScopeRelationName),
		WidgetRow,
		TargetRow	
	);

	return SNew(NavigationContext::SNavigationPane)
		.DataStorage(DataStorage)
		.DataStorageUi(DataStorageUi)
		.Row(TargetRow)
		.AddMetaData(MakeShared<FSlateTedsRowMetaData>(WidgetRow));
}

FNavigationContextBarConstructor::FNavigationContextBarConstructor()
	: Super(FNavigationContextBarConstructor::StaticStruct())
{
}

TSharedPtr<SWidget> FNavigationContextBarConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;

	// A style named by the arguments replaces the default, when its set has one by that name.
	const FNavigationBarStyle* Style = nullptr;
	const FMetaDataEntryView StyleSetName = Arguments.FindGeneric(NavigationContext::FMetadataKeys::StyleSet);
	const FMetaDataEntryView StyleName = Arguments.FindGeneric(NavigationContext::FMetadataKeys::Style);
	const FString* const* StyleSetString = StyleSetName.TryGetExact<const FString*>();
	const FString* const* StyleString = StyleName.TryGetExact<const FString*>();
	if (StyleSetString && StyleString)
	{
		if (const ISlateStyle* StyleSet = FSlateStyleRegistry::FindSlateStyle(FName(***StyleSetString)))
		{
			const FName Name(***StyleString);
			if (StyleSet->HasWidgetStyle<FNavigationBarStyle>(Name))
			{
				Style = &StyleSet->GetWidgetStyle<FNavigationBarStyle>(Name);
			}
		}
	}

	return SNew(NavigationContext::SNavigationBar)
		.DataStorage(DataStorage)
		.Row(TargetRow)
		.Style(Style);
}

FNavigationContextContentConstructor::FNavigationContextContentConstructor()
	: Super(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigationContextContentConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage::NavigationContext;
	return SNew(SNavigationContent)
		.DataStorage(DataStorage)
		.DataStorageUi(DataStorageUi)
		.Row(TargetRow);
}

namespace UE::Editor::DataStorage::NavigationContext
{

namespace
{
	TAutoConsoleVariable<bool> CVarAnimateSinglePanelScopes(
		TEXT("TEDS.NavigationContext.AnimateSinglePanelScopes"),
		true,
		TEXT("Whether panels slide when navigating to a view scope that shows a single panel. When false, it jumps straight there."));
}

void SNavigationPane::Construct(const FArguments& InArgs)
{	
	IUiProvider* DataStorageUi = InArgs._DataStorageUi ? InArgs._DataStorageUi : GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
	
	if (!InArgs._DataStorage || !DataStorageUi || !InArgs._DataStorage->IsRowAvailable(InArgs._Row))
	{
		return;
	}
	
	DataStorage = InArgs._DataStorage;
	ContextRow = InArgs._Row;
	
	TSharedPtr<SWidget> BarWidget = DataStorageUi->ConstructWidget(
		DataStorageUi->FindPurpose(FPurposes::NavigationBarID),
		IUiProvider::EMatchApproach::LongestMatch,
		InArgs._Row,
		FMetaDataView()
	);
	
	TSharedPtr<SWidget> ContentWidget = DataStorageUi->ConstructWidget(
		DataStorageUi->FindPurpose(FPurposes::NavigationContentID),
		IUiProvider::EMatchApproach::LongestMatch,
		InArgs._Row,
		FMetaDataView()
	);
	
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			BarWidget.IsValid() ? BarWidget.ToSharedRef() : SNullWidget::NullWidget
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			ContentWidget.IsValid() ? ContentWidget.ToSharedRef() : SNullWidget::NullWidget
		]
	];
}

FReply SNavigationPane::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::ThumbMouseButton)
	{
		FNavigationController Controller(DataStorage, ContextRow);
		if (Controller.CanGoBack())
		{
			Controller.GoBack();
			return FReply::Handled();
		}
	}
	else if (MouseEvent.GetEffectingButton() == EKeys::ThumbMouseButton2)
	{
		FNavigationController Controller(DataStorage, ContextRow);
		if (Controller.CanGoForward())
		{
			Controller.GoForward();
			return FReply::Handled();
		}
	}
	
	return SCompoundWidget::OnMouseButtonDown(MyGeometry, MouseEvent);
}

FReply SNavigationPane::OnMouseButtonDoubleClick(const FGeometry& InMyGeometry, const FPointerEvent& InMouseEvent)
{
	// Quick clicks with the thumb buttons trigger a double click event that also needs to trigger navigation
	if (InMouseEvent.GetEffectingButton() == EKeys::ThumbMouseButton)
	{
		FNavigationController Controller(DataStorage, ContextRow);
		if (Controller.CanGoBack())
		{
			Controller.GoBack();
			return FReply::Handled();
		}
	}
	else if (InMouseEvent.GetEffectingButton() == EKeys::ThumbMouseButton2)
	{
		FNavigationController Controller(DataStorage, ContextRow);
		if (Controller.CanGoForward())
		{
			Controller.GoForward();
			return FReply::Handled();
		}
	}
	
	return SCompoundWidget::OnMouseButtonDoubleClick(InMyGeometry, InMouseEvent);
}

void SNavigationBar::Construct(const FArguments& InArgs)
{
	DataStorage = InArgs._DataStorage;
	ContextRow = InArgs._Row;

	Style = InArgs._Style ? InArgs._Style : &FTedsNavigationContextStyle::GetNavigationBarStyle();

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(&Style->BackgroundBrush)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				InArgs._LeftContent.Widget
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				// Ideally these are handled via actual toolmenus? Something similar?
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.ButtonStyle(&Style->HistoryButtonStyle)
					.ToolTipText(LOCTEXT("NavBack", "Go Back"))
					.IsEnabled(this, &SNavigationBar::CanGoBack)
					.OnClicked(this, &SNavigationBar::OnGoBack)
					[
						SNew(SImage)
						.Image(&Style->BackwardHistoryBrush)
						.DesiredSizeOverride(Style->IconSize)
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.ButtonStyle(&Style->HistoryButtonStyle)
					.ToolTipText(LOCTEXT("NavForward", "Go Forward"))
					.IsEnabled(this, &SNavigationBar::CanGoForward)
					.OnClicked(this, &SNavigationBar::OnGoForward)
					[
						SNew(SImage)
						.Image(&Style->ForwardHistoryBrush)
						.DesiredSizeOverride(Style->IconSize)
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1)
			.Padding(FMargin(4.0f, 0.0f))
			[
				SAssignNew(BreadcrumbScrollBox, SScrollBox)
				.Orientation(Orient_Horizontal)
				.ScrollBarVisibility(EVisibility::Collapsed)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				InArgs._RightContent.Widget
			]
		]
	];

	// Add slot after the fact so that any initial scroll request can route to a constructed scroll box.
	BreadcrumbScrollBox->AddSlot()
	[
		SAssignNew(BreadcrumbWell, SBreadcrumbWell, DataStorage)
		.Row(ContextRow)
		.OnSelectedBreadcrumbChanged(this, &SNavigationBar::OnSelectedBreadcrumbChanged)
		.OnBreadcrumbsChanging(this, &SNavigationBar::OnBreadcrumbsChanging)
	];

	// Only placed in the edited breadcrumb while editing. Drawn like the breadcrumb's own text so it reads as inline.
	PathEditor = SNew(SEditableText)
		.MinDesiredWidth(24.0f)
		.SelectAllTextWhenFocused(true)
		.ClearKeyboardFocusOnCommit(false)
		.OnTextCommitted(this, &SNavigationBar::OnPathCommitted)
		.OnKeyDownHandler(this, &SNavigationBar::OnPathEditorKeyDown);
}

void SNavigationBar::OnSelectedBreadcrumbChanged(const TSharedPtr<SBreadcrumb>& InBreadcrumb)
{
	if (BreadcrumbScrollBox && InBreadcrumb)
	{
		BreadcrumbScrollBox->ScrollDescendantIntoView(InBreadcrumb, true, EDescendantScrollDestination::IntoView, 40.f);
	}
}

void SNavigationBar::OnBreadcrumbsChanging()
{
	if (!bIsEditingPath)
	{
		return;
	}

	EndPathEdit();

	// The edit has ended, so the commit that losing focus sends is ignored.
	if (PathEditor && PathEditor->HasKeyboardFocus())
	{
		FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::Cleared);
	}
}

FReply SNavigationBar::OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	const FWidgetPath* EventPath = MouseEvent.GetEventPath();
	if (!bIsEditingPath && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && EventPath && BreadcrumbWell)
	{
		const int32 Index = BreadcrumbWell->FindBreadcrumb(*EventPath);
		if (Index != INDEX_NONE && BeginPathEdit(Index))
		{
			return FReply::Handled();
		}
	}

	return SCompoundWidget::OnMouseButtonDoubleClick(MyGeometry, MouseEvent);
}

bool SNavigationBar::BeginPathEdit(int32 BreadcrumbIndex)
{
	if (bIsEditingPath || !BreadcrumbWell || !PathEditor)
	{
		return false;
	}

	const TSharedPtr<SBreadcrumb> Breadcrumb = BreadcrumbWell->GetBreadcrumb(BreadcrumbIndex);
	if (!Breadcrumb)
	{
		return false;
	}
	const int32 FirstJoined = BreadcrumbWell->GetFirstJoined(BreadcrumbIndex);

	// The whole path is editable, whatever the other breadcrumbs already show.
	PathEditOriginal = Breadcrumb->GetPathInfo().FullPath;

	// The breadcrumbs may use a different style than the bar, so the text matches the crumb it replaces.
	PathEditor->SetFont(Breadcrumb->GetNameTextStyle().Font);
	PathEditor->SetColorAndOpacity(Breadcrumb->GetNameTextStyle().ColorAndOpacity);
	PathEditor->SetText(FText::FromString(PathEditOriginal));
	// The breadcrumbs joined to it, which the whole path repeats, step aside while it is edited.
	BreadcrumbWell->SetHiddenBreadcrumbs(FirstJoined, BreadcrumbIndex);
	Breadcrumb->SetEditContent(PathEditor);
	EditedBreadcrumb = Breadcrumb;
	bIsEditingPath = true;

	// The editable text can only take focus once it has a size.
	PathEditor->SlatePrepass();
	FSlateApplication::Get().SetKeyboardFocus(PathEditor, EFocusCause::SetDirectly);
	return true;
}

void SNavigationBar::EndPathEdit()
{
	bIsEditingPath = false;

	if (const TSharedPtr<SBreadcrumb> Breadcrumb = EditedBreadcrumb.Pin())
	{
		Breadcrumb->SetEditContent(nullptr);
	}
	EditedBreadcrumb.Reset();

	if (BreadcrumbWell)
	{
		BreadcrumbWell->SetHiddenBreadcrumbs(0, 0);
	}
}

void SNavigationBar::OnPathCommitted(const FText& NewText, ETextCommit::Type CommitType)
{
	if (!bIsEditingPath)
	{
		return;
	}

	// Losing focus, or Escape, ends the edit without navigating.
	if (CommitType != ETextCommit::OnEnter)
	{
		EndPathEdit();
		return;
	}

	const FString NewPath = NewText.ToString();
	const TSharedPtr<SBreadcrumb> Breadcrumb = EditedBreadcrumb.Pin();
	const bool bUnchanged = NewPath.IsEmpty() || NewPath.Equals(PathEditOriginal, ESearchCase::CaseSensitive);
	const RowHandle NewTarget = !bUnchanged && Breadcrumb && DataStorage
		? ResolveTarget(DataStorage, ContextRow, GetPathInfo(NewPath))
		: InvalidRowHandle;

	// A path that leads nowhere stays in the field, selected, so it can be corrected.
	if (!bUnchanged && Breadcrumb && NewTarget == InvalidRowHandle)
	{
		PathEditor->SelectAllText();
		return;
	}

	EndPathEdit();
	// The edit has ended, so the commit that losing focus sends is ignored.
	FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::Cleared);

	if (NewTarget != InvalidRowHandle)
	{
		// Only the edited breadcrumb changes. The others stay as they are.
		FNavigationController Controller(DataStorage, ContextRow);
		Controller.NavigateTo({
			.TargetRow = NewTarget,
			.RelativeTo = Breadcrumb->GetTargetRow(),
			.Direction = EViewDirection::InPlace
		});
	}
}

FReply SNavigationBar::OnPathEditorKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	// The text itself only clears its selection on Escape. Losing focus commits as cleared, which ends the edit.
	if (bIsEditingPath && InKeyEvent.GetKey() == EKeys::Escape)
	{
		FSlateApplication::Get().ClearKeyboardFocus(EFocusCause::Cleared);
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

bool SNavigationBar::CanGoBack() const
{
	FNavigationController Controller(DataStorage, ContextRow);
	return Controller.CanGoBack();
}

bool SNavigationBar::CanGoForward() const
{
	FNavigationController Controller(DataStorage, ContextRow);
	return Controller.CanGoForward();
}

FReply SNavigationBar::OnGoBack()
{
	FNavigationController Controller(DataStorage, ContextRow);
	Controller.GoBack();

	return FReply::Handled();
}

FReply SNavigationBar::OnGoForward()
{
	FNavigationController Controller(DataStorage, ContextRow);
	Controller.GoForward();
	
	return FReply::Handled();
}

void SNavigationPanelHeader::Construct(const FArguments& InArgs)
{
	TargetRow = InArgs._TargetRow;
	Style = InArgs._Style ? InArgs._Style : &FTedsNavigationContextStyle::GetNavigationBarStyle();

	const FText FullPath = FText::FromString(InArgs._Directory.ToString() + InArgs._Name.ToString());

	const TAttribute<bool> IsFull = InArgs._IsFull;
	const FSimpleDelegate OnToggleFull = InArgs._OnToggleFull;

	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.HAlign(HAlign_Center)
		.Padding(0.0f, 8.0f)
		[
			SNew(SRotatedBox)
			.Direction(ERotatedBoxDirection::CounterClockwise)
			[
				SNew(SHorizontalBox)
				.ToolTipText(FullPath)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.TextStyle(&Style->DirectoryText)
					.ColorAndOpacity(this, &SNavigationPanelHeader::GetDirectoryColor)
					.Text(InArgs._Directory)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.TextStyle(&Style->NameText)
					.ColorAndOpacity(this, &SNavigationPanelHeader::GetNameColor)
					.Text(InArgs._Name)
				]
			]
		]
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		.HAlign(HAlign_Fill)
		.VAlign(VAlign_Bottom)
		.Padding(4.0f, 8.0f)
		[
			SNew(SCheckBox)
			.Style(&FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("ToggleButtonCheckbox"))
			.Padding(4.f)
			.HAlign(HAlign_Center)
			.ToolTipText_Lambda([IsFull]
				{
					return IsFull.Get()
						? LOCTEXT("RestorePanelWidth", "Restore the panel's width")
						: LOCTEXT("FillPanelArea", "Expand the panel to fill the area");
				})
			.IsChecked_Lambda([IsFull]
				{
					return IsFull.Get() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
			.OnCheckStateChanged_Lambda([OnToggleFull](ECheckBoxState)
				{
					OnToggleFull.ExecuteIfBound();
				})
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Fullscreen"))
				.ColorAndOpacity(FSlateColor::UseForeground())
			]
		]
	];
}

void SNavigationPanelHeader::SetIsCurrent(bool bInIsCurrent)
{
	bIsCurrent = bInIsCurrent;
}

const FNavigationBreadcrumbStyle& SNavigationPanelHeader::GetCrumbStyle() const
{
	return bIsCurrent ? Style->SelectedCrumb : Style->NormalCrumb;
}

FSlateColor SNavigationPanelHeader::GetDirectoryColor() const
{
	const FNavigationBreadcrumbStyle& Crumb = GetCrumbStyle();
	return IsHovered() ? Crumb.HoveredDirectoryColor : Crumb.NormalDirectoryColor;
}

FSlateColor SNavigationPanelHeader::GetNameColor() const
{
	const FNavigationBreadcrumbStyle& Crumb = GetCrumbStyle();
	return IsHovered() ? Crumb.HoveredForegroundColor : Crumb.NormalForegroundColor;
}

SNavigationContent::~SNavigationContent()
{
	if (DataStorage)
	{
		if (FOnNavigationRowChangedColumn* Changed = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
		{
			Changed->OnRowChanged->RemoveAll(this);
		}
	}
}

void SNavigationContent::Construct(const FArguments& InArgs)
{
	DataStorage = InArgs._DataStorage;
	DataStorageUi = InArgs._DataStorageUi;
	ContextRow = InArgs._Row;
	
	if (!DataStorage || !DataStorageUi || !DataStorage->IsRowAvailable(ContextRow))
	{
		return;
	}
	
	ChildSlot
	[
		SAssignNew(PanelArea, SContentPanelArea)
		.Style(&FTedsNavigationContextStyle::GetNavigationContentPanelsStyle())
		.OnPanelActivated(this, &SNavigationContent::OnPanelActivated)
	];
	
	if (FOnNavigationRowChangedColumn* Changed = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
	{
		Changed->OnRowChanged->AddSP(this, &SNavigationContent::OnChanged);
	}
	
	OnChanged(ContextRow);
}

void SNavigationContent::OnChanged(RowHandle Handle)
{
	if (FNavigationHistoryColumn* History = DataStorage->GetColumn<FNavigationHistoryColumn>(ContextRow))
	{
		if (History->Current != CurrentViewScopeRow)
		{
			const RowHandle PreviousViewScopeRow = CurrentViewScopeRow;
			CurrentViewScopeRow = History->Current;
			UpdatePanels(PreviousViewScopeRow);
		}
	}

	PruneViewWidgets();
}

void SNavigationContent::PruneViewWidgets()
{
	const RelationTypeHandle ViewedBy = DataStorage->FindRelationType(ViewedByRelationName);
	if (ViewedBy == InvalidRelationTypeHandle)
	{
		return;
	}

	// The relation goes as soon as a target is closed, while its row is only destroyed later.
	for (auto It = ViewWidgets.CreateIterator(); It; ++It)
	{
		const FViewWidget& ViewWidget = It.Value();
		if (!DataStorage->HasRelation(ViewedBy, ViewWidget.TargetRow, ContextRow))
		{
			if (DataStorage->IsRowAvailable(ViewWidget.WidgetRow))
			{
				DataStorage->RemoveRow(ViewWidget.WidgetRow);
			}
			It.RemoveCurrent();
		}
	}
}

void SNavigationContent::OnPanelActivated(int32 PanelIndex)
{
	const SContentPanelArea::FPanelChildren& Panels = PanelArea->GetPanels();
	if (!Panels.IsValidPanelIndex(PanelIndex))
	{
		return;
	}
	
	// Ensure the history is updated to reflect the navigation
	FNavigationController Controller(DataStorage, ContextRow);
	Controller.NavigateTo({
		.TargetRow = Panels.GetHeader(PanelIndex)->GetTargetRow()
	});
}

void SNavigationContent::UpdatePanels(RowHandle PreviousViewScopeRow)
{
	SContentPanelArea::FPanelChildren& Panels = PanelArea->GetPanels();
	
	const FNavigationViewScopeColumn* ViewScope = DataStorage->GetColumn<FNavigationViewScopeColumn>(CurrentViewScopeRow);
	
	if (!ViewScope)
	{
		Panels.EmptyPanels();
		return;
	}
	
	// Copied because creating panel content could invalidate TEDS pointers.
	const FTedsRowHandle CurrentTarget = ViewScope->CurrentTarget;
	using THandleCache = TArray<FTedsRowHandle, TInlineAllocator<4>>;
	const THandleCache Targets = [this, ViewScope, CurrentTarget]() -> THandleCache
	{
		// Only the sub-scope the current target is in is shown.
		if (const FNavigationSubScopeColumn* SubScope = DataStorage->GetColumn<FNavigationSubScopeColumn>(CurrentViewScopeRow))
		{
			const int32 CurrentIndex = ViewScope->Targets.Find(CurrentTarget);
			const int32 ItemIndex = SubScope->FindItemContaining(CurrentIndex);
			if (ItemIndex != INDEX_NONE)
			{
				const FNavigationSubScopeItem& Item = SubScope->Items[ItemIndex];
				const int32 Start = FMath::Max(Item.Start, 0);
				const int32 End = FMath::Min(Item.End, ViewScope->Targets.Num() - 1);
				if (Start <= End)
				{
					return THandleCache(ViewScope->Targets.GetData() + Start, End - Start + 1);
				}
			}
		}
		// Closing the last target leaves a scope with nothing in it.
		return CurrentTarget != FTedsRowHandle{} ? THandleCache({ CurrentTarget }) : THandleCache();
	}();
	ViewScope = nullptr;

	// Going back through the history moves to the view scope before the previous one.
	const bool bMovedBack = [this, PreviousViewScopeRow]
	{
		const FNavigationHistoryLinkColumn* Link = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(CurrentViewScopeRow);
		return PreviousViewScopeRow != InvalidRowHandle && Link && Link->Next == PreviousViewScopeRow;
	}();

	if (!CVarAnimateSinglePanelScopes.GetValueOnGameThread() && Targets.Num() == 1)
	{
		PanelArea->SkipNextAnimation();
	}

	// Whether First comes before Second in the targets of the current view scope, or else the previous one, which may be
	// the only one holding a removed panel. If neither holds both, whatever is new comes from the direction the history
	// moved in, so First is only before Second when moving back.
	auto IsBefore = [this, PreviousViewScopeRow, bMovedBack](RowHandle First, RowHandle Second)
	{
		for (const RowHandle ScopeRow : { CurrentViewScopeRow, PreviousViewScopeRow })
		{
			const FNavigationViewScopeColumn* Scope = DataStorage->GetColumn<FNavigationViewScopeColumn>(ScopeRow);
			if (!Scope)
			{
				continue;
			}

			const int32 FirstIndex = Scope->Targets.IndexOfByKey(First);
			const int32 SecondIndex = Scope->Targets.IndexOfByKey(Second);
			if (FirstIndex != INDEX_NONE && SecondIndex != INDEX_NONE)
			{
				return FirstIndex < SecondIndex;
			}
		}
		return bMovedBack;
	};
	
	for (int32 TargetIndex = 0; TargetIndex < Targets.Num(); ++TargetIndex)
	{
		const RowHandle TargetRow = Targets[TargetIndex];
		const int32 ExistingTargetPanel = FindPanelForTarget(TargetRow);
		
		if (TargetIndex == ExistingTargetPanel)
		{
			// The target is correct; do nothing.
			continue;
		}
		
		// Crawl forward to remove panels that shouldn't be there
		while (TargetIndex < Panels.NumPanels())
		{
			const RowHandle PanelTarget = Panels.GetHeader(TargetIndex)->GetTargetRow();
			if (Targets.Contains(PanelTarget))
			{
				// Don't remove targets that are part of the system.
				break;
			}
			if (ExistingTargetPanel == INDEX_NONE && IsBefore(TargetRow, PanelTarget))
			{
				// This target comes "before" the old target.
				// We want our insertion to come from the left, and the old target to leave to the right.
				break;
			}
			// Drop old targets to the left.
			Panels.RemovePanelAt(TargetIndex);
		}

		const int32 PanelIndex = FindPanelForTarget(TargetRow);
		if (PanelIndex > TargetIndex)
		{
			// Shift the panel over so that state can be retained
			Panels.MovePanel(PanelIndex, TargetIndex);
		}
		else if (PanelIndex != TargetIndex)
		{
			// Insert a new panel
			Panels.InsertPanel(MakeHeader(TargetRow), GetContentForTarget(TargetRow), TargetIndex);
		}
	}

	// Drop all trailing panels
	while (Panels.NumPanels() > Targets.Num())
	{
		Panels.RemovePanelAt(Panels.NumPanels() - 1);
	}
	
	for (int32 PanelIndex = 0; PanelIndex < Panels.NumPanels(); ++PanelIndex)
	{
		const TSharedRef<SNavigationPanelHeader>& Header = Panels.GetHeader(PanelIndex);
		Header->SetIsCurrent(Header->GetTargetRow() == CurrentTarget);
	}

	PanelArea->RevealPanel(Targets.IndexOfByKey(CurrentTarget));
}

int32 SNavigationContent::FindPanelForTarget(RowHandle TargetRow) const
{
	const SContentPanelArea::FPanelChildren& Panels = PanelArea->GetPanels();
	return Panels.FindPanelIndexOfHeader([TargetRow](const TSharedRef<SNavigationPanelHeader>& Header)
	{
		return Header->GetTargetRow() == TargetRow;
	});
}

bool SNavigationContent::IsPanelFull(RowHandle TargetRow) const
{
	return PanelArea->IsPanelFull(FindPanelForTarget(TargetRow));
}

void SNavigationContent::TogglePanelFull(RowHandle TargetRow)
{
	PanelArea->TogglePanelFull(FindPanelForTarget(TargetRow));
}

TSharedRef<SNavigationPanelHeader> SNavigationContent::MakeHeader(RowHandle TargetRow)
{
	// Split the path into its directory and name so they can be colored like a breadcrumb.
	FString Directory;
	FString Name;
	if (const FNavigationPathColumn* PathColumn = DataStorage->GetColumn<FNavigationPathColumn>(TargetRow))
	{
		if (!PathColumn->PathSegments.IsEmpty() && PathColumn->FullPath.EndsWith(PathColumn->PathSegments.Last(), ESearchCase::CaseSensitive))
		{
			Name = PathColumn->PathSegments.Last();
			Directory = PathColumn->FullPath.LeftChop(Name.Len());
		}
		else
		{
			Name = PathColumn->FullPath;
		}
	}

	return SNew(SNavigationPanelHeader)
		.TargetRow(TargetRow)
		.Directory(FText::FromString(Directory))
		.Name(FText::FromString(Name))
		.IsFull(this, &SNavigationContent::IsPanelFull, TargetRow)
		.OnToggleFull(this, &SNavigationContent::TogglePanelFull, TargetRow);
}

TSharedRef<SWidget> SNavigationContent::GetContentForTarget(RowHandle TargetRow)
{
	if (!DataStorage->IsRowAvailable(TargetRow))
	{
		return SNullWidget::NullWidget;
	}
	
	const RowHandle ViewRow = GetViewRelationshipRowForTarget(DataStorage, ContextRow, TargetRow);
	if (!DataStorage->IsRowAvailable(ViewRow))
	{
		return SNullWidget::NullWidget;
	}
	
	struct FValidatedPurpose
	{
		IUiProvider::FPurposeID Id;
		RowHandle Row = InvalidRowHandle;
	};
	
	const FValidatedPurpose TargetPurpose = [this]() -> FValidatedPurpose
	{
		if (const FNavigationTargetPurposeColumn* PurposeColumn = DataStorage->GetColumn<FNavigationTargetPurposeColumn>(ContextRow))
		{
			RowHandle Row = DataStorageUi->FindPurpose(PurposeColumn->TargetPurpose);
			if (DataStorage->IsRowAvailable(Row))
			{
				return {
					.Id = PurposeColumn->TargetPurpose,
					.Row = Row
				};
			}
		}
		
		IUiProvider::FPurposeID Id = DataStorageUi->GetGeneralWidgetPurposeID();
		return {
			.Id = Id,
			.Row = DataStorageUi->FindPurpose(Id) 
		};
	}();
	
	// Use any existing widgets
	if (const FViewWidget* Cache = ViewWidgets.Find(ViewRow); Cache && Cache->Widget.IsValid())
	{
		return Cache->Widget.ToSharedRef();
	}
	
	FMetaData ConstructorMetaData;
	ConstructorMetaData.AddImmutableData(FMetadataKeys::ViewRow, ViewRow.AsNumber());
	
	RowHandle WidgetRow = InvalidRowHandle;
	
	// Built in the view's scope, so the widget finds the data its context's owner published, without arguments of its own.
	const Scope::FPushScopeGuard ScopeGuard(ViewRow);

	TSharedPtr<SWidget> NewWidget = DataStorageUi->ConstructWidget(
		TargetPurpose.Row,
		IUiProvider::EMatchApproach::LongestMatch,
		TargetRow,
		FGenericMetaDataView(ConstructorMetaData),
		[&WidgetRow](const FTypedElementWidgetConstructor& Constructor,
			RowHandle Row,
			TConstArrayView<TWeakObjectPtr<const UScriptStruct>> MatchedColumns)
			{
				// Extract the widget row so that context relations can be tied together by default
				WidgetRow = Row;
			}
	);
	
	if (!NewWidget)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Could not create a widget for %llu with purpose: %ls", TargetRow.AsNumber(), *TargetPurpose.Id.ToString());
		return SNullWidget::NullWidget;
	}
	
	if (DataStorage->IsRowAvailable(WidgetRow))
	{
		NewWidget->AddMetadata(MakeShared<FSlateTedsRowMetaData>(WidgetRow));
		DataStorage->CreateRelation(
			DataStorage->FindRelationType(IUiProvider::WidgetScopeRelationName),
			WidgetRow,
			ViewRow
		);
	}
	
	ViewWidgets.Add(ViewRow, { .TargetRow = TargetRow, .WidgetRow = WidgetRow, .Widget = NewWidget });
	
	return NewWidget.ToSharedRef();
}

}

#undef LOCTEXT_NAMESPACE
