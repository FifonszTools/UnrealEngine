// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "CQTest.h"
#include "Framework/Application/SlateApplication.h"
#include "Internationalization/Text.h"
#include "Math/Vector2D.h"
#include "Misc/Timespan.h"
#include "Shared/WFTestScope.h"
#include "Slate/SRetainerWidget.h"
#include "Templates/SharedPointer.h"
#include "WFSubsystem.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::WidgetFinderTests::CachingPanels
{
	inline const TCHAR* CachingWindowTitle = TEXT("WidgetFinderCachingPanelTestWindow");

	/**
	 * Widgets inside the panels that cache or retain what they draw, as game UI commonly uses.
	 * Such a panel is an invalidation root: a change inside it is reported through the root, not by the widget.
	 */
	TEST_CLASS_WITH_FLAGS(WidgetFinderCachingPanels, "Editor.WidgetFinder.CachingPanels", WidgetFinderTestFlags)
	{
		FTestScope Scope;
		TSharedPtr<SWindow> Window;
		TSharedPtr<STextBlock> CachedText;
		TSharedPtr<STextBlock> RetainedText;
		/** What the retained text is bound to. */
		FString RetainedValue;

		static int32 Count(const TCHAR* Inner)
		{
			return RunQuery(FString::Printf(TEXT("and(windowtitle(%s), %s)"), CachingWindowTitle, Inner)).TotalMatchCount;
		}

		BEFORE_EACH()
		{
			Scope.Setup();

			CachedText = SNew(STextBlock).Text(FText::FromString(TEXT("WFCachedBefore")));
			// Bound, as a UMG text binding is: its update invalidates the text during the retainer's prepass, while the root is on its slow path.
			RetainedValue = TEXT("WFRetainedBefore");
			RetainedText = SNew(STextBlock).Text_Lambda([this]() { return FText::FromString(RetainedValue); });
			Window = SNew(SWindow)
				.Title(FText::FromString(CachingWindowTitle))
				.ClientSize(FVector2f(300.f, 200.f))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SInvalidationPanel)
						[
							CachedText.ToSharedRef()
						]
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SRetainerWidget)
						[
							RetainedText.ToSharedRef()
						]
					]
				];
			FSlateApplication::Get().AddWindow(Window.ToSharedRef());
			TickSlate();
		}

		AFTER_EACH()
		{
			if (Window.IsValid())
			{
				Window->RequestDestroyWindow();
				Window.Reset();
			}
			Scope.TearDown();
		}

		TEST_METHOD(TextChangedInsideAnInvalidationPanel_ReachesTheStore)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.Until([]()
				{
					TickSlate();
					return Count(TEXT("text(WFCachedBefore)")) == 1;
				}, FTimespan::FromSeconds(10.0))
				.Then([this]()
				{
					CachedText->SetText(FText::FromString(TEXT("WFCachedAfter")));
				})
				.Until([]()
				{
					TickSlate();
					return Count(TEXT("text(WFCachedAfter)")) == 1;
				}, FTimespan::FromSeconds(10.0))
				.Then([this]()
				{
					ASSERT_THAT(AreEqual(0, Count(TEXT("text(WFCachedBefore)")), TEXT("The old text is gone from the row")));
				});
		}

		/**
		 * A retainer's root is on its slow path while it prepasses, where it repaints everything and records no single widget.
		 * A text set from outside a paint would find the root back on its fast path, so the text is bound.
		 */
		TEST_METHOD(BoundTextChangedInsideARetainer_ReachesTheStore)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.Until([]()
				{
					TickSlate();
					return Count(TEXT("text(WFRetainedBefore)")) == 1;
				}, FTimespan::FromSeconds(10.0))
				.Then([this]()
				{
					RetainedValue = TEXT("WFRetainedAfter");
				})
				.Until([]()
				{
					TickSlate();
					return Count(TEXT("text(WFRetainedAfter)")) == 1;
				}, FTimespan::FromSeconds(10.0))
				.Then([this]()
				{
					ASSERT_THAT(AreEqual(0, Count(TEXT("text(WFRetainedBefore)")), TEXT("The old text is gone from the row")));
				});
		}
	};
}
