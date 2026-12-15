// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Brushes/SlateImageBrush.h"
#include "Layout/Geometry.h"
#include "Misc/AutomationTest.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateLayoutTransform.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Templates/SharedPointer.h"
#include "Utils/AudioToolkitFillPainterUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::WidgetToolkit::Tests
{
	bool ColorsNearlyEqual(const FLinearColor& InA, const FLinearColor& InB)
	{
		return InA.Equals(InB, UE_KINDA_SMALL_NUMBER);
	}

	// Minimal viewport standing in for a code-injected procedural fill; never rendered.
	class FTestProceduralViewport : public ISlateViewport
	{
	public:
		// ISlateViewport interface overrides
		virtual FIntPoint GetSize() const override
		{
			return FIntPoint(1, 1);
		}

		virtual FSlateShaderResource* GetViewportRenderTargetTexture() const override
		{
			return nullptr;
		}

		virtual bool RequiresVsync() const override
		{
			return false;
		}
	};

	FAudioToolkitFillPainterSettingsSlate MakeGradientFill(const int32 InNumStops)
	{
		FAudioToolkitFillPainterSettingsSlate Fill;
		Fill.FillMode = EAudioWidgetToolkitFillMode::Gradient;

		TArray<FAudioWidgetToolkitGradientStop> Stops;

		for (int32 Index = 0; Index < InNumStops; ++Index)
		{
			Stops.Add({ FLinearColor::White, static_cast<float>(Index) / FMath::Max(InNumStops - 1, 1) });
		}

		Fill.GradientStops = MoveTemp(Stops);

		return Fill;
	}
}

#define AUDIO_TOOLKIT_FILL_TEST_FLAGS (EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

// Gradient stop sampling: empty stops read white, a single stop reads its color everywhere, ramps interpolate between stops and clamp outside the outermost ones, and coincident stops form a hard step.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitGradientStopsSampleTest, "AudioWidgetToolkit.GradientStops.Sample", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitGradientStopsSampleTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;
	using namespace UE::Audio::WidgetToolkit::Tests;

	const TArray<FAudioWidgetToolkitGradientStop> EmptyStops;
	TestTrue(TEXT("Empty stops sample white"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(EmptyStops, 0.5f), FLinearColor::White));

	const TArray<FAudioWidgetToolkitGradientStop> SingleStop = { { FLinearColor::Red, 0.5f } };
	TestTrue(TEXT("Single stop samples its color below"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(SingleStop, 0.0f), FLinearColor::Red));
	TestTrue(TEXT("Single stop samples its color above"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(SingleStop, 1.0f), FLinearColor::Red));

	const TArray<FAudioWidgetToolkitGradientStop> Stops = {
		{ FLinearColor::Black, 0.25f },
		{ FLinearColor::White, 0.75f } };

	TestTrue(TEXT("Clamps below the first stop"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 0.0f), FLinearColor::Black));
	TestTrue(TEXT("Clamps above the last stop"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 1.0f), FLinearColor::White));
	TestTrue(TEXT("Samples the first stop at its position"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 0.25f), FLinearColor::Black));
	TestTrue(TEXT("Samples the last stop at its position"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 0.75f), FLinearColor::White));
	TestTrue(TEXT("Interpolates at the midpoint"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 0.5f), FLinearColor(0.5f, 0.5f, 0.5f)));
	TestTrue(TEXT("Interpolates at a quarter of the span"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(Stops, 0.375f), FLinearColor(0.25f, 0.25f, 0.25f)));

	const TArray<FAudioWidgetToolkitGradientStop> CoincidentStops = {
		{ FLinearColor::Red, 0.5f },
		{ FLinearColor::Blue, 0.5f } };

	TestTrue(TEXT("Coincident stops read the first color below the step"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(CoincidentStops, 0.4f), FLinearColor::Red));
	TestTrue(TEXT("Coincident stops read the last color above the step"), ColorsNearlyEqual(FillPainterSettingsUtils::SampleGradientStops(CoincidentStops, 0.6f), FLinearColor::Blue));

	return true;
}

// Gradient mode resolution: Auto and Radial fall back to the auto orientation, Horizontal and Vertical are fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitResolveGradientModeTest, "AudioWidgetToolkit.GradientMode.Resolve", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitResolveGradientModeTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestTrue(TEXT("Auto resolves to a vertical auto orientation"), FillPainterSettingsUtils::ResolveGradientMode(EAudioWidgetToolkitGradientMode::Auto, Orient_Vertical) == Orient_Vertical);
	TestTrue(TEXT("Auto resolves to a horizontal auto orientation"), FillPainterSettingsUtils::ResolveGradientMode(EAudioWidgetToolkitGradientMode::Auto, Orient_Horizontal) == Orient_Horizontal);
	TestTrue(TEXT("Radial falls back to the auto orientation"), FillPainterSettingsUtils::ResolveGradientMode(EAudioWidgetToolkitGradientMode::Radial, Orient_Horizontal) == Orient_Horizontal);
	TestTrue(TEXT("Horizontal is fixed"), FillPainterSettingsUtils::ResolveGradientMode(EAudioWidgetToolkitGradientMode::Horizontal, Orient_Vertical) == Orient_Horizontal);
	TestTrue(TEXT("Vertical is fixed"), FillPainterSettingsUtils::ResolveGradientMode(EAudioWidgetToolkitGradientMode::Vertical, Orient_Horizontal) == Orient_Vertical);

	return true;
}

// Grid triangle indices: two triangles per quad, all indices inside the vertex grid, degenerate grids produce nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitGridTriangleIndicesTest, "AudioWidgetToolkit.FillPainterUtils.GridTriangleIndices", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitGridTriangleIndicesTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	constexpr int32 NumMajorLines = 3;
	constexpr int32 NumMinorLines = 4;

	const TArray<SlateIndex> Indices = FillPainterUtils::BuildGridTriangleIndices(NumMajorLines, NumMinorLines);

	TestEqual(TEXT("Six indices per quad"), Indices.Num(), 6 * (NumMajorLines - 1) * (NumMinorLines - 1));

	for (const SlateIndex Index : Indices)
	{
		TestTrue(TEXT("Index inside the vertex grid"), static_cast<int32>(Index) < NumMajorLines * NumMinorLines);
	}

	// First quad: vertices 0/1 on the first major line, 4/5 on the second.
	const TArray<SlateIndex> ExpectedFirstQuad = { 0, 1, 4, 4, 1, 5 };

	for (int32 Index = 0; Index < ExpectedFirstQuad.Num(); ++Index)
	{
		TestEqual(TEXT("First quad triangle indices"), Indices[Index], ExpectedFirstQuad[Index]);
	}

	TestEqual(TEXT("A single major line has no quads"), FillPainterUtils::BuildGridTriangleIndices(1, NumMinorLines).Num(), 0);
	TestEqual(TEXT("A single minor line has no quads"), FillPainterUtils::BuildGridTriangleIndices(NumMajorLines, 1).Num(), 0);

	return true;
}

// The feather is one pixel in local space: the inverse of the geometry scale, and finite even at zero scale.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitComputeFeatherTest, "AudioWidgetToolkit.FillPainterUtils.ComputeFeather", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitComputeFeatherTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const FVector2f LocalSize(100.0f, 100.0f);

	TestNearlyEqual(TEXT("Unit scale feathers one unit"), FillPainterUtils::ComputeFeather(FGeometry::MakeRoot(LocalSize, FSlateLayoutTransform(1.0f))), 1.0f, UE_KINDA_SMALL_NUMBER);
	TestNearlyEqual(TEXT("Double scale feathers half a unit"), FillPainterUtils::ComputeFeather(FGeometry::MakeRoot(LocalSize, FSlateLayoutTransform(2.0f))), 0.5f, UE_KINDA_SMALL_NUMBER);

	const float ZeroScaleFeather = FillPainterUtils::ComputeFeather(FGeometry::MakeRoot(LocalSize, FSlateLayoutTransform(0.0f)));

	TestTrue(TEXT("Zero scale stays finite and positive"), FMath::IsFinite(ZeroScaleFeather) && ZeroScaleFeather > 0.0f);

	return true;
}

// The fill-mode predicates gate on both the mode and the content: a ramp needs two stops, a brush needs a resource, procedural needs a viewport.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitFillModePredicatesTest, "AudioWidgetToolkit.FillPainterUtils.FillModePredicates", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitFillModePredicatesTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;
	using namespace UE::Audio::WidgetToolkit::Tests;

	TestTrue(TEXT("Two gradient stops form a ramp"), FillPainterUtils::HasMultiStopGradient(MakeGradientFill(2)));
	TestFalse(TEXT("A single stop is no ramp"), FillPainterUtils::HasMultiStopGradient(MakeGradientFill(1)));
	TestFalse(TEXT("No stops is no ramp"), FillPainterUtils::HasMultiStopGradient(MakeGradientFill(0)));

	FAudioToolkitFillPainterSettingsSlate SolidWithStops = MakeGradientFill(2);
	SolidWithStops.FillMode = EAudioWidgetToolkitFillMode::Solid;

	TestFalse(TEXT("Stops outside gradient mode are ignored"), FillPainterUtils::HasMultiStopGradient(SolidWithStops));

	FAudioToolkitFillPainterSettingsSlate NamedBrushFill;
	NamedBrushFill.FillMode = EAudioWidgetToolkitFillMode::Brush;
	NamedBrushFill.Brush = FSlateImageBrush(FName("FakeImage"), FVector2f(8.0f, 8.0f));

	TestTrue(TEXT("A named brush is paintable"), FillPainterUtils::HasPaintableBrush(NamedBrushFill));

	FAudioToolkitFillPainterSettingsSlate EmptyBrushFill;
	EmptyBrushFill.FillMode = EAudioWidgetToolkitFillMode::Brush;

	TestFalse(TEXT("A brush without a resource is not paintable"), FillPainterUtils::HasPaintableBrush(EmptyBrushFill));

	NamedBrushFill.FillMode = EAudioWidgetToolkitFillMode::Solid;

	TestFalse(TEXT("A brush outside brush mode is ignored"), FillPainterUtils::HasPaintableBrush(NamedBrushFill));

	const TSharedPtr<const ISlateViewport> Viewport = MakeShared<FTestProceduralViewport>();

	FAudioToolkitFillPainterSettingsSlate ProceduralFill;
	ProceduralFill.FillMode = EAudioWidgetToolkitFillMode::Procedural;

	TestTrue(TEXT("Procedural mode with a viewport is enabled"), FillPainterUtils::HasProceduralModeEnabled(ProceduralFill, Viewport));
	TestFalse(TEXT("Procedural mode without a viewport is disabled"), FillPainterUtils::HasProceduralModeEnabled(ProceduralFill, nullptr));

	ProceduralFill.FillMode = EAudioWidgetToolkitFillMode::Solid;

	TestFalse(TEXT("A viewport outside procedural mode is ignored"), FillPainterUtils::HasProceduralModeEnabled(ProceduralFill, Viewport));

	return true;
}

// The solid fill color: the Color attribute (white when unset), except a single gradient stop reads that stop's color.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitSolidFillColorTest, "AudioWidgetToolkit.FillPainterUtils.SolidFillColor", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitSolidFillColorTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;
	using namespace UE::Audio::WidgetToolkit::Tests;

	FAudioToolkitFillPainterSettingsSlate SolidFill;

	TestTrue(TEXT("An unset color reads white"), ColorsNearlyEqual(FillPainterUtils::GetSolidFillColor(SolidFill), FLinearColor::White));

	SolidFill.Color = FLinearColor::Red;

	TestTrue(TEXT("Solid mode reads the color attribute"), ColorsNearlyEqual(FillPainterUtils::GetSolidFillColor(SolidFill), FLinearColor::Red));

	FAudioToolkitFillPainterSettingsSlate SingleStopFill = MakeGradientFill(0);
	SingleStopFill.GradientStops = TArray<FAudioWidgetToolkitGradientStop>{ { FLinearColor::Blue, 0.5f } };
	SingleStopFill.Color = FLinearColor::Red;

	TestTrue(TEXT("A single gradient stop reads that stop's color"), ColorsNearlyEqual(FillPainterUtils::GetSolidFillColor(SingleStopFill), FLinearColor::Blue));

	FAudioToolkitFillPainterSettingsSlate MultiStopFill = MakeGradientFill(2);
	MultiStopFill.Color = FLinearColor::Green;

	TestTrue(TEXT("A multi-stop gradient falls back to the color attribute"), ColorsNearlyEqual(FillPainterUtils::GetSolidFillColor(MultiStopFill), FLinearColor::Green));

	return true;
}

// Image draw effects: the given effects, plus NoGamma while the fill turns gamma correction off.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitImageDrawEffectsTest, "AudioWidgetToolkit.FillPainterUtils.ImageDrawEffects", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitImageDrawEffectsTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	FAudioToolkitFillPainterSettingsSlate Fill;

	TestTrue(TEXT("Gamma correction is on by default"), Fill.bGammaCorrection);
	TestTrue(TEXT("Gamma correction keeps no effects"), FillPainterUtils::GetImageDrawEffects(Fill, ESlateDrawEffect::None) == ESlateDrawEffect::None);
	TestTrue(TEXT("Gamma correction keeps the given effects"), FillPainterUtils::GetImageDrawEffects(Fill, ESlateDrawEffect::DisabledEffect) == ESlateDrawEffect::DisabledEffect);

	Fill.bGammaCorrection = false;

	TestTrue(TEXT("No gamma correction adds NoGamma"), FillPainterUtils::GetImageDrawEffects(Fill, ESlateDrawEffect::None) == ESlateDrawEffect::NoGamma);
	TestTrue(TEXT("No gamma correction keeps the given effects"), FillPainterUtils::GetImageDrawEffects(Fill, ESlateDrawEffect::DisabledEffect) == (ESlateDrawEffect::DisabledEffect | ESlateDrawEffect::NoGamma));

	return true;
}

// A fill start clips the fill to the part of the area from the start to the travel's end: the top of a vertical fill,
// which travels upward, and the right of a horizontal one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioWidgetToolkitTravelSpanFromStartTest, "AudioWidgetToolkit.FillPainterUtils.TravelSpanFromStart", AUDIO_TOOLKIT_FILL_TEST_FLAGS)
bool FAudioWidgetToolkitTravelSpanFromStartTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const FillPainterUtils::FLocalRect VerticalSpan = FillPainterUtils::ComputeTravelSpanFromStart(FVector2f(10.0f, 100.0f), Orient_Vertical, 0.25f);

	TestTrue(TEXT("A vertical span starts at the top"), VerticalSpan.Offset.Equals(FVector2f::ZeroVector));
	TestTrue(TEXT("A vertical span leaves out the bottom quarter"), VerticalSpan.Size.Equals(FVector2f(10.0f, 75.0f)));

	const FillPainterUtils::FLocalRect HorizontalSpan = FillPainterUtils::ComputeTravelSpanFromStart(FVector2f(100.0f, 10.0f), Orient_Horizontal, 0.25f);

	TestTrue(TEXT("A horizontal span starts a quarter in"), HorizontalSpan.Offset.Equals(FVector2f(25.0f, 0.0f)));
	TestTrue(TEXT("A horizontal span covers the rest"), HorizontalSpan.Size.Equals(FVector2f(75.0f, 10.0f)));

	const FillPainterUtils::FLocalRect ClampedSpan = FillPainterUtils::ComputeTravelSpanFromStart(FVector2f(10.0f, 100.0f), Orient_Vertical, 1.5f);

	TestTrue(TEXT("A start past the end leaves nothing"), ClampedSpan.Size.Equals(FVector2f(10.0f, 0.0f)));

	return true;
}

#undef AUDIO_TOOLKIT_FILL_TEST_FLAGS

#endif // WITH_DEV_AUTOMATION_TESTS
