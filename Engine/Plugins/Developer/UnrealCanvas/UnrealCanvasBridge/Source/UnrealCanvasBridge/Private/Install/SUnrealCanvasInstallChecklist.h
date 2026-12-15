// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Install/UnrealCanvasInstallChecklist.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SVerticalBox;

namespace UE::UnrealCanvasBridge
{
	/**
	 * The install card's list of what an installer run installs: each planned item under its
	 * localized label, with its size and its state.
	 *
	 * Collapsed, and so taking no space, until the run's plan arrives. A server whose runner predates
	 * the plan event never sends one, so the card it sits in looks and behaves as it did before.
	 * Sits beside the card's overall progress bar rather than replacing it.
	 */
	class SUnrealCanvasInstallChecklist : public SCompoundWidget
	{
	public:
		/** Re-fetched every frame rather than captured, as the install card's own lambdas do: the
		 *  installer belongs to the module, which can unload while the card is on screen. Null is fine. */
		DECLARE_DELEGATE_RetVal(const FUnrealCanvasInstallChecklist*, FOnGetChecklist);

		SLATE_BEGIN_ARGS(SUnrealCanvasInstallChecklist) {}
			SLATE_EVENT(FOnGetChecklist, OnGetChecklist)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs);

		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

		/** Visible only once a plan with at least one item has arrived. */
		static EVisibility GetVisibilityFor(const FUnrealCanvasInstallChecklist* Checklist);

		/** The state column's text: "Pending", "Downloading 42%", "Installed", "Already installed" or "Failed". */
		static FText DescribeState(const FUnrealCanvasInstallChecklistItem& Item);

		/** The size column's text, or empty when the size is unknown. */
		static FText DescribeSize(const FUnrealCanvasInstallChecklistItem& Item);

	private:
		EVisibility GetChecklistVisibility() const;
		const FUnrealCanvasInstallChecklist* GetChecklist() const;
		const FUnrealCanvasInstallChecklistItem* FindItem(int32 Index) const;
		void RebuildRows();

		FOnGetChecklist OnGetChecklist;
		TSharedPtr<SVerticalBox> Rows;

		/** The plan generation Rows were built for. Unset before the first build. */
		TOptional<uint32> BuiltGeneration;
	};
}
