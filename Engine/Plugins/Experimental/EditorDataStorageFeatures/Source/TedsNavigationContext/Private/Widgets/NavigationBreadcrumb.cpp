// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavigationBreadcrumb.h"

#include "Framework/Application/SlateApplication.h"
#include "Styling/StyleDefaults.h"
#include "TedsNavigationContext.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextMenus.h"
#include "TedsNavigationContextScopes.h"
#include "ToolMenus.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"


namespace UE::Editor::DataStorage::NavigationContext
{

// How long the mouse must dwell over a crumb before its directory steps become individually targetable.
static constexpr float PierceDwellSeconds = 1.0f;

// Chooses how a click on a crumb or one of its directory steps affects the sub-scope.
static ESubScopeMode GetSubScopeMode(const FPointerEvent& MouseEvent)
{
	if (MouseEvent.IsAltDown())
	{
		// Alt drops any sub-scope the crumb is in.
		return ESubScopeMode::Clear;
	}

	if (MouseEvent.IsShiftDown())
	{
		// Shift extends the sub-scope from the current target to the clicked one.
		return ESubScopeMode::SetOrExtend;
	}

	return ESubScopeMode::Default;
}

FPathRelation GetRelation(const SBreadcrumb* Context, const SBreadcrumb* Other)
{
	if (!Context || !Other)
	{
		return FPathRelation();
	}

	return GetRelation(Context->GetPathInfo(), Other->GetPathInfo());
}

void SBreadcrumb::Construct(const FArguments& InArgs)
{
	Style = InArgs._Style;
	DataStorage = InArgs._DataStorage;
	NavigationContextRow = InArgs._NavigationContextRow;
	TargetRow = InArgs._TargetRow;
	ViewRow = InArgs._ViewRow;
	PathInfo = InArgs._PathInfo;
	
	if (!ensure(DataStorage
		&& DataStorage->IsRowAvailable(NavigationContextRow)
		&& DataStorage->IsRowAvailable(TargetRow)
		&& DataStorage->IsRowAvailable(ViewRow)
		&& PathInfo.IsValid()
	))
	{
		ChildSlot
		[
			SNullWidget::NullWidget
		];
		return;
	}

	ChildSlot
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Expose(SeparatorSlot)
		[
			SNullWidget::NullWidget
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		[
			SAssignNew(ContentBorder, SBorder)
			.BorderImage(this, &SBreadcrumb::GetBackgroundBrush)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.Expose(DirectorySlot)
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNullWidget::NullWidget
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBreadcrumbStep)
					.OwnerCrumb(SharedThis(this))
					.TargetPath(PathInfo.FullPath)
					[
						SNew(STextBlock)
						.TextStyle(&Style->NameText)
						.Text(FText::FromString(PathInfo.PathSegments.Last()))
					]
				]
			]
		]
	];

	NormalContent = ContentBorder->GetContent();

	OnPreviousChanged();
	OnNextChanged();
}

void SBreadcrumb::SetEditContent(const TSharedPtr<SWidget>& InEditContent)
{
	// The editor is centered so it sits on the same line as the crumb's text.
	ContentBorder->SetContent(InEditContent
		? TSharedRef<SWidget>(SNew(SBox).VAlign(VAlign_Center)[InEditContent.ToSharedRef()])
		: NormalContent.ToSharedRef());
}

void SBreadcrumb::SetIsSelected(bool bInIsSelected)
{
	if (bInIsSelected != bIsSelected)
	{
		bIsSelected = bInIsSelected;
	}
}

void SBreadcrumb::SetContext(const TSharedPtr<SBreadcrumb>& InPrevious, const TSharedPtr<SBreadcrumb>& InNext)
{
	// Compare/Update the target relation and return whether it needed updating
	auto RelationWasDifferent = [this](FRelation& Relation, const TSharedPtr<SBreadcrumb>& Crumb)
	{
		bool bChanged = false;

		if (Relation.Crumb != Crumb)
		{
			Relation.Crumb = Crumb;
			bChanged = true;
		}

		FPathRelation NewRelation = GetRelation(this, Crumb.Get());
		if (Relation.Relation.Type != NewRelation.Type || Relation.Relation.CommonSteps != NewRelation.CommonSteps)
		{
			Relation.Relation = NewRelation;
			bChanged = true;
		}

		return bChanged;
	};

	// Recompute both relations and refresh the affected display in place when either changed.
	if (RelationWasDifferent(Previous, InPrevious))
	{
		OnPreviousChanged();
	}

	if (RelationWasDifferent(Next, InNext))
	{
		OnNextChanged();
	}
}

FReply SBreadcrumb::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	// This is intended to eventually roughly match the behavior of SDockTab::OnMouseButtonDown
	if (!HasMouseCapture())
	{
		if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
		{
			FNavigationController Controller(DataStorage, NavigationContextRow);
			Controller.NavigateTo({
				.TargetRow = TargetRow,
				.SubScopeMode = GetSubScopeMode(MouseEvent)
			});
			
			bIsPressed = true;
			// TODO Drag/Drop
			return FReply::Handled().CaptureMouse(SharedThis(this));
		}

		if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
		{
			// Claim the press so the context menu opens on release, matching other editor context menus.
			return FReply::Handled();
		}
	}

	return FReply::Unhandled();
}

FReply SBreadcrumb::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && bIsPressed)
	{
		bIsPressed = false;
		return FReply::Handled().ReleaseMouseCapture();
	}

	if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton && !bIsPressed)
	{
		OpenContextMenu(MouseEvent);
		return FReply::Handled();
	}

	return FReply::Unhandled();
}

void SBreadcrumb::OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent)
{
	SCompoundWidget::OnMouseCaptureLost(CaptureLostEvent);

	// The release that ends a press may never arrive (e.g. the window lost focus mid-click). Without this the crumb would
	// stay drawn as pressed and ignore right-clicks.
	bIsPressed = false;
}

void SBreadcrumb::OpenContextMenu(const FPointerEvent& MouseEvent)
{
	UToolMenus* ToolMenus = UToolMenus::Get();
	if (!ToolMenus || !DataStorage)
	{
		return;
	}

	// The navigation context, or any scope above it, can name the menu; anything else gets the default.
	FName MenuName = UTedsNavigationBreadcrumbMenuContext::GetDefaultMenuName();
	if (const FNavigationBreadcrumbMenuColumn* MenuColumn = FindScopeColumn<FNavigationBreadcrumbMenuColumn>(*DataStorage, NavigationContextRow,
		[](const FNavigationBreadcrumbMenuColumn& Candidate) { return !Candidate.MenuName.IsNone(); }))
	{
		if (ToolMenus->IsMenuRegistered(MenuColumn->MenuName))
		{
			MenuName = MenuColumn->MenuName;
		}
		else
		{
			UE_LOGF(LogTedsNavigationContext, Warning, "Breadcrumb context menu '%ls' isn't registered; using the default menu.", *MenuColumn->MenuName.ToString());
		}
	}

	if (!ToolMenus->IsMenuRegistered(MenuName))
	{
		return;
	}

	UTedsNavigationBreadcrumbMenuContext* MenuContext = NewObject<UTedsNavigationBreadcrumbMenuContext>();
	MenuContext->DataStorage = DataStorage;
	MenuContext->NavigationContextRow = NavigationContextRow;
	MenuContext->TargetRow = TargetRow;
	MenuContext->ViewRow = ViewRow;
	MenuContext->PathInfo = PathInfo;

	const TSharedRef<SWidget> MenuWidget = ToolMenus->GenerateWidget(MenuName, FToolMenuContext(MenuContext));

	const FWidgetPath WidgetPath = MouseEvent.GetEventPath() ? *MouseEvent.GetEventPath() : FWidgetPath();
	FSlateApplication::Get().PushMenu(
		AsShared(),
		WidgetPath,
		MenuWidget,
		MouseEvent.GetScreenSpacePosition(),
		FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
}

void SBreadcrumb::OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	SCompoundWidget::OnMouseEnter(MyGeometry, MouseEvent);

	// Start the dwell only for crumbs that actually expose targetable directory steps. Until it fires
	// the crumb shows its normal whole-node hover.
	if (bHasDirectorySteps && !bPierceMode && !DwellTimerHandle.IsValid())
	{
		DwellTimerHandle = RegisterActiveTimer(
			PierceDwellSeconds,
			FWidgetActiveTimerDelegate::CreateSP(this, &SBreadcrumb::OnDwellElapsed));
	}
}

void SBreadcrumb::OnMouseLeave(const FPointerEvent& MouseEvent)
{
	SCompoundWidget::OnMouseLeave(MouseEvent);

	if (DwellTimerHandle.IsValid())
	{
		UnRegisterActiveTimer(DwellTimerHandle.ToSharedRef());
		DwellTimerHandle.Reset();
	}

	SetPierceMode(false);
}

EActiveTimerReturnType SBreadcrumb::OnDwellElapsed(double InCurrentTime, float InDeltaTime)
{
	DwellTimerHandle.Reset();

	// Guard against a stale fire: only pierce if the mouse is still over the crumb.
	if (bHasDirectorySteps && IsHovered())
	{
		SetPierceMode(true);
	}

	return EActiveTimerReturnType::Stop;
}

void SBreadcrumb::SetPierceMode(bool bInPierceMode)
{
	if (bPierceMode != bInPierceMode)
	{
		bPierceMode = bInPierceMode;
	}
}

void SBreadcrumb::OnDirectoryStepClicked(const FString& TargetPath, ESubScopeMode SubScopeMode)
{
	FNavigationController Controller(DataStorage, NavigationContextRow);
	Controller.NavigateTo({
		.TargetPath = TargetPath,
		.RelativeTo = TargetRow,
		.Direction = EViewDirection::Left,
		.SubScopeMode = SubScopeMode,
		// Parent path steps can force a behavior. When they don't, the usual internal / external rules apply.
		.ScopeBehavior = Controller.ResolveBreadcrumbScopeBehavior(),
	});
}

void SBreadcrumb::OnPreviousChanged()
{
	if (!DirectorySlot || !SeparatorSlot)
	{
		return;
	}

	// The directory layout is about to be rebuilt, so drop any pierce state tied to the old steps.
	if (DwellTimerHandle.IsValid())
	{
		UnRegisterActiveTimer(DwellTimerHandle.ToSharedRef());
		DwellTimerHandle.Reset();
	}
	bPierceMode = false;
	bHasDirectorySteps = false;

	if (EnumHasAllFlags(Previous.Relation.Type, EPathRelation::Child))
	{
		// TODO: Better/svg-based joins
		SeparatorSlot->AttachWidget(
			SNew(STextBlock)
			.Text(INVTEXT("/"))
			.TextStyle(&Style->DelimiterText)
		);
	}
	else if (Previous.Crumb.IsValid())
	{
		SeparatorSlot->AttachWidget(
			SNew(SImage)
			.Image(&Style->NavigationJumpBrush)
			.DesiredSizeOverride(Style->IconSize)
			.ColorAndOpacity(Style->DelimiterText.ColorAndOpacity)
		);
	}
	else
	{
		SeparatorSlot->AttachWidget(SNullWidget::NullWidget);
	}

	if (EnumHasAllFlags(Previous.Relation.Type, EPathRelation::DirectChild))
	{
		// No need to show path information when this crumb is a direct child
		DirectorySlot->AttachWidget(SNullWidget::NullWidget);
	}
	else
	{
		TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox);

		int32 Backsteps = 0;
		if (Previous.Relation.CommonSteps > 0)
		{
			if (TSharedPtr<SBreadcrumb> PreviousCrumb = Previous.Crumb.Pin())
			{
				Backsteps = PreviousCrumb->PathInfo.PathSegments.Num() - Previous.Relation.CommonSteps;
			}
		}
		
		if (Backsteps > 0)
		{
			for (int32 Index = 0; Index < Backsteps; ++Index)
			{
				Box->AddSlot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.Text(INVTEXT("../"))
					.TextStyle(&Style->DirectoryText)
					.ColorAndOpacity(this, &SBreadcrumb::GetDirectoryColor)
				];
			}
		}

		// Add intermediate steps between parent (or nothing) and this item. Each is an individually
		// targetable directory step: inert until the crumb is pierced, then clickable in its own right.
		const int32 Length = PathInfo.PathSegments.Num() - 1 - Previous.Relation.CommonSteps;
		for (int32 Index = 0; Index < Length; ++Index)
		{
			const int32 RealIndex = Previous.Relation.CommonSteps + Index;

			// The step's target is the path prefix ending at this segment.
			// TODO: Use the FullPath to create a substring with the correct delimiters
			TArray<FString> PrefixSegments(PathInfo.PathSegments.GetData(), RealIndex + 1);
			const FString TargetPath = TEXT("/") + FString::Join(PrefixSegments, TEXT("/"));

			Box->AddSlot()
			.AutoWidth()
			[
				SNew(SBreadcrumbStep)
				.OwnerCrumb(SharedThis(this))
				.TargetPath(TargetPath)
				.ForegroundColor(this, &SBreadcrumb::GetDirectoryColor)
				[
					SNew(STextBlock)
					.TextStyle(&Style->DirectoryText)
					.Text(FText::FromString(PathInfo.PathSegments[RealIndex]))
				]
			];
			
			Box->AddSlot()
			.AutoWidth()
			[
				SNew(STextBlock)
				// TODO: Correct delimiter
				.Text(INVTEXT("/"))
				.TextStyle(&Style->DirectoryText)
				.ColorAndOpacity(this, &SBreadcrumb::GetDirectoryColor)
			];
		}

		// Only named intermediate steps are targetable; a crumb made up solely of backsteps can't pierce.
		bHasDirectorySteps = Length > 0;

		DirectorySlot->AttachWidget(Box);
	}
}

void SBreadcrumb::OnNextChanged()
{
	
}

FSlateColor SBreadcrumb::GetForegroundColor() const
{
	const FNavigationBreadcrumbStyle& Crumb = GetCurrentCrumbStyle();

	if (bIsPressed)
	{
		return Crumb.ActiveForegroundColor;
	}

	if (IsHovered())
	{
		return Crumb.HoveredForegroundColor;
	}

	return Crumb.NormalForegroundColor;
}
	
const FNavigationBreadcrumbStyle& SBreadcrumb::GetCurrentCrumbStyle() const
{
	// The selection state chooses which crumb style drives the breadcrumb's appearance.
	return bIsSelected ? Style->SelectedCrumb : Style->NormalCrumb;
}

const FSlateBrush* SBreadcrumb::GetBackgroundBrush() const
{
	const FNavigationBreadcrumbStyle& Crumb = GetCurrentCrumbStyle();

	if (bPierceMode)
	{
		return &Crumb.PiercedBrush;
	}

	if (bIsPressed)
	{
		return &Crumb.ActiveBrush;
	}
	
	if (IsHovered())
	{
		return &Crumb.HoveredBrush;
	}

	return &Crumb.NormalBrush;
}

FSlateColor SBreadcrumb::GetDirectoryColor() const
{
	const FNavigationBreadcrumbStyle& Crumb = GetCurrentCrumbStyle();

	if (bIsPressed)
	{
		return Crumb.ActiveDirectoryColor;
	}

	if (IsHovered())
	{
		return Crumb.HoveredDirectoryColor;
	}

	return Crumb.NormalDirectoryColor;
}

void SBreadcrumbStep::Construct(const FArguments& InArgs)
{
	OwnerCrumb = InArgs._OwnerCrumb;
	TargetPath = InArgs._TargetPath;
	ForegroundColor = InArgs._ForegroundColor;

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(this, &SBreadcrumbStep::GetBackgroundBrush)
		.Padding(0.0f)
		.VAlign(VAlign_Center)
		// TODO: Robust tooltips
		.ToolTipText(FText::FromString(TargetPath))
		[
			InArgs._Content.Widget
		]
	];
}

FReply SBreadcrumbStep::OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	TSharedPtr<SBreadcrumb> Owner = OwnerCrumb.Pin();

	// Until the crumb is pierced the step is inert: return Unhandled so the event bubbles up to the
	// crumb, which navigates to its own target.
	if (Owner && Owner->IsPierceActive() && MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		bIsPressed = true;
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}

	return FReply::Unhandled();
}

FReply SBreadcrumbStep::OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent)
{
	if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && bIsPressed)
	{
		bIsPressed = false;

		const bool bReleasedOverStep = MyGeometry.IsUnderLocation(MouseEvent.GetScreenSpacePosition());
		if (TSharedPtr<SBreadcrumb> Owner = OwnerCrumb.Pin(); bReleasedOverStep && Owner)
		{
			Owner->OnDirectoryStepClicked(TargetPath, GetSubScopeMode(MouseEvent));
		}

		return FReply::Handled().ReleaseMouseCapture();
	}

	return FReply::Unhandled();
}

void SBreadcrumbStep::OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent)
{
	bIsPressed = false;
}

const FSlateBrush* SBreadcrumbStep::GetBackgroundBrush() const
{
	TSharedPtr<SBreadcrumb> Owner = OwnerCrumb.Pin();

	// The step only carries its own background once the crumb has been pierced.
	if (!Owner || !Owner->IsPierceActive())
	{
		return FStyleDefaults::GetNoBrush();
	}

	const FNavigationBreadcrumbStyle& Crumb = Owner->GetCurrentCrumbStyle();

	if (bIsPressed)
	{
		return &Crumb.PiercedActiveStepBrush;
	}

	if (IsHovered())
	{
		return &Crumb.PiercedHoveredStepBrush;
	}

	return &Crumb.PiercedNormalStepBrush;
}

FSlateColor SBreadcrumbStep::GetForegroundColor() const
{
	TSharedPtr<SBreadcrumb> Owner = OwnerCrumb.Pin();
	if (!Owner || !Owner->IsPierceActive())
	{
		return ForegroundColor.Get(FSlateColor::UseForeground());
	}

	const FNavigationBreadcrumbStyle& Crumb = Owner->GetCurrentCrumbStyle();

	if (bIsPressed)
	{
		return Crumb.PiercedActiveStepColor;
	}

	if (IsHovered())
	{
		return Crumb.PiercedHoveredStepColor;
	}

	return Crumb.PiercedNormalStepColor;
}

}

