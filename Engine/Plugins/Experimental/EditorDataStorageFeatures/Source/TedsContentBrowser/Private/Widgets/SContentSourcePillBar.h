// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FNavigableContentViewSpec;
class SVerticalBox;
class SWrapBox;

namespace TedsContentBrowser::Private
{
	class FContentSourceSearch;

	/**
	 * The pills of the search, each a toggle of its own, labeled in Verse syntax: click turns it on or off, Ctrl+click shows only it,
	 * right-click edits or deletes it. Shown after the search box, or in the Filters panel
	 */
	class SContentSourcePillBar final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SContentSourcePillBar)
			: _bVertical(false)
		{}
			// One pill on each line, as in the Filters panel
			SLATE_ARGUMENT(bool, bVertical)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, const TSharedRef<FContentSourceSearch>& InSearch);

		// The width of the pills on one line
		float GetOneLineWidth() const;

	private:
		// The tests read the shown badges
		friend class ::FNavigableContentViewSpec;

		void RebuildPills();

		TSharedRef<SWidget> MakePill(int32 PillId);

		// A badge typed in the search box, such as "type:mesh", in the look of a pill: click turns it on or off, right-click removes it
		TSharedRef<SWidget> MakeBadgePill(const FString& Query);

		// The toggle of a pill or of a badge, with OnRightClick for its menu
		TSharedRef<SWidget> MakeFilterToggle(const FString& Label, const FText& ToolTip, const FLinearColor& Color, bool bIsOn,
			TFunction<void()> OnClick, TFunction<TSharedRef<SWidget>(const TWeakPtr<SWidget>&)> MakeContextMenu);

		TSharedRef<SWidget> MakePillContextMenu(int32 PillId, const TWeakPtr<SWidget>& WeakPillWidget);

		static constexpr float PillSpacing = 4.f;

		TWeakPtr<FContentSourceSearch> Search;
		TSharedPtr<SWrapBox> PillWrapBox;
		TSharedPtr<SVerticalBox> PillList;

		// The queries of the badges shown after the pills
		TArray<FString> ShownBadgeQueries;
	};

	/**
	 * Returns the filter popover whose check boxes build a pill: Done adds the checked values as a new pill, or saves them into the pill
	 * of PillId. InitialKey is the key selected first
	 */
	TSharedRef<SWidget> MakePillBuilder(const TSharedRef<FContentSourceSearch>& Search, const FString& InitialKey, int32 PillId = INDEX_NONE);
}
