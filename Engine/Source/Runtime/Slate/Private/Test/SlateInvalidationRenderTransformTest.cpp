// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "FastUpdate/SlateInvalidationRoot.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Input/HittestGrid.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderTransform.h"
#include "SlateGlobals.h"
#include "SlateWidgetTestHelpers.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateInvalidationRenderTransformTest, "Slate.Invalidation.RenderTransformChange", UE::Slate::Test::WidgetHelpers::WidgetTestFlags)

namespace UE::Slate::Test::InvalidationRenderTransform
{
	/** A leaf that draws one box, so it has cached elements for the fast path to move. */
	class SProbeWidget : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SProbeWidget) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
		}

		virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override
		{
			return FVector2D(50.0, 20.0);
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			FSlateDrawElement::MakeBox(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(), FCoreStyle::Get().GetBrush("WhiteBrush"));
			return LayerId;
		}
	};

	struct FTestCase
	{
		/** The probe is the panel's direct child, which makes it the root of the panel's widget list. */
		bool bProbeIsListRoot = true;
		bool bFastPathEnabled = true;
	};

	void RunCase(FAutomationTestBase& Test, const FTestCase& Case)
	{
		const FString CaseName = FString::Printf(TEXT("probe %s, fast path %s"),
			Case.bProbeIsListRoot ? TEXT("is the list root") : TEXT("is nested"),
			Case.bFastPathEnabled ? TEXT("on") : TEXT("off"));

		TSharedRef<SProbeWidget> Probe = SNew(SProbeWidget);
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(0.0f, 20.0f)));

		TSharedRef<SWidget> PanelContent = Probe;
		if (!Case.bProbeIsListRoot)
		{
			PanelContent = SNew(SBox)
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Top)
				[
					Probe
				];
		}

		TSharedRef<SInvalidationPanel> Panel = SNew(SInvalidationPanel)
		[
			PanelContent
		];
		Panel->SetCanCache(true);
		if (!Panel->GetCanCache())
		{
			Test.AddWarning(TEXT("Skipped: requires Slate.EnableInvalidationPanels to be on."));
			return;
		}

		const FVector2f WindowSize(200.0f, 200.0f);
		TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(WindowSize);
		Window->SetContent(Panel);

		const FGeometry RootGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
		FHittestGrid HittestGrid;
		HittestGrid.SetHittestArea(FVector2f::ZeroVector, WindowSize);

		auto PrepassAndPaint = [&Window, &Panel, &HittestGrid, &RootGeometry]()
		{
			// ProcessInvalidation runs in SInvalidationPanel::CustomPrepass, so the prepass has to run before each paint
			Window->SlatePrepass(1.0f);
			WidgetHelpers::PaintInvalidationRoot(Window, Panel, HittestGrid, RootGeometry);
		};

		auto GetDrawnTranslation = [&Probe]()
		{
			return FVector2f(Probe->GetPaintSpaceGeometry().GetAccumulatedRenderTransform().GetTranslation());
		};

		// The first paint is a slow path and lays the probe out at its true position. The second settles the panel's prepass.
		PrepassAndPaint();
		PrepassAndPaint();
		const FVector2f LayoutTranslation = GetDrawnTranslation() - FVector2f(0.0f, 20.0f);

		// Move the probe over several frames, the way an animation or a per-tick Blueprint does
		const FVector2f Translations[] = { FVector2f(0.0f, 15.0f), FVector2f(0.0f, 10.0f), FVector2f(0.0f, 5.0f), FVector2f(0.0f, 0.0f), FVector2f(80.0f, 60.0f) };
		for (const FVector2f& Translation : Translations)
		{
			Probe->SetRenderTransform(FSlateRenderTransform(Translation));
			PrepassAndPaint();

			const FVector2f Expected = LayoutTranslation + Translation;
			const FVector2f Drawn = GetDrawnTranslation();
#if WITH_SLATE_DEBUGGING
			const TCHAR* PaintType = Panel->GetLastPaintType() == ESlateInvalidationPaintType::Fast ? TEXT("fast") : TEXT("slow");
#else
			const TCHAR* PaintType = TEXT("unknown");
#endif
			Test.AddErrorIfFalse(Drawn.Equals(Expected, 0.01f),
				FString::Printf(TEXT("%s: after the render translation changed to %s, the probe is drawn at %s instead of %s (%s paint)."),
					*CaseName,
					*Translation.ToString(),
					*Drawn.ToString(),
					*Expected.ToString(),
					PaintType));

#if WITH_SLATE_DEBUGGING
			// The panel paints its children in its own geometry, so the fast path can move any of them, the list root included
			if (Case.bFastPathEnabled)
			{
				Test.AddErrorIfFalse(Panel->GetLastPaintType() == ESlateInvalidationPaintType::Fast,
					FString::Printf(TEXT("%s: after the render translation changed to %s, the panel took a slow path instead of the render transform fast path."),
						*CaseName,
						*Translation.ToString()));
			}
#endif
		}
	}
}

bool FSlateInvalidationRenderTransformTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::InvalidationRenderTransform;

	if (!FSlateApplication::IsInitialized())
	{
		AddWarning(TEXT("Skipped: requires an initialized Slate application."));
		return true;
	}

	// Under global invalidation SInvalidationPanel::GetCanCache() is false, so the panel never becomes its own invalidation root
	if (GSlateEnableGlobalInvalidation)
	{
		AddWarning(TEXT("Skipped: requires Slate.EnableGlobalInvalidation to be off."));
		return true;
	}

	IConsoleVariable* FastPathCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.EnableRenderTransformFastPath"));
	if (!FastPathCVar)
	{
		AddError(TEXT("Slate.EnableRenderTransformFastPath is missing."));
		return false;
	}
	const bool bFastPathWasEnabled = FastPathCVar->GetBool();

	for (const bool bProbeIsListRoot : { true, false })
	{
		for (const bool bFastPathEnabled : { true, false })
		{
			FastPathCVar->Set(bFastPathEnabled, ECVF_SetByCode);
			// A higher priority setting, such as one from the console, wins over SetByCode
			if (FastPathCVar->GetBool() != bFastPathEnabled)
			{
				AddWarning(TEXT("Skipped a case: Slate.EnableRenderTransformFastPath is set at a higher priority than code."));
				continue;
			}
			RunCase(*this, FTestCase{ bProbeIsListRoot, bFastPathEnabled });
		}
	}

	FastPathCVar->Set(bFastPathWasEnabled, ECVF_SetByCode);
	return true;
}

#endif //WITH_AUTOMATION_WORKER
