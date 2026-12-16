// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Internationalization/Text.h"
#include "SubsonicActionEventViewCustomization.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SWidget;
class UScriptStruct;
struct FAssetData;
struct FSlateBrush;

namespace UE::Subsonic::Editor
{
	class SSubsonicSourceDropdown;

	/**
	 * The play action row's Source drop-down, an input-styled button naming what the action plays (its MetaSound, its
	 * Single mode wave, or its selection rule and wave count), and a panel listing MetaSound, Single and Selector under a
	 * "Source" header, the current one filled. MetaSound opens a page with an asset picker of the MetaSounds the action plays
	 * (see FSoundContainerConsumer::IsMetaSoundAsset); Single opens a page with an asset picker of exact SoundWaves;
	 * Selector opens a page of the rules a selector picks its wave by. A pick from another kind switches the action's kind
	 * (see FGeneratorSourcePlayContext::Sound). Every write goes through SSubsonicPlayActionCard, so each is one undo entry.
	 */
	class SSubsonicPlayActionSourceButton : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSubsonicPlayActionSourceButton) { }
			SLATE_ARGUMENT(FActionEventViewContext, Context)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs);

	private:
		const FSlateBrush* GetButtonIcon() const;
		FText GetButtonText() const;
		FText GetButtonToolTipText() const;
		FText GetMetaSoundSubtitle() const;
		FText GetSelectorSubtitle() const;
		FText GetSingleSubtitle() const;
		bool IsButtonTextDim() const;

		// Whether the action plays a MetaSound, its sound kind being the MetaSound kind.
		bool IsMetaSoundChosen() const;

		// Whether the action's container mode is a ModeType or one of its subtypes, so the Selector entry is filled for every
		// rule. False in the MetaSound kind.
		bool IsSoundModeChosen(const UScriptStruct* ModeType) const;

		// Whether the MetaSound picker hides Asset: one the action does not play.
		bool ShouldFilterMetaSoundAsset(const FAssetData& Asset) const;

		TSharedRef<SWidget> MakeMetaSoundPage();
		TSharedRef<SWidget> MakeSelectorPage();
		TSharedRef<SWidget> MakeSinglePage();
		TSharedRef<SWidget> MakeSourcePage();
		void OnMetaSoundPicked(const FAssetData& Asset);
		void OnSelectionChosen(const UScriptStruct* RuleType);
		void OnWavePicked(const FAssetData& Asset);
		void ShowMetaSoundPage();
		void ShowSelectorPage();
		void ShowSinglePage();

		FActionEventViewContext Context;
		TSharedPtr<SSubsonicSourceDropdown> Dropdown;
	};
} // namespace UE::Subsonic::Editor
