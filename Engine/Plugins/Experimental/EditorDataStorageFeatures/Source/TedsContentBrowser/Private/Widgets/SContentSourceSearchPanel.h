// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FNavigableContentViewSpec;
class SBox;
class SNavigableContentView;

namespace TedsContentBrowser::Private
{
	class FContentSourceSearch;
	class SContentSourcePillBar;
	class SContentSourceSearchBox;

	/**
	 * The search panel of SNavigableContentView, above the table viewer: the filter button, which builds pills, the search box, which
	 * shows the search text and the badges of the view, the buttons of SNavigableContentView::MakeSearchButtons, then the pills. The
	 * box shows only the badges which are on, and neither the box nor the row shows a filter while the Filters panel of the view shows
	 * them
	 */
	class SContentSourceSearchPanel final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SContentSourceSearchPanel) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs, const TSharedRef<SNavigableContentView>& InView);

		// SWidget
		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
		virtual void OnFocusChanging(const FWeakWidgetPath& PreviousFocusPath, const FWidgetPath& NewWidgetPath, const FFocusEvent& InFocusEvent) override;
		// ~SWidget

	private:
		// The tests read the search box
		friend class ::FNavigableContentViewSpec;

		// Clears the badges of the search box, as the pill row shows them
		void ShowSearchBadges();

		// Shows the search text and its error in the search box
		void ShowSearchText();

		// Returns true if the row shows the pills: the search has a pill or a badge, and the Filters panel doesn't show them
		bool ShowsPills() const;

		TWeakPtr<FContentSourceSearch> Search;

		TWeakPtr<SNavigableContentView> View;

		TSharedPtr<SContentSourceSearchBox> SearchBox;

		TSharedPtr<SContentSourcePillBar> PillBar;

		// The pills share the search line only when they fit on it, else they take the line below. The toolbar doesn't wrap them, as
		// it would size their line from their height at another width
		TSharedPtr<SBox> InlinePillsBox;
		TSharedPtr<SBox> BelowPillsBox;
		bool bPillsInline = true;

		// The widgets of the search line beside the search box, for the width the pills leave it
		TSharedPtr<SWidget> FilterButtonBox;
		TSharedPtr<SWidget> SearchButtons;
	};
}

template <>
struct TWidgetTypeTraits<TedsContentBrowser::Private::SContentSourceSearchPanel>
{
	static constexpr bool SupportsInvalidation() { return true; }
};
