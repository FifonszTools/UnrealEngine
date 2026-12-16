// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#include "Containers/Array.h"
#include "Delegates/Delegate.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SDockTab;
struct FSlateBrush;

namespace UE::Insights
{

////////////////////////////////////////////////////////////////////////////////////////////////////

/** One row of the "How to use it" table: an input (mouse/keyboard action) and its effect. */
struct FPanelHelpInteraction
{
	FText Input;
	FText Effect;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

/** Content displayed by the panel help tooltip, in document order. */
struct FPanelHelpContent
{
	FText Title;
	TArray<FText> WhatLines;                    // "What this shows"; also the unexpanded tooltip
	TArray<FText> WhyLines;                     // "Why it's useful"
	TArray<FPanelHelpInteraction> Interactions; // "How to use it"
	TArray<FText> WorkflowSteps;                // "Example"
	FString DocsUrl;                            // empty = no "Learn more" link
};

////////////////////////////////////////////////////////////////////////////////////////////////////

DECLARE_DELEGATE_RetVal(FPanelHelpContent, FOnGetPanelHelpContent);

////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * The label for the modifier that Slate reports as IsControlDown(): "Cmd" on Mac, "Ctrl" elsewhere.
 * Mac swaps Control and Command in FModifierKeysState, so a Ctrl-checking shortcut is Cmd there.
 */
FText GetCtrlKeyLabel();

////////////////////////////////////////////////////////////////////////////////////////////////////

/**
 * A small info icon whose tooltip explains the hosting panel. The tooltip shows what the panel
 * shows, and expands - while Ctrl+Alt (Command+Option on Mac) is held - into the rest of the
 * text (why it is useful, how to use it, an example, docs link).
 *
 * Each panel provides its content through the OnGetContent delegate (invoked each time the
 * tooltip opens), so any panel - including ones added by plugins - can host this without
 * central registration.
 */
class SPanelHelpButton : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SPanelHelpButton)
		: _bVisibleOnlyWhenTabWellHidden(false)
		, _BackgroundBrush(nullptr)
	{}
		/** The content source; the button is collapsed if not bound. */
		SLATE_EVENT(FOnGetPanelHelpContent, OnGetContent)
		/**
		 * If true, the button is only visible while the parent tab's tab well is hidden
		 * (i.e. while a help button in the tab well has no place to show). Requires SetParentTab().
		 */
		SLATE_ARGUMENT(bool, bVisibleOnlyWhenTabWellHidden)
		/** Optional opaque backing brush, for hosts that paint custom content behind the button. */
		SLATE_ARGUMENT(const FSlateBrush*, BackgroundBrush)
		/** Optional fixed size; makes the button a square of this width and height. */
		SLATE_ARGUMENT(TOptional<float>, FixedSize)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Sets the tab hosting this panel; used to query tab well visibility. Can be called after Construct. */
	void SetParentTab(const TWeakPtr<SDockTab>& InParentTab) { ParentTabWeak = InParentTab; }

	/** The help button shown at the right side of a panel tab's tab well (for the foreground tab). */
	static TSharedRef<SWidget> MakeTabWellHelpButton(FOnGetPanelHelpContent InOnGetContent);

private:
	EVisibility GetAutoVisibility() const;

	TWeakPtr<SDockTab> ParentTabWeak;
};

////////////////////////////////////////////////////////////////////////////////////////////////////

} // namespace UE::Insights
