// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "FastUpdate/SlateInvalidationRoot.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Input/HittestGrid.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderTransform.h"
#include "RenderingThread.h"
#include "Slate/SRetainerWidget.h"
#include "Styling/CoreStyle.h"
#include "Templates/UnrealTemplate.h"
#include "Types/PaintArgs.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SCanvas.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"

extern int32 GDeferRetainedRenderingRenderThread;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRetainerRenderTransformTest, "Editor.UMG.Retainer.RootRenderTransformChange", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

namespace UE::UMG::Test::RetainerRenderTransform
{
	/** A leaf that draws one box, so it has cached elements to move. */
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
			++PaintCount;
			FSlateDrawElement::MakeBox(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(), FCoreStyle::Get().GetBrush("WhiteBrush"));
			return LayerId;
		}

		/** How many times OnPaint ran. */
		mutable int32 PaintCount = 0;
	};

	/** Another invalidation the probe gets in the same frame as its render transform change, the way a widget that changes content while it moves does. */
	enum class EExtraInvalidation
	{
		None,
		Paint,
		Layout,
	};

	const TCHAR* LexToString(EExtraInvalidation ExtraInvalidation)
	{
		switch (ExtraInvalidation)
		{
		case EExtraInvalidation::Paint:		return TEXT(", paint invalidated too");
		case EExtraInvalidation::Layout:	return TEXT(", layout invalidated too");
		default:							return TEXT("");
		}
	}

	struct FTestCase
	{
		/** The probe is the retainer's direct child, which makes it the root of the retainer's widget list. */
		bool bProbeIsListRoot = true;
		bool bRetainerRotated = true;
		bool bFastPathEnabled = true;
		EExtraInvalidation ExtraInvalidation = EExtraInvalidation::None;
	};

	FString TransformToString(const FSlateRenderTransform& Transform)
	{
		float A, B, C, D;
		Transform.GetMatrix().GetMatrix(A, B, C, D);
		return FString::Printf(TEXT("[%.3f %.3f; %.3f %.3f] + %s"), A, B, C, D, *Transform.GetTranslation().ToString());
	}

	bool IsNearlyEqual(const FSlateRenderTransform& A, const FSlateRenderTransform& B)
	{
		float A00, A01, A10, A11, B00, B01, B10, B11;
		A.GetMatrix().GetMatrix(A00, A01, A10, A11);
		B.GetMatrix().GetMatrix(B00, B01, B10, B11);
		return FMath::IsNearlyEqual(A00, B00, 0.001f) && FMath::IsNearlyEqual(A01, B01, 0.001f)
			&& FMath::IsNearlyEqual(A10, B10, 0.001f) && FMath::IsNearlyEqual(A11, B11, 0.001f)
			&& A.GetTranslation().Equals(B.GetTranslation(), 0.01);
	}

	bool IsRetainedRenderingEnabled()
	{
		const IConsoleVariable* RetainedRenderingCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.EnableRetainedRendering"));
		return RetainedRenderingCVar && RetainedRenderingCVar->GetInt() != 0;
	}

	void RunCase(FAutomationTestBase& Test, const FTestCase& Case)
	{
		const FString CaseName = FString::Printf(TEXT("probe %s, retainer %s, fast path %s%s"),
			Case.bProbeIsListRoot ? TEXT("is the list root") : TEXT("is nested"),
			Case.bRetainerRotated ? TEXT("rotated 30 degrees") : TEXT("not rotated"),
			Case.bFastPathEnabled ? TEXT("on") : TEXT("off"),
			LexToString(Case.ExtraInvalidation));
		if (!IsRetainedRenderingEnabled())
		{
			Test.AddWarning(FString::Printf(TEXT("%s: skipped, requires Slate.EnableRetainedRendering to be on."), *CaseName));
			return;
		}

		TSharedRef<SProbeWidget> Probe = SNew(SProbeWidget);
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(0.0f, 20.0f)));

		TSharedRef<SWidget> RetainerContent = Probe;
		if (!Case.bProbeIsListRoot)
		{
			RetainerContent = SNew(SBox)
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Top)
				[
					Probe
				];
		}

		// Rendering on phase re-lays out the retainer every frame, which hides a stale root, so render on invalidation only.
		TSharedRef<SRetainerWidget> Retainer = SNew(SRetainerWidget)
			.RenderOnPhase(false)
			.RenderOnInvalidation(true)
			[
				RetainerContent
			];

		const FVector2f WindowSize(400.0f, 400.0f);
		TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(WindowSize);
		Window->SetContent(Retainer);

		const FGeometry WindowGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
		const FSlateRenderTransform RetainerRenderTransform = Case.bRetainerRotated ? FSlateRenderTransform(FQuat2D(FMath::DegreesToRadians(30.0f))) : FSlateRenderTransform();
		const FGeometry RetainerGeometry = WindowGeometry.MakeChild(FVector2f(200.0f, 100.0f), FSlateLayoutTransform(FVector2f(100.0f, 100.0f)), RetainerRenderTransform, FVector2f(0.5f, 0.5f));

		FHittestGrid HittestGrid;
		HittestGrid.SetHittestArea(FVector2f::ZeroVector, WindowSize);

		auto PrepassAndPaint = [&Window, &Retainer, &HittestGrid, &RetainerGeometry]()
		{
			// ProcessInvalidation runs in SRetainerWidget::CustomPrepass, so the prepass has to run before each paint
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			FPaintArgs PaintArgs(&Window.Get(), HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f);
			Retainer->Paint(PaintArgs, RetainerGeometry, RetainerGeometry.GetRenderBoundingRect(), ElementList, 0, FWidgetStyle(), true);
		};

		auto GetDrawnTransform = [&Probe]()
		{
			return Probe->GetPaintSpaceGeometry().GetAccumulatedRenderTransform();
		};

		// The first paints take the slow path and settle the retainer
		PrepassAndPaint();
		PrepassAndPaint();

		const FVector2f Translations[] = { FVector2f(0.0f, 10.0f), FVector2f(0.0f, 0.0f), FVector2f(40.0f, 30.0f) };
		for (const FVector2f& Translation : Translations)
		{
			Probe->SetRenderTransform(FSlateRenderTransform(Translation));
			if (Case.ExtraInvalidation == EExtraInvalidation::Paint)
			{
				Probe->Invalidate(EInvalidateWidgetReason::Paint);
			}
			else if (Case.ExtraInvalidation == EExtraInvalidation::Layout)
			{
				Probe->Invalidate(EInvalidateWidgetReason::Layout);
			}
			PrepassAndPaint();
			const FSlateRenderTransform Drawn = GetDrawnTransform();

#if WITH_SLATE_DEBUGGING
			// The retainer shows its render target, so a move it does not redraw stays invisible
			const ESlateInvalidationPaintType PaintType = Retainer->GetLastPaintType();
			Test.AddErrorIfFalse(PaintType != ESlateInvalidationPaintType::None,
				FString::Printf(TEXT("%s: after the render translation changed to %s, the retainer did not redraw its render target."),
					*CaseName,
					*Translation.ToString()));

			// The fast path can move any widget that is painted in its paint parent's geometry. An unrotated retainer paints its child in its own geometry.
			if (Case.bFastPathEnabled && (!Case.bProbeIsListRoot || !Case.bRetainerRotated))
			{
				Test.AddErrorIfFalse(PaintType != ESlateInvalidationPaintType::Slow,
					FString::Printf(TEXT("%s: after the render translation changed to %s, the retainer took a slow path instead of the render transform fast path."),
						*CaseName,
						*Translation.ToString()));
			}
#endif

			// A slow path lays the probe out from scratch, the same way the first paint did
			Retainer->InvalidateRootLayout();
			PrepassAndPaint();
			const FSlateRenderTransform Expected = GetDrawnTransform();

			Test.AddErrorIfFalse(IsNearlyEqual(Drawn, Expected),
				FString::Printf(TEXT("%s: after the render translation changed to %s, the probe is drawn with %s instead of %s."),
					*CaseName,
					*Translation.ToString(),
					*TransformToString(Drawn),
					*TransformToString(Expected)));

			// A later paint-only frame takes the fast path again and must not apply a stale render transform
			Probe->Invalidate(EInvalidateWidgetReason::Paint);
			PrepassAndPaint();
			const FSlateRenderTransform Repainted = GetDrawnTransform();
			Test.AddErrorIfFalse(IsNearlyEqual(Repainted, Expected),
				FString::Printf(TEXT("%s: after the render translation changed to %s and a later paint-only invalidation, the probe is drawn with %s instead of %s."),
					*CaseName,
					*Translation.ToString(),
					*TransformToString(Repainted),
					*TransformToString(Expected)));
		}

		// The retainer renders to a texture on the render thread; finish that before its resources go away
		FlushRenderingCommands();
	}

	/** A retainer that is the list root of an invalidation panel keeps its children in its own widget list and hittest grid, which must follow the retainer when it moves. */
	void RunNestedRetainerCase(FAutomationTestBase& Test)
	{
		const TCHAR* CaseName = TEXT("retainer is the list root of an invalidation panel, fast path on");
		if (!IsRetainedRenderingEnabled())
		{
			Test.AddWarning(FString::Printf(TEXT("%s: skipped, requires Slate.EnableRetainedRendering to be on."), CaseName));
			return;
		}

		TSharedRef<SProbeWidget> Probe = SNew(SProbeWidget);
		TSharedRef<SRetainerWidget> Retainer = SNew(SRetainerWidget)
			.RenderOnPhase(false)
			.RenderOnInvalidation(true)
			[
				SNew(SBox)
				.HAlign(HAlign_Left)
				.VAlign(VAlign_Top)
				[
					Probe
				]
			];
		TSharedRef<SInvalidationPanel> Panel = SNew(SInvalidationPanel)
		[
			Retainer
		];
		Panel->SetCanCache(true);
		if (!Panel->GetCanCache())
		{
			Test.AddWarning(FString::Printf(TEXT("%s: skipped, requires Slate.EnableInvalidationPanels to be on and global invalidation to be off."), CaseName));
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
			// ProcessInvalidation runs in CustomPrepass, so the prepass has to run before each paint
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			FPaintArgs PaintArgs(&Window.Get(), HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f);
			Panel->Paint(PaintArgs, RootGeometry, RootGeometry.GetLayoutBoundingRect(), ElementList, 0, FWidgetStyle(), true);
		};

		auto GetProbeTranslation = [&Probe]()
		{
			return FVector2f(Probe->GetPaintSpaceGeometry().GetAccumulatedRenderTransform().GetTranslation());
		};

		PrepassAndPaint();
		PrepassAndPaint();
		const FVector2f OldTranslation = GetProbeTranslation();

		const FVector2f Translation(100.0f, 100.0f);
		Retainer->SetRenderTransform(FSlateRenderTransform(Translation));
		PrepassAndPaint();

		// The retainer's own hittest grid is built from its children's geometry when it paints them, so a child left at its old geometry is also hit-tested there
		const FVector2f Expected = OldTranslation + Translation;
		const FVector2f Drawn = GetProbeTranslation();
		Test.AddErrorIfFalse(Drawn.Equals(Expected, 0.01f),
			FString::Printf(TEXT("%s: after the retainer moved by %s, the probe inside it is at %s instead of %s."), CaseName, *Translation.ToString(), *Drawn.ToString(), *Expected.ToString()));

		FlushRenderingCommands();
	}

	/** Moving a widget that was culled moves no cached drawing, so the retainer must not redraw its render target for it. */
	void RunCulledProbeCase(FAutomationTestBase& Test)
	{
		const TCHAR* CaseName = TEXT("probe outside the retainer's culling rect, fast path on");
		if (!IsRetainedRenderingEnabled())
		{
			Test.AddWarning(FString::Printf(TEXT("%s: skipped, requires Slate.EnableRetainedRendering to be on."), CaseName));
			return;
		}

		// The probe's layout is outside the retainer, and its first render transform brings it into view so it paints and gets its geometry
		TSharedRef<SProbeWidget> Probe = SNew(SProbeWidget);
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(-950.0f, -950.0f)));

		// A canvas culls a child whose layout and render bounds are both outside its culling rect
		TSharedRef<SRetainerWidget> Retainer = SNew(SRetainerWidget)
			.RenderOnPhase(false)
			.RenderOnInvalidation(true)
			[
				SNew(SCanvas)
				+ SCanvas::Slot()
				.Position(FVector2D(1000.0, 1000.0))
				.Size(FVector2D(50.0, 20.0))
				[
					Probe
				]
			];

		const FVector2f WindowSize(400.0f, 400.0f);
		TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(WindowSize);
		Window->SetContent(Retainer);

		const FGeometry WindowGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
		const FGeometry RetainerGeometry = WindowGeometry.MakeChild(FVector2f(200.0f, 100.0f), FSlateLayoutTransform(FVector2f(100.0f, 100.0f)));

		FHittestGrid HittestGrid;
		HittestGrid.SetHittestArea(FVector2f::ZeroVector, WindowSize);

		auto PrepassAndPaint = [&Window, &Retainer, &HittestGrid, &RetainerGeometry]()
		{
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			FPaintArgs PaintArgs(&Window.Get(), HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f);
			Retainer->Paint(PaintArgs, RetainerGeometry, RetainerGeometry.GetRenderBoundingRect(), ElementList, 0, FWidgetStyle(), true);
		};

		PrepassAndPaint();
		PrepassAndPaint();

		// Move it out of view, and rebuild so the canvas culls it. It keeps its last geometry and has nothing cached.
		Probe->SetRenderTransform(FSlateRenderTransform());
		Retainer->InvalidateRootLayout();
		const int32 PaintCountBeforeCull = Probe->PaintCount;
		PrepassAndPaint();
		if (PaintCountBeforeCull == 0 || Probe->PaintCount != PaintCountBeforeCull)
		{
			Test.AddError(FString::Printf(TEXT("%s: the probe has to paint once in view and then be culled before it moves."), CaseName));
			return;
		}

		// Still outside the culling rect after the move
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(100.0f, 0.0f)));
		PrepassAndPaint();

#if WITH_SLATE_DEBUGGING
		Test.AddErrorIfFalse(Retainer->GetLastPaintType() == ESlateInvalidationPaintType::None,
			FString::Printf(TEXT("%s: moving the culled probe redrew the retainer's render target, though no cached drawing moved."), CaseName));
#endif

		FlushRenderingCommands();
	}
}

namespace UE::UMG::Test::RetainerRenderTransform
{
	/**
	 * The retainer becomes rotated in the frame its list root moves, so that frame's invalidation still treats the list root as movable by the fast path.
	 * @param bResizeHittestArea Also resize the root hit-test grid in that frame, which makes the retainer empty its widget list before its slow path.
	 */
	void RunRotateAndMoveCase(FAutomationTestBase& Test, const bool bResizeHittestArea)
	{
		const TCHAR* CaseName = bResizeHittestArea
			? TEXT("retainer rotated in the frame its list root moves and the hit-test area resizes, fast path on")
			: TEXT("retainer rotated in the frame its list root moves, fast path on");
		if (!IsRetainedRenderingEnabled())
		{
			Test.AddWarning(FString::Printf(TEXT("%s: skipped, requires Slate.EnableRetainedRendering to be on."), CaseName));
			return;
		}

		// The probe is the retainer's direct child, which makes it the root of the retainer's widget list
		TSharedRef<SProbeWidget> Probe = SNew(SProbeWidget);
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(0.0f, 20.0f)));
		TSharedRef<SRetainerWidget> Retainer = SNew(SRetainerWidget)
			.RenderOnPhase(false)
			.RenderOnInvalidation(true)
			[
				Probe
			];

		const FVector2f WindowSize(400.0f, 400.0f);
		TSharedRef<SWindow> Window = SNew(SWindow).ClientSize(WindowSize);
		Window->SetContent(Retainer);

		const FGeometry WindowGeometry = FGeometry::MakeRoot(WindowSize, FSlateLayoutTransform());
		auto MakeRetainerGeometry = [&WindowGeometry](const float Degrees)
		{
			return WindowGeometry.MakeChild(FVector2f(200.0f, 100.0f), FSlateLayoutTransform(FVector2f(100.0f, 100.0f)), FSlateRenderTransform(FQuat2D(FMath::DegreesToRadians(Degrees))), FVector2f(0.5f, 0.5f));
		};
		FGeometry RetainerGeometry = MakeRetainerGeometry(0.0f);

		FHittestGrid HittestGrid;
		HittestGrid.SetHittestArea(FVector2f::ZeroVector, WindowSize);

		auto PrepassAndPaint = [&Window, &Retainer, &HittestGrid, &RetainerGeometry]()
		{
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			FPaintArgs PaintArgs(&Window.Get(), HittestGrid, FVector2f::ZeroVector, 0.0, 1.0f / 60.0f);
			Retainer->Paint(PaintArgs, RetainerGeometry, RetainerGeometry.GetRenderBoundingRect(), ElementList, 0, FWidgetStyle(), true);
		};

		auto GetDrawnTransform = [&Probe]()
		{
			return Probe->GetPaintSpaceGeometry().GetAccumulatedRenderTransform();
		};

		PrepassAndPaint();
		PrepassAndPaint();

		// One frame: the retainer is rotated and the probe moves
		RetainerGeometry = MakeRetainerGeometry(30.0f);
		if (bResizeHittestArea)
		{
			HittestGrid.SetHittestArea(FVector2f::ZeroVector, WindowSize + FVector2f(100.0f, 100.0f));
		}
		Probe->SetRenderTransform(FSlateRenderTransform(FVector2f(40.0f, 30.0f)));
		PrepassAndPaint();

		// Later paint-only and layout-only frames, such as a hover, must not apply a stale render transform
		Probe->Invalidate(EInvalidateWidgetReason::Paint);
		PrepassAndPaint();
		const FSlateRenderTransform Repainted = GetDrawnTransform();
		Probe->Invalidate(EInvalidateWidgetReason::Layout);
		PrepassAndPaint();
		const FSlateRenderTransform Relaidout = GetDrawnTransform();

		// A slow path lays the probe out from scratch
		Retainer->InvalidateRootLayout();
		PrepassAndPaint();
		const FSlateRenderTransform Expected = GetDrawnTransform();

		Test.AddErrorIfFalse(IsNearlyEqual(Repainted, Expected),
			FString::Printf(TEXT("%s: after a later paint-only invalidation, the probe is drawn with %s instead of %s."), CaseName, *TransformToString(Repainted), *TransformToString(Expected)));
		Test.AddErrorIfFalse(IsNearlyEqual(Relaidout, Expected),
			FString::Printf(TEXT("%s: after a later layout-only invalidation, the probe is drawn with %s instead of %s."), CaseName, *TransformToString(Relaidout), *TransformToString(Expected)));

		FlushRenderingCommands();
	}
}

bool FRetainerRenderTransformTest::RunTest(const FString& Parameters)
{
	using namespace UE::UMG::Test::RetainerRenderTransform;

	if (!FSlateApplication::IsInitialized())
	{
		AddWarning(TEXT("Skipped: requires an initialized Slate application."));
		return true;
	}

	IConsoleVariable* FastPathCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Slate.EnableRenderTransformFastPath"));
	if (!FastPathCVar)
	{
		AddError(TEXT("Slate.EnableRenderTransformFastPath is missing."));
		return false;
	}
	const bool bFastPathWasEnabled = FastPathCVar->GetBool();

	// Deferred retained rendering only releases its draw buffers when application windows draw, so painting the retainer directly could block
	TGuardValue<int32> DeferGuard(GDeferRetainedRenderingRenderThread, 0);
	// Every paint here happens in one frame, and a work limit would queue them and leave the probe's geometry unchanged
	TGuardValue<int32> WorkLimitGuard(SRetainerWidget::Shared_MaxRetainerWorkPerFrame, 0);

	for (const bool bProbeIsListRoot : { true, false })
	{
		for (const bool bRetainerRotated : { true, false })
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
				for (const EExtraInvalidation ExtraInvalidation : { EExtraInvalidation::None, EExtraInvalidation::Paint, EExtraInvalidation::Layout })
				{
					RunCase(*this, FTestCase{ bProbeIsListRoot, bRetainerRotated, bFastPathEnabled, ExtraInvalidation });
				}
			}
		}
	}

	FastPathCVar->Set(true, ECVF_SetByCode);
	if (FastPathCVar->GetBool())
	{
		RunNestedRetainerCase(*this);
		RunCulledProbeCase(*this);
		RunRotateAndMoveCase(*this, false);
		RunRotateAndMoveCase(*this, true);
	}

	FastPathCVar->Set(bFastPathWasEnabled, ECVF_SetByCode);
	return true;
}

#endif //WITH_DEV_AUTOMATION_TESTS
