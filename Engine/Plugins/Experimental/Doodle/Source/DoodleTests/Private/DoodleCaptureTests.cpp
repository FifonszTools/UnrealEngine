// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/AllOf.h"
#include "Containers/Array.h"
#include "DoodleScene.h"
#include "ImageCore.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/DoodleEditorCaptureFunctions.h"
#include "Modes/DoodleEditorContext.h"
#include "Modes/DoodleEditorDefaultMode.h"
#include "Primitives/DoodleRectangle.h"
#include "Templates/Function.h"
#include "Widgets/SDoodleEditorOverlay.h"

namespace UE::Doodle
{
namespace Tests
{
namespace Private
{
namespace
{

const FIntPoint CaptureSize(8, 4);

/** Color of the whole test context image */
const FColor BackgroundColor(10, 20, 30, 128);

/** Context with a solid background the capture puts under the drawings */
class FCaptureTestContext : public IEditorContext
{
public:
	//~ Begin IEditorContext
	virtual UObject* GetProviderScope() const override
	{
		return nullptr;
	}

	virtual ESizeMode GetSizeMode() const override
	{
		return ESizeMode::Fit;
	}

	virtual TOptional<FViewBox> GetViewBox() const override
	{
		return FViewBox{ .Position = FVector2f::ZeroVector, .Size = FVector2f(CaptureSize.X, CaptureSize.Y) };
	}

	virtual TOptional<FIntPoint> GetCaptureSize() const override
	{
		return CaptureSize;
	}

	virtual bool CaptureImage(TFunctionRef<void(FImageView)> InFunc) const override
	{
		TArray<FColor> Pixels;
		Pixels.Init(BackgroundColor, CaptureSize.X * CaptureSize.Y);
		InFunc(FImageView(Pixels.GetData(), CaptureSize.X, CaptureSize.Y, EGammaSpace::sRGB));
		return true;
	}

	virtual FString GetDescription() const override
	{
		return TEXT("DoodleCaptureTest");
	}
	//~ End IEditorContext

protected:
	//~ Begin IEditorContext
	virtual UObject* OnFindContextObject(UClass* InContextObjectClass) const override
	{
		return nullptr;
	}
	//~ End IEditorContext
};

} // Anonymous namespace
} // Private

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleCaptureContextTest, "VirtualProduction.Doodle.Capture.Context", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
bool FDoodleCaptureContextTest::RunTest(const FString& InParameters)
{
	// Captures render the drawings through the RHI
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped: capturing needs rendering. Run without -nullrhi."));
		return true;
	}

	const TSharedRef<SEditorOverlay> Overlay = SNew(SEditorOverlay)
		.Context(MakeShared<Private::FCaptureTestContext>());

	TArray<FColor> Pixels;
	const auto CopyPixels = [&Pixels](FImageView InImageView)
		{
			const TArrayView64<FColor> Colors = InImageView.AsBGRA8();
			Pixels = TArray<FColor>(Colors.GetData(), IntCastChecked<int32>(Colors.Num()));
			return true;
		};

	const int32 NumPixels = Private::CaptureSize.X * Private::CaptureSize.Y;

	Pixels.Reset();
	TestTrue(TEXT("Captures an empty overlay with context included"), CaptureScene(&Overlay.Get(), CopyPixels, FCaptureSceneOptions{ .bIncludeContext = true }));
	TestEqual(TEXT("With context included, an empty overlay captures at the context capture size"), Pixels.Num(), NumPixels);
	// The background is half transparent, so this also checks that the capture keeps the context alpha
	TestTrue(TEXT("With context included, an empty overlay capture keeps the context pixels, alpha included"), Algo::AllOf(Pixels,
		[](const FColor& InPixel)
		{
			return InPixel == Private::BackgroundColor;
		}));

	Pixels.Reset();
	TestTrue(TEXT("Captures an empty overlay with context excluded"), CaptureScene(&Overlay.Get(), CopyPixels, FCaptureSceneOptions{ .bIncludeContext = false }));
	TestEqual(TEXT("With context excluded, an empty overlay still captures at the context capture size"), Pixels.Num(), NumPixels);
	TestTrue(TEXT("With context excluded, an empty overlay capture has nothing drawn. Pixels are fully transparent"), Algo::AllOf(Pixels,
		[](const FColor& InPixel)
		{
			return InPixel.A == 0;
		}));

	const TSharedPtr<FDefaultMode> DefaultMode = Overlay->CastActiveMode<FDefaultMode>();
	if (!TestTrue(TEXT("The overlay starts in the default mode"), DefaultMode.IsValid()))
	{
		return false;
	}

	// Add a rectangle that covers the entire capture size
	DefaultMode->ModifyScratchScene(INVTEXT("Add Rectangle"),
		[](FDoodleScene& InOutScene)
		{
			InOutScene.Rectangles.AddRectangles({
				FRectangle
				{
					.Size = FVector2f(Private::CaptureSize.X, Private::CaptureSize.Y),
					.FillOpacity = 1.f,
					.BrushStyle  = { .Size = 1.f, .Color = FLinearColor::Red },
				}});
			InOutScene.MarkDirty();
			return true;
		}
		, /*bTransact*/false);

	Pixels.Reset();
	TestTrue(TEXT("Captures the context with a rectangle drawn"), CaptureScene(&Overlay.Get(), CopyPixels, FCaptureSceneOptions{ .bIncludeContext = true }));
	if (TestEqual(TEXT("Captures at the context capture size with a drawing"), Pixels.Num(), NumPixels))
	{
		const FColor& CenterPixel = Pixels[(Private::CaptureSize.Y / 2) * Private::CaptureSize.X + Private::CaptureSize.X / 2];
		TestNotEqual(TEXT("Draws the rectangle over the context"), CenterPixel, Private::BackgroundColor);
		TestEqual(TEXT("A filled rectangle is opaque over the context"), CenterPixel.A, uint8(255));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDoodleCaptureCropPixelsTest, "VirtualProduction.Doodle.Capture.CropPixels", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::ProductFilter)
bool FDoodleCaptureCropPixelsTest::RunTest(const FString& InParameters)
{
	// Each pixel of the 4x3 image holds its own coordinates in red and green
	constexpr int32 Width = 4;
	constexpr int32 Height = 3;
	TArray<FColor> Image;
	Image.Reserve(Width * Height);
	for (int32 Y = 0; Y < Height; ++Y)
	{
		for (int32 X = 0; X < Width; ++X)
		{
			Image.Add(FColor(static_cast<uint8>(X), static_cast<uint8>(Y), 0));
		}
	}

	const TArray<FColor> ExpectedInside = { FColor(1, 1, 0), FColor(2, 1, 0), FColor(1, 2, 0), FColor(2, 2, 0) };
	TestTrue(TEXT("Crops a rect inside the image, row by row"), CropPixels(Image, Width, FIntRect(1, 1, 3, 3)) == ExpectedInside);

	const TArray<FColor> ExpectedClipped = { FColor(2, 0, 0), FColor(3, 0, 0), FColor(2, 1, 0), FColor(3, 1, 0) };
	TestTrue(TEXT("Clips a rect that goes past the image"), CropPixels(Image, Width, FIntRect(2, -1, 6, 2)) == ExpectedClipped);

	TestTrue(TEXT("Crops the whole image to itself"), CropPixels(Image, Width, FIntRect(0, 0, Width, Height)) == Image);
	TestTrue(TEXT("Returns no pixels for a rect outside the image"), CropPixels(Image, Width, FIntRect(5, 5, 6, 6)).IsEmpty());
	TestTrue(TEXT("Returns no pixels for an image with no width"), CropPixels(Image, 0, FIntRect(0, 0, 2, 2)).IsEmpty());
	return true;
}

} // Tests
} // UE::Doodle

#endif // WITH_DEV_AUTOMATION_TESTS
