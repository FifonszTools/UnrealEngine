// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "Widgets/NavigationBarStyle.h"
#include "TedsNavigationContextController.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Styling/SlateWidgetStyleAsset.h"
#include "Styling/ISlateStyle.h"

class SBorder;

namespace UE::Editor::DataStorage::NavigationContext
{

class SBreadcrumbStep;

class SBreadcrumb : public SCompoundWidget
{
	friend class SBreadcrumbStep;

public:
	SLATE_BEGIN_ARGS(SBreadcrumb)
		: _DataStorage(nullptr)
		, _NavigationContextRow(InvalidRowHandle)
		, _TargetRow(InvalidRowHandle)
		, _ViewRow(InvalidRowHandle)
		, _Style(&FNavigationBarStyle::GetDefault())
	{}
	
		SLATE_ARGUMENT(ICoreProvider*, DataStorage)
	
		/** The row that owns this view */ 
		SLATE_ARGUMENT(RowHandle, NavigationContextRow)
	
		/** The target row this breadcrumb represents. */
		SLATE_ARGUMENT(RowHandle, TargetRow)

		/** The view row associated with this breadcrumb's location. */
		SLATE_ARGUMENT(RowHandle, ViewRow)

		/** The resolved path this breadcrumb displays. */
		SLATE_ARGUMENT(FPathInfo, PathInfo)
	
		
	
		/** The style used to draw the breadcrumb's background in its various states. */
		SLATE_STYLE_ARGUMENT(FNavigationBarStyle, Style)


	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	void SetIsSelected(bool bInIsSelected);
	void SetContext(const TSharedPtr<SBreadcrumb>& InPrevious, const TSharedPtr<SBreadcrumb>& InNext);

	RowHandle GetTargetRow() const { return TargetRow; }
	RowHandle GetViewRow() const { return ViewRow; }
	const FPathInfo& GetPathInfo() const { return PathInfo; }

	// The style of the crumb's name, so edited text can match it.
	const FTextBlockStyle& GetNameTextStyle() const { return Style->NameText; }

	/** Shows the widget in place of the breadcrumb's own content, or the content again when null. */
	void SetEditContent(const TSharedPtr<SWidget>& InEditContent);

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override;
	virtual void OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override;

	virtual FSlateColor GetForegroundColor() const override;

	/** Whether the crumb has dwell-expanded so its directory steps are individually targetable. */
	bool IsPierceActive() const { return bPierceMode; }

private:
	void OnPreviousChanged();
	void OnNextChanged();

	/** Fired after the mouse has dwelled over the crumb long enough to expose its directory steps. */
	EActiveTimerReturnType OnDwellElapsed(double InCurrentTime, float InDeltaTime);

	void SetPierceMode(bool bInPierceMode);

	/** Opens the UToolMenus breadcrumb context menu at the mouse location. */
	void OpenContextMenu(const FPointerEvent& MouseEvent);

	void OnDirectoryStepClicked(const FString& TargetPath, ESubScopeMode SubScopeMode);
	const FNavigationBreadcrumbStyle& GetCurrentCrumbStyle() const;
	const FSlateBrush* GetBackgroundBrush() const;
	FSlateColor GetDirectoryColor() const;

	struct FRelation
	{
		TWeakPtr<SBreadcrumb> Crumb;
		FPathRelation Relation;
	};

	ICoreProvider* DataStorage = nullptr;
	RowHandle NavigationContextRow = InvalidRowHandle;
	RowHandle TargetRow = InvalidRowHandle;
	RowHandle ViewRow = InvalidRowHandle;
	FPathInfo PathInfo;

	bool bIsSelected = false;

	/** Holds either the breadcrumb's own content or the widget that edits it. */
	TSharedPtr<SBorder> ContentBorder;

	TSharedPtr<SWidget> NormalContent;

	FRelation Previous;
	FRelation Next;
	
	const FNavigationBarStyle* Style = nullptr;

	/** Represents the join between the previous and this item. Never selected. */
	SHorizontalBox::FSlot* SeparatorSlot = nullptr;

	/** Displays the parent path segments of this item if appropriate. Part of selecting the item and selectable itself. */
	SHorizontalBox::FSlot* DirectorySlot = nullptr;

	bool bIsPressed = false;

	/** True once the dwell timer has elapsed and the directory steps are individually targetable. */
	bool bPierceMode = false;

	/** True when this crumb is currently displaying targetable directory steps (i.e. can be pierced). */
	bool bHasDirectorySteps = false;

	/** Pending dwell timer registered while the mouse hovers the crumb; fires OnDwellElapsed once. */
	TSharedPtr<FActiveTimerHandle> DwellTimerHandle;
};

/**
 * A single directory step drawn inside a breadcrumb. Until the owning crumb is pierced the step is
 * inert: it renders as part of the crumb and passes clicks through so the crumb navigates to its own
 * location. Once pierced, the step highlights on hover and navigates to its own directory path.
 */
class SBreadcrumbStep : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SBreadcrumbStep) {}
		/** The crumb this step belongs to; consulted for pierce state and the active crumb style. */
		SLATE_ARGUMENT(TWeakPtr<SBreadcrumb>, OwnerCrumb)

		/** The path this step navigates to when clicked while pierced. */
		SLATE_ARGUMENT(FString, TargetPath)
		
		/** The foreground color */
		SLATE_ATTRIBUTE(FSlateColor, ForegroundColor)

		/** The content drawn inside the step's background (typically the directory-segment text). */
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override;
	virtual FSlateColor GetForegroundColor() const override;

private:
	/** The step's own background brush, drawn only while the owning crumb is pierced. */
	const FSlateBrush* GetBackgroundBrush() const;

	TWeakPtr<SBreadcrumb> OwnerCrumb;
	FString TargetPath;
	
	TAttribute<FSlateColor> ForegroundColor;

	bool bIsPressed = false;
};

}
