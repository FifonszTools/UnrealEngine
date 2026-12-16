// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Styling/ISlateStyle.h"
#include "Styling/SlateWidgetStyleAsset.h"
#include "Types/SlateEnums.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/NavigationBarStyle.h"
#include "Widgets/SCompoundWidget.h"

class SEditableText;
class SScrollBox;

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
}

namespace UE::Editor::DataStorage::NavigationContext
{

class SBreadcrumb;
class SBreadcrumbWell;

/**
 * Shows the history controls and breadcrumbs of a navigation context. Anything placed in the side slots sits inside the
 * bar, around them.
 */
class SNavigationBar : public SCompoundWidget
{
public:

	SLATE_BEGIN_ARGS(SNavigationBar)
		: _DataStorage(nullptr)
		, _Row(InvalidRowHandle)
		, _Style(nullptr)
	{}
		SLATE_ARGUMENT(ICoreProvider*, DataStorage)
		/** The navigation context. */
		SLATE_ARGUMENT(RowHandle, Row)
		SLATE_STYLE_ARGUMENT(FNavigationBarStyle, Style)
		/** Placed at the start of the bar, before the history controls. */
		SLATE_NAMED_SLOT(FArguments, LeftContent)
		/** Placed at the end of the bar, after the breadcrumbs. */
		SLATE_NAMED_SLOT(FArguments, RightContent)

	SLATE_END_ARGS()

	TEDSNAVIGATIONCONTEXT_API void Construct(const FArguments& InArgs);

	// SWidget interface
	TEDSNAVIGATIONCONTEXT_API virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;
	// End of SWidget interface

private:

	/**
	 * Makes the whole path of the breadcrumb at the index editable, hiding the breadcrumbs joined before it.
	 * @return Whether the edit started.
	 */
	bool BeginPathEdit(int32 BreadcrumbIndex);
	void EndPathEdit();
	void OnPathCommitted(const FText& NewText, ETextCommit::Type CommitType);
	FReply OnPathEditorKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent);

	bool CanGoBack() const;
	bool CanGoForward() const;
	FReply OnGoBack();
	FReply OnGoForward();

	void OnSelectedBreadcrumbChanged(const TSharedPtr<SBreadcrumb>& InBreadcrumb);
	/** Drops the path edit before the breadcrumbs change. */
	void OnBreadcrumbsChanging();

	ICoreProvider* DataStorage = nullptr;
	RowHandle ContextRow = InvalidRowHandle;

	const FNavigationBarStyle* Style = nullptr;

	TSharedPtr<SScrollBox> BreadcrumbScrollBox;

	TSharedPtr<SBreadcrumbWell> BreadcrumbWell;

	TSharedPtr<SEditableText> PathEditor;

	/** The breadcrumb currently showing the editable path. */
	TWeakPtr<SBreadcrumb> EditedBreadcrumb;

	/** The path the edit started from. */
	FString PathEditOriginal;

	bool bIsEditingPath = false;
};

}
