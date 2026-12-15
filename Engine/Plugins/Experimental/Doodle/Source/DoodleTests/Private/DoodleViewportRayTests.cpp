// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Camera/CameraTypes.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DoodleSlateViewportFunctions.h"
#include "DoodleView.h"
#include "Engine/EngineTypes.h"
#include "ImageCore.h"
#include "Math/IntPoint.h"
#include "Math/Ray.h"
#include "Math/Rotator.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Modes/DoodleEditorContext.h"
#include "Scripting/DoodleScriptTypes.h"
#include "Templates/Function.h"
#include "Viewport/DoodleEditorViewportRayFunctions.h"

namespace UE::Doodle::Tests
{
namespace Private
{
namespace
{

const FViewBox TestViewBox{ .Position = FVector2f::ZeroVector, .Size = FVector2f(1920.f, 1080.f) };

/** Makes a camera at the given location that looks along the X axis, with a horizontal FOV of 90 degrees read from a viewport of the given size */
FMinimalViewInfo MakeTestCamera(FVector InLocation, FIntPoint InCaptureSize)
{
	FMinimalViewInfo ViewInfo;
	ViewInfo.Location = InLocation;
	ViewInfo.Rotation = FRotator::ZeroRotator;
	ViewInfo.FOV = 90.f;
	ViewInfo.AspectRatio = static_cast<float>(InCaptureSize.X) / static_cast<float>(InCaptureSize.Y);
	return ViewInfo;
}

/** Returns the direction through a pixel of a camera that looks along the X axis with a horizontal FOV of 90 degrees */
FVector GetExpectedDirection(FVector2f InPixel, FIntPoint InCaptureSize)
{
	// At 90 degrees, the focal length in pixels is half of the width
	const double FocalLength = InCaptureSize.X * 0.5;
	return FVector(FocalLength, InPixel.X - InCaptureSize.X * 0.5, InCaptureSize.Y * 0.5 - InPixel.Y).GetSafeNormal();
}

/** Context that places a view box in a capture with a size mode, and has no pixels to read */
class FRayTestContext : public IEditorContext
{
public:
	FRayTestContext(ESizeMode InSizeMode, TOptional<FViewRect> InViewRect)
		: SizeMode(InSizeMode)
		, ViewRect(InViewRect)
	{
	}

	//~ Begin IEditorContext
	virtual UObject* GetProviderScope() const override
	{
		return nullptr;
	}

	virtual ESizeMode GetSizeMode() const override
	{
		return SizeMode;
	}

	virtual TOptional<FViewBox> GetViewBox() const override
	{
		return TestViewBox;
	}

	virtual TOptional<FViewRect> GetViewRect() const override
	{
		return ViewRect;
	}

	virtual TOptional<FIntPoint> GetCaptureSize() const override
	{
		return {};
	}

	virtual bool CaptureImage(TFunctionRef<void(FImageView)> InFunc) const override
	{
		return false;
	}

	virtual FString GetDescription() const override
	{
		return TEXT("DoodleViewportRayTest");
	}
	//~ End IEditorContext

protected:
	//~ Begin IEditorContext
	virtual UObject* OnFindContextObject(UClass* InContextObjectClass) const override
	{
		return nullptr;
	}
	//~ End IEditorContext

private:
	ESizeMode SizeMode;
	TOptional<FViewRect> ViewRect;
};

} // Anonymous namespace
} // Private

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleViewportRaySizeModeTest, "VirtualProduction.Doodle.ViewportRays.SizeMode", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleViewportRaySizeModeTest::RunTest(const FString& InParameters)
{
	const FIntPoint Wide(200, 100);
	const FIntPoint Tall(100, 200);

	TestEqual(TEXT("Y axis, wide"), GetViewportSizeMode(AspectRatio_MaintainYFOV, Wide), ESizeMode::FitHeight);
	TestEqual(TEXT("Y axis, tall"), GetViewportSizeMode(AspectRatio_MaintainYFOV, Tall), ESizeMode::FitHeight);
	TestEqual(TEXT("X axis, wide"), GetViewportSizeMode(AspectRatio_MaintainXFOV, Wide), ESizeMode::FitWidth);
	TestEqual(TEXT("X axis, tall"), GetViewportSizeMode(AspectRatio_MaintainXFOV, Tall), ESizeMode::FitWidth);
	TestEqual(TEXT("Major axis, wide"), GetViewportSizeMode(AspectRatio_MajorAxisFOV, Wide), ESizeMode::FitWidth);
	TestEqual(TEXT("Major axis, tall"), GetViewportSizeMode(AspectRatio_MajorAxisFOV, Tall), ESizeMode::FitHeight);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleViewportRayCaptureTransformTest, "VirtualProduction.Doodle.ViewportRays.CaptureTransform", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleViewportRayCaptureTransformTest::RunTest(const FString& InParameters)
{
	const FVector2f CaptureSize(200.f, 100.f);

	constexpr ESizeMode SizeModes[] =
		{
			ESizeMode::Stretch,
			ESizeMode::Fit,
			ESizeMode::FitWidth,
			ESizeMode::FitHeight,
			ESizeMode::Fill,
		};

	for (const ESizeMode SizeMode : SizeModes)
	{
		const FViewTransform Expected(
			{
				.ViewBox = Private::TestViewBox,
				.Viewport = { .Position = FVector2f::ZeroVector, .Size = CaptureSize },
				.SizeMode = SizeMode,
			});

		const Private::FRayTestContext Context(SizeMode, /*ViewRect*/{});
		TestTrue(FString::Printf(TEXT("Size mode %d places the view box over the whole capture"), static_cast<int32>(SizeMode)), MakeCaptureTransform(Context, CaptureSize).Equals(Expected));
	}

	// The view rect is the right half of the overlay
	const FViewRect ViewRect{ .Position = FVector2f(0.5f, 0.f), .Size = FVector2f(0.5f, 1.f) };
	const FViewTransform ExpectedWithRect(
		{
			.ViewBox = Private::TestViewBox,
			.Viewport = { .Position = FVector2f::ZeroVector, .Size = CaptureSize },
			.SizeMode = ESizeMode::Fit,
		});

	const Private::FRayTestContext ContextWithRect(ESizeMode::Fit, ViewRect);
	TestTrue(TEXT("The view rect doesn't apply to a capture"), MakeCaptureTransform(ContextWithRect, CaptureSize).Equals(ExpectedWithRect));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleViewportRayViewportTransformTest, "VirtualProduction.Doodle.ViewportRays.ViewportTransform", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleViewportRayViewportTransformTest::RunTest(const FString& InParameters)
{
	const FVector2f ViewportSize(200.f, 100.f);

	const FViewTransform ExpectedWithoutRect(
		{
			.ViewBox = Private::TestViewBox,
			.Viewport = { .Position = FVector2f::ZeroVector, .Size = ViewportSize },
			.SizeMode = ESizeMode::Fit,
		});

	const Private::FRayTestContext ContextWithoutRect(ESizeMode::Fit, /*ViewRect*/{});
	TestTrue(TEXT("Without a view rect, the view box covers the whole viewport"), MakeViewportTransform(ContextWithoutRect, ViewportSize).Equals(ExpectedWithoutRect));

	// The view rect is the right half of the viewport
	const FViewRect ViewRect{ .Position = FVector2f(0.5f, 0.f), .Size = FVector2f(0.5f, 1.f) };
	const FViewTransform ExpectedInRect(
		{
			.ViewBox = Private::TestViewBox,
			.Viewport = { .Position = FVector2f(100.f, 0.f), .Size = FVector2f(100.f, 100.f) },
			.SizeMode = ESizeMode::Fit,
		});

	const Private::FRayTestContext ContextInRect(ESizeMode::Fit, ViewRect);
	TestTrue(TEXT("The view rect places the view box in a part of the viewport"), MakeViewportTransform(ContextInRect, ViewportSize).Equals(ExpectedInRect));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleViewportRayDeprojectTest, "VirtualProduction.Doodle.ViewportRays.Deproject", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleViewportRayDeprojectTest::RunTest(const FString& InParameters)
{
	struct FTestCase
	{
		const TCHAR* Name = nullptr;
		EAspectRatioAxisConstraint AxisConstraint = AspectRatio_MaintainXFOV;
		FIntPoint CaptureSize = FIntPoint::ZeroValue;
		ESizeMode SizeMode = ESizeMode::Fit;
	};

	const FTestCase TestCases[] =
		{
			{ .Name = TEXT("X axis, wide"), .AxisConstraint = AspectRatio_MaintainXFOV, .CaptureSize = FIntPoint(200, 100), .SizeMode = ESizeMode::FitWidth },
			{ .Name = TEXT("X axis, tall"), .AxisConstraint = AspectRatio_MaintainXFOV, .CaptureSize = FIntPoint(100, 200), .SizeMode = ESizeMode::FitWidth },
			{ .Name = TEXT("Y axis, wide"), .AxisConstraint = AspectRatio_MaintainYFOV, .CaptureSize = FIntPoint(200, 100), .SizeMode = ESizeMode::FitHeight },
			{ .Name = TEXT("Y axis, tall"), .AxisConstraint = AspectRatio_MaintainYFOV, .CaptureSize = FIntPoint(100, 200), .SizeMode = ESizeMode::FitHeight },
			{ .Name = TEXT("Major axis, wide"), .AxisConstraint = AspectRatio_MajorAxisFOV, .CaptureSize = FIntPoint(200, 100), .SizeMode = ESizeMode::FitWidth },
			{ .Name = TEXT("Major axis, tall"), .AxisConstraint = AspectRatio_MajorAxisFOV, .CaptureSize = FIntPoint(100, 200), .SizeMode = ESizeMode::FitHeight },
		};

	const FVector CameraLocation(100., 200., 300.);

	// The corners and the center of the view box, and a point in it that is on neither axis of the view
	const FVector2f Points[] =
		{
			FVector2f(0.f, 0.f),
			FVector2f(1920.f, 0.f),
			FVector2f(1920.f, 1080.f),
			FVector2f(0.f, 1080.f),
			FVector2f(960.f, 540.f),
			FVector2f(1440.f, 270.f),
		};

	for (const FTestCase& TestCase : TestCases)
	{
		const FViewportRayView View = MakeViewportRayView(Private::MakeTestCamera(CameraLocation, TestCase.CaptureSize), TestCase.AxisConstraint, TestCase.CaptureSize, Private::TestViewBox);

		const FViewTransform ExpectedTransform(
			{
				.ViewBox = Private::TestViewBox,
				.Viewport = { .Position = FVector2f::ZeroVector, .Size = FVector2f(TestCase.CaptureSize) },
				.SizeMode = TestCase.SizeMode,
			});
		TestTrue(FString::Printf(TEXT("%s: the view box is fitted to the axis of the FOV"), TestCase.Name), View.Transform.Equals(ExpectedTransform));

		const TArray<FRay> Rays = DeprojectViewBoxPoints(View, Points);
		if (!TestEqual(FString::Printf(TEXT("%s: one ray for each point"), TestCase.Name), Rays.Num(), static_cast<int32>(UE_ARRAY_COUNT(Points))))
		{
			continue;
		}

		for (int32 Index = 0; Index < Rays.Num(); ++Index)
		{
			// The engine deprojects through whole pixels
			const FVector2f Pixel = ExpectedTransform.TransformPoint(Points[Index]);
			const FVector ExpectedDirection = Private::GetExpectedDirection(FVector2f(FMath::TruncToFloat(Pixel.X), FMath::TruncToFloat(Pixel.Y)), TestCase.CaptureSize);

			TestTrue(FString::Printf(TEXT("%s: the ray of point %d goes through its pixel, direction %s, expected %s"), TestCase.Name, Index, *Rays[Index].Direction.ToString(), *ExpectedDirection.ToString()), Rays[Index].Direction.Equals(ExpectedDirection, UE_KINDA_SMALL_NUMBER));

			// The ray starts on the near plane, and its line goes through the camera
			const double DistanceToCamera = FMath::PointDistToLine(CameraLocation, Rays[Index].Direction, Rays[Index].Origin);
			TestTrue(FString::Printf(TEXT("%s: the ray of point %d comes from the camera"), TestCase.Name, Index), DistanceToCamera < 0.01);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleViewportRayPrimitivePointsTest, "VirtualProduction.Doodle.ViewportRays.PrimitivePoints", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleViewportRayPrimitivePointsTest::RunTest(const FString& InParameters)
{
	struct FTestCase
	{
		const TCHAR* Name = nullptr;
		EDoodleScriptPrimitiveType Type = EDoodleScriptPrimitiveType::Line;
		TArray<FVector2D> Points;
		FVector2D Size = FVector2D::ZeroVector;
		TArray<FVector2f> Expected;
	};

	const FTestCase TestCases[] =
		{
			{
				.Name = TEXT("Line"),
				.Type = EDoodleScriptPrimitiveType::Line,
				.Points = { FVector2D(10., 20.), FVector2D(30., 40.) },
				.Expected = { FVector2f(10.f, 20.f), FVector2f(30.f, 40.f) },
			},
			{
				.Name = TEXT("FreeLine"),
				.Type = EDoodleScriptPrimitiveType::FreeLine,
				.Points = { FVector2D(10., 20.), FVector2D(30., 40.), FVector2D(50., 20.) },
				.Expected = { FVector2f(10.f, 20.f), FVector2f(30.f, 40.f), FVector2f(50.f, 20.f) },
			},
			{
				.Name = TEXT("Lasso"),
				.Type = EDoodleScriptPrimitiveType::Lasso,
				.Points = { FVector2D(10., 20.), FVector2D(30., 40.), FVector2D(50., 20.) },
				.Expected = { FVector2f(10.f, 20.f), FVector2f(30.f, 40.f), FVector2f(50.f, 20.f) },
			},
			{
				.Name = TEXT("Ellipse"),
				.Type = EDoodleScriptPrimitiveType::Ellipse,
				.Points = { FVector2D(100., 200.) },
				.Size = FVector2D(30., 10.),
				.Expected = { FVector2f(100.f, 200.f), FVector2f(130.f, 200.f), FVector2f(100.f, 210.f), FVector2f(70.f, 200.f), FVector2f(100.f, 190.f) },
			},
			{
				.Name = TEXT("Rectangle"),
				.Type = EDoodleScriptPrimitiveType::Rectangle,
				.Points = { FVector2D(100., 200.) },
				.Size = FVector2D(30., 10.),
				.Expected = { FVector2f(100.f, 200.f), FVector2f(130.f, 200.f), FVector2f(130.f, 210.f), FVector2f(100.f, 210.f) },
			},
			{
				.Name = TEXT("Triangle"),
				.Type = EDoodleScriptPrimitiveType::Triangle,
				.Points = { FVector2D(10., 20.), FVector2D(30., 40.), FVector2D(50., 20.) },
				.Expected = { FVector2f(10.f, 20.f), FVector2f(30.f, 40.f), FVector2f(50.f, 20.f) },
			},
			{
				.Name = TEXT("Arrow"),
				.Type = EDoodleScriptPrimitiveType::Arrow,
				.Points = { FVector2D(10., 20.), FVector2D(30., 40.) },
				.Expected = { FVector2f(10.f, 20.f), FVector2f(30.f, 40.f) },
			},
		};

	const FIntPoint CaptureSize(200, 100);
	const FViewportRayView View = MakeViewportRayView(Private::MakeTestCamera(FVector::ZeroVector, CaptureSize), AspectRatio_MaintainXFOV, CaptureSize, Private::TestViewBox);

	for (const FTestCase& TestCase : TestCases)
	{
		FDoodleScriptPrimitiveInfo Primitive;
		Primitive.Type = TestCase.Type;
		Primitive.Points = TestCase.Points;
		Primitive.Size = TestCase.Size;

		const TArray<FVector2f> Points = GetPrimitiveRayPoints(Primitive);
		TestEqual(FString::Printf(TEXT("%s: points to deproject"), TestCase.Name), Points, TestCase.Expected);
		TestEqual(FString::Printf(TEXT("%s: one ray for each point"), TestCase.Name), DeprojectViewBoxPoints(View, Points).Num(), TestCase.Expected.Num());
	}

	TestTrue(TEXT("A primitive without points has no points to deproject"), GetPrimitiveRayPoints(FDoodleScriptPrimitiveInfo()).IsEmpty());
	return true;
}

} // UE::Doodle::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
