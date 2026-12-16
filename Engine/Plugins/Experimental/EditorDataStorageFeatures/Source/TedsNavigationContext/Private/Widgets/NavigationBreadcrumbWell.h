// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "Widgets/NavigationBarStyle.h"
#include "TedsNavigationContextColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Widgets/SPanel.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Layout/Children.h"
#include "Styling/SlateWidgetStyleAsset.h"
#include "Styling/ISlateStyle.h"


namespace UE::Editor::DataStorage::NavigationContext
{

class SBreadcrumb;

DECLARE_DELEGATE_OneParam(FBreadcrumbEvent, const TSharedPtr<SBreadcrumb>&);

/**
 * A panel that owns and lays out the row of SBreadcrumb widgets, modeled loosely on SDockingTabWell
 */
class SBreadcrumbWell : public SPanel
{
public:

	SLATE_BEGIN_ARGS(SBreadcrumbWell)
		: _Row(InvalidRowHandle)
		, _Style(nullptr)
	{}

		/** The navigation history row whose current view scope drives the breadcrumbs. */
		SLATE_ARGUMENT(RowHandle, Row)

		/** Optional style override. When unset, the module's navigation bar style is used. */
		SLATE_STYLE_ARGUMENT(FNavigationBarStyle, Style)

		/** Called with the selected breadcrumb when breadcrumbs are updated. */
		SLATE_EVENT(FBreadcrumbEvent, OnSelectedBreadcrumbChanged)

		/** Called before the breadcrumbs change for a new view scope, while the current ones still exist. */
		SLATE_EVENT(FSimpleDelegate, OnBreadcrumbsChanging)

	SLATE_END_ARGS()

	SBreadcrumbWell();
	virtual ~SBreadcrumbWell() override;

	void Construct(const FArguments& InArgs, ICoreProvider* InDataStorage);

	/** The breadcrumb at the index, or null when there is none. */
	TSharedPtr<SBreadcrumb> GetBreadcrumb(int32 Index) const;

	/** The index of the breadcrumb the widget path goes through, or INDEX_NONE when there is none. */
	int32 FindBreadcrumb(const FWidgetPath& InWidgetPath) const;

	/**
	 * The index of the first breadcrumb joined to the one at the index, where each breadcrumb from there is under its path
	 * and reads as one path split into segments. That is the index itself when there is none before it.
	 */
	int32 GetFirstJoined(int32 Index) const;

	/** Hides the breadcrumbs from Start up to, but not including, End. The ones still shown follow each other. */
	void SetHiddenBreadcrumbs(int32 Start, int32 End);

	// SPanel interface
	virtual void OnArrangeChildren(const FGeometry& AllottedGeometry, FArrangedChildren& ArrangedChildren) const override;
	virtual FVector2D ComputeDesiredSize(float) const override;
	virtual FChildren* GetChildren() override;
	// End of SPanel interface

	// SWidget interface
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;
	// End of SWidget interface

private:

	void OnChanged(RowHandle ChangedHandle);
	void UpdateBreadcrumbs();
	void ApplyBreadcrumbVisibility();

	ICoreProvider* DataStorage = nullptr;
	RowHandle HistoryRow = InvalidRowHandle;
	RowHandle CurrentViewScopeRow = InvalidRowHandle;

	TSlotlessChildren<SBreadcrumb> Breadcrumbs;

	/** Inclusive ranges of breadcrumbs in the current view scope's sub-scopes, in order. */
	TArray<FNavigationSubScopeItem> SubScopes;

	/** The index in SubScopes of the sub-scope the selected breadcrumb is in, or INDEX_NONE when there is none. */
	int32 ActiveSubScope = INDEX_NONE;

	const FNavigationBarStyle* Style = nullptr;

	/** The hidden breadcrumbs, from HiddenStart up to, but not including, HiddenEnd. */
	int32 HiddenStart = 0;
	int32 HiddenEnd = 0;

	FBreadcrumbEvent OnSelectedBreadcrumbChanged;
	FSimpleDelegate OnBreadcrumbsChanging;
};

}
