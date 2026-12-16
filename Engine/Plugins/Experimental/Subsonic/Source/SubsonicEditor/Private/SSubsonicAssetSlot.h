// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ContentBrowserDelegates.h"
#include "Internationalization/Text.h"
#include "Misc/Attribute.h"
#include "Styling/SlateColor.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class SComboButton;
class UClass;
struct FSlateBrush;

namespace UE::Subsonic::Editor
{
	// Dashed slot that opens an asset picker on click, or runs OnClicked instead when it is bound; the owner handles drops.
	class SSubsonicAssetSlot : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SSubsonicAssetSlot)
			: _AllowedClass(nullptr)
			, _Icon(nullptr)
		{ }
			SLATE_ARGUMENT(const UClass*, AllowedClass)

			// The classes the picker lists, with their subclasses, in place of AllowedClass when set.
			SLATE_ARGUMENT(TArray<const UClass*>, AllowedClasses)

			SLATE_ARGUMENT(FText, Hint)

			// Null shows a plus.
			SLATE_ARGUMENT(const FSlateBrush*, Icon)

			SLATE_ARGUMENT(FText, PickerToolTipText)
			SLATE_ATTRIBUTE(bool, IsDropTarget)
			SLATE_EVENT(FOnShouldFilterAsset, OnShouldFilterAsset)
			SLATE_EVENT(FOnAssetSelected, OnAssetPicked)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs);

	private:
		void ClosePicker();
		FSlateColor GetContentColor() const;
		bool IsHighlighted() const;
		TSharedRef<SWidget> MakePickerMenu();

		TArray<const UClass*> AllowedClasses;
		TAttribute<bool> IsDropTarget;
		FOnShouldFilterAsset OnShouldFilterAsset;
		FOnAssetSelected OnAssetPicked;
		TSharedPtr<SComboButton> PickerButton;

		FSlateColor AccentColor;
		const FSlateBrush* DropTargetBrush = nullptr;
		FSlateColor OutlineColor;
	};
} // namespace UE::Subsonic::Editor
