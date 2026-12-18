// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/ParallelFor.h"
#include "Async/TaskGraphInterfaces.h"
#include "AsyncFunctionResult/AsyncFunctionResultString.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "ImageUtils.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "RHI.h"
#include "Rendering/TextureReadbacks.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/Package.h"

namespace TextureReadbacksTests
{
	static constexpr EAutomationTestFlags PureFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
	static constexpr EAutomationTestFlags GpuFlags = PureFlags | EAutomationTestFlags::NonNullRHI;

	static bool CanUseRHI()
	{
		return GIsRHIInitialized && GDynamicRHI && !GUsingNullRHI && FApp::CanEverRender() && GIsThreadedRendering && !IsOpenGLPlatform(GMaxRHIShaderPlatform);
	}

	static TStrongObjectPtr<UTextureRenderTarget2D> MakeTarget(const int32 Width, const int32 Height, const FLinearColor& Color)
	{
		TStrongObjectPtr<UTextureRenderTarget2D> Target(NewObject<UTextureRenderTarget2D>(GetTransientPackage()));
		Target->ClearColor = Color;
		Target->InitCustomFormat(Width, Height, PF_B8G8R8A8, /*bInForceLinearGamma=*/true);
		Target->UpdateResourceImmediate(/*bClearRenderTarget=*/true);
		return Target;
	}

	// The heartbeat completes readbacks without the game thread, so blocking here is safe.
	static bool WaitFor(TFuture<FImageUtils::FReadbackResult>& Future, FImageUtils::FReadbackResult& OutResult)
	{
		if (!Future.WaitFor(FTimespan::FromSeconds(15)))
		{
			return false;
		}
		OutResult = Future.Consume();
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksFormatTest, "System.Engine.Rendering.TextureReadbacks.Formats", TextureReadbacksTests::PureFlags)
bool FTextureReadbacksFormatTest::RunTest(const FString&)
{
	using namespace UE::TextureReadbacks;
	for (const EPixelFormat Format : {PF_B8G8R8A8, PF_FloatRGBA, PF_A32B32G32R32F, PF_R8G8, PF_G8, PF_R16F, PF_G16, PF_A16B16G16R16, PF_A2B10G10R10, PF_FloatRGB, PF_FloatR11G11B10, PF_G16R16})
	{
		TestNotEqual(FString::Printf(TEXT("%s can be read"), GPixelFormats[Format].Name), GetImageFormat(Format), ERawImageFormat::Invalid);
	}
	for (const EPixelFormat Format : {PF_DXT1, PF_DepthStencil, PF_Unknown})
	{
		TestEqual(FString::Printf(TEXT("%s cannot be read"), GPixelFormats[Format].Name), GetImageFormat(Format), ERawImageFormat::Invalid);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksConvertRowsTest, "System.Engine.Rendering.TextureReadbacks.ConvertRows", TextureReadbacksTests::PureFlags)
bool FTextureReadbacksConvertRowsTest::RunTest(const FString&)
{
	using namespace UE::TextureReadbacks;

	// A 3x2 image in staging rows 5 pixels apart: the padding must not leak into the image.
	constexpr int32 Pitch = 5;
	TArray<FColor> Staging;
	Staging.Init(FColor(255, 0, 255, 255), Pitch * 2);
	for (int32 Y = 0; Y < 2; ++Y)
	{
		for (int32 X = 0; X < 3; ++X)
		{
			Staging[Y * Pitch + X] = FColor(uint8(10 * X), uint8(20 * Y), 7, 255);
		}
	}
	FImage Image;
	if (TestTrue(TEXT("B8G8R8A8 converts"), ConvertRows(Image, Staging.GetData(), Pitch, FIntPoint(3, 2), PF_B8G8R8A8, EGammaSpace::sRGB)))
	{
		TestEqual(TEXT("width"), Image.SizeX, 3);
		TestEqual(TEXT("height"), Image.SizeY, 2);
		TestEqual(TEXT("gamma"), Image.GammaSpace, EGammaSpace::sRGB);
		const TArrayView64<const FColor> Pixels = Image.AsBGRA8();
		TestEqual(TEXT("pixel count"), Pixels.Num(), int64(6));
		for (int32 Y = 0; Y < 2; ++Y)
		{
			for (int32 X = 0; X < 3; ++X)
			{
				TestEqual(*FString::Printf(TEXT("pixel %d,%d"), X, Y), Pixels[Y * 3 + X], Staging[Y * Pitch + X]);
			}
		}
	}

	// Half floats are copied through unchanged.
	TArray<FFloat16> Halves;
	for (int32 I = 0; I < 4 * 4 * 2; ++I)
	{
		Halves.Add(FFloat16(float(I) / 8.f));
	}
	FImage HalfImage;
	if (TestTrue(TEXT("FloatRGBA converts"), ConvertRows(HalfImage, Halves.GetData(), 4, FIntPoint(2, 2), PF_FloatRGBA, EGammaSpace::sRGB)))
	{
		TestEqual(TEXT("a format that takes no gamma stays linear"), HalfImage.GammaSpace, EGammaSpace::Linear);
		TestEqual(TEXT("FloatRGBA format"), HalfImage.Format, GetImageFormat(PF_FloatRGBA));
		const FFloat16* Raw = reinterpret_cast<const FFloat16*>(HalfImage.RawData.GetData());
		TestEqual(TEXT("first row first pixel"), Raw[0].GetFloat(), Halves[0].GetFloat());
		TestEqual(TEXT("second row first pixel skips the padding"), Raw[2 * 4].GetFloat(), Halves[4 * 4].GetFloat());
	}

	FImage Unsupported;
	uint8 Block[16] = {};
	TestFalse(TEXT("compressed format is refused"), ConvertRows(Unsupported, Block, 4, FIntPoint(4, 4), PF_DXT1, EGammaSpace::Linear));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksLeaseTest, "System.Engine.Rendering.TextureReadbacks.Lease", TextureReadbacksTests::PureFlags)
bool FTextureReadbacksLeaseTest::RunTest(const FString&)
{
	using namespace UE::TextureReadbacks;
	const int64 Baseline = GetLeasedBytes();

	{
		TSharedPtr<void, ESPMode::ThreadSafe> Lease = TryTakeLease(100, Baseline + 1000);
		TestTrue(TEXT("a lease within the limit is granted"), Lease.IsValid());
		TestEqual(TEXT("it is counted"), GetLeasedBytes(), Baseline + 100);

		TestFalse(TEXT("a lease over the limit is refused while one is held"), TryTakeLease(2000, Baseline + 1000).IsValid());
		TestEqual(TEXT("a refusal takes nothing"), GetLeasedBytes(), Baseline + 100);

		TSharedPtr<void, ESPMode::ThreadSafe> Second = TryTakeLease(800, Baseline + 1000);
		TestTrue(TEXT("a lease that fills the limit is granted"), Second.IsValid());
		Second.Reset();
		TestEqual(TEXT("destroying a lease gives it back"), GetLeasedBytes(), Baseline + 100);
	}
	TestEqual(TEXT("all given back"), GetLeasedBytes(), Baseline);

	if (Baseline == 0)
	{
		TSharedPtr<void, ESPMode::ThreadSafe> Alone = TryTakeLease(5000, 10);
		TestTrue(TEXT("a lone request over the limit still runs"), Alone.IsValid());
		TestFalse(TEXT("but nothing joins it"), TryTakeLease(1, 10).IsValid());
	}
	TestEqual(TEXT("all given back after the lone request"), GetLeasedBytes(), Baseline);

	ParallelFor(256, [](int32)
	{
		TSharedPtr<void, ESPMode::ThreadSafe> Lease = TryTakeLease(1, MAX_int64);
		check(Lease.IsValid());
	});
	TestEqual(TEXT("concurrent leases balance"), GetLeasedBytes(), Baseline);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksRenderTargetTest, "System.Engine.Rendering.TextureReadbacks.RenderTarget", TextureReadbacksTests::GpuFlags)
bool FTextureReadbacksRenderTargetTest::RunTest(const FString&)
{
	using namespace TextureReadbacksTests;
	if (!CanUseRHI())
	{
		AddInfo(TEXT("Skipped: no rendering RHI."));
		return true;
	}

	// 70 is not a multiple of anything a staging row pitch is aligned to.
	TStrongObjectPtr<UTextureRenderTarget2D> Target = MakeTarget(70, 20, FLinearColor::Red);

	TFuture<FImageUtils::FReadbackResult> Future = FImageUtils::GetRenderTargetImageAsync(Target.Get());
	FImageUtils::FReadbackResult Result = MakeError(FString());
	if (!TestTrue(TEXT("the readback completes"), WaitFor(Future, Result)) || !TestTrue(TEXT("the readback succeeds"), Result.HasValue()))
	{
		return false;
	}
	const FImage& Image = Result.GetValue().Image;
	TestEqual(TEXT("width"), Image.SizeX, 70);
	TestEqual(TEXT("height"), Image.SizeY, 20);
	const TArrayView64<const FColor> Pixels = Image.AsBGRA8();
	bool bAllRed = Pixels.Num() == 70 * 20;
	for (const FColor& Pixel : Pixels)
	{
		bAllRed &= Pixel == FColor(255, 0, 0, 255);
	}
	TestTrue(TEXT("every pixel is the clear color"), bAllRed);

	// A region reads just that part.
	Result = MakeError(FString());
	Future = FImageUtils::GetRenderTargetImageAsync(Target.Get(), FIntRect(10, 5, 40, 15));
	if (TestTrue(TEXT("the region readback completes"), WaitFor(Future, Result)) && TestTrue(TEXT("the region readback succeeds"), Result.HasValue()))
	{
		TestEqual(TEXT("region width"), Result.GetValue().Image.SizeX, 30);
		TestEqual(TEXT("region height"), Result.GetValue().Image.SizeY, 10);
		bool bRegionRed = true;
		for (const FColor& Pixel : Result.GetValue().Image.AsBGRA8())
		{
			bRegionRed &= Pixel == FColor(255, 0, 0, 255);
		}
		TestTrue(TEXT("region pixels are the clear color"), bRegionRed);
	}

	Result = MakeError(FString());
	Future = FImageUtils::GetRenderTargetImageAsync(Target.Get(), FIntRect(100, 100, 120, 120));
	if (TestTrue(TEXT("the outside readback completes"), WaitFor(Future, Result)))
	{
		TestTrue(TEXT("a region outside the texture fails"), Result.HasError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksExportTest, "System.Engine.Rendering.TextureReadbacks.Export", TextureReadbacksTests::GpuFlags)
bool FTextureReadbacksExportTest::RunTest(const FString&)
{
	using namespace TextureReadbacksTests;
	if (!CanUseRHI())
	{
		AddInfo(TEXT("Skipped: no rendering RHI."));
		return true;
	}

	TStrongObjectPtr<UTextureRenderTarget2D> Target = MakeTarget(70, 20, FLinearColor::Green);
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Temp") / TEXT("TextureReadbacksExportTest"));
	ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Directory, false, true); };

	UKismetRenderingLibrary::ExportRenderTarget(GetTransientPackage(), Target.Get(), Directory, TEXT("Sync.png"));
	TStrongObjectPtr<UAsyncFunctionResultString> Async(UKismetRenderingLibrary::ExportRenderTargetAsync(GetTransientPackage(), Target.Get(), Directory, TEXT("Async.png")));
	// The result completes on the game thread, so it has to be pumped while waiting.
	for (int32 Tries = 0; !Async->bIsComplete && Tries < 1500; ++Tries)
	{
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		FPlatformProcess::Sleep(0.01f);
	}
	if (!TestTrue(TEXT("the export completes"), Async->bIsComplete) || !TestTrue(TEXT("the export succeeds"), Async->Error.IsEmpty()))
	{
		return false;
	}
	TestTrue(TEXT("the result names the file written"), FPaths::FileExists(Async->Value));

	TArray<uint8> SyncBytes, AsyncBytes;
	if (TestTrue(TEXT("the sync file was written"), FFileHelper::LoadFileToArray(SyncBytes, *(Directory / TEXT("Sync.png")))) && TestTrue(TEXT("the async file was written"), FFileHelper::LoadFileToArray(AsyncBytes, *(Directory / TEXT("Async.png")))))
	{
		TestTrue(TEXT("both exports write the same bytes"), SyncBytes == AsyncBytes);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FTextureReadbacksMemoryLimitTest, "System.Engine.Rendering.TextureReadbacks.MemoryLimit", TextureReadbacksTests::GpuFlags)
bool FTextureReadbacksMemoryLimitTest::RunTest(const FString&)
{
	using namespace TextureReadbacksTests;
	if (!CanUseRHI())
	{
		AddInfo(TEXT("Skipped: no rendering RHI."));
		return true;
	}
	IConsoleVariable* const Limit = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RenderTargetReadback.MaxMemoryMB"));
	if (!TestNotNull(TEXT("the limit cvar exists"), Limit))
	{
		return false;
	}
	const int32 Original = Limit->GetInt();
	const uint32 OriginalPriority = Limit->GetFlags() & ECVF_SetByMask;
	ON_SCOPE_EXIT { Limit->Set(Original, EConsoleVariableFlags(OriginalPriority)); };
	Limit->Set(1, ECVF_SetByCode);

	// A read of 512x512 BGRA8 takes more than the 1 MB limit, and so only runs alone.
	TStrongObjectPtr<UTextureRenderTarget2D> Target = MakeTarget(512, 512, FLinearColor::Green);

	TFuture<FImageUtils::FReadbackResult> First = FImageUtils::GetRenderTargetImageAsync(Target.Get());
	FImageUtils::FReadbackResult FirstResult = MakeError(FString());
	if (!TestTrue(TEXT("the first completes"), WaitFor(First, FirstResult)) || !TestTrue(TEXT("the first succeeds"), FirstResult.HasValue()))
	{
		return false;
	}

	{
		TFuture<FImageUtils::FReadbackResult> Second = FImageUtils::GetRenderTargetImageAsync(Target.Get());
		FImageUtils::FReadbackResult SecondResult = MakeError(FString());
		if (TestTrue(TEXT("the second completes"), WaitFor(Second, SecondResult)) && TestTrue(TEXT("the second is refused while the first is held"), SecondResult.HasError()))
		{
			TestTrue(TEXT("the error names the limit"), SecondResult.GetError().Contains(TEXT("MaxMemoryMB")));
		}
	}

	FirstResult = MakeError(FString());
	{
		TFuture<FImageUtils::FReadbackResult> Third = FImageUtils::GetRenderTargetImageAsync(Target.Get());
		FImageUtils::FReadbackResult ThirdResult = MakeError(FString());
		if (TestTrue(TEXT("the third completes"), WaitFor(Third, ThirdResult)))
		{
			TestTrue(TEXT("the third succeeds once the first is released"), ThirdResult.HasValue());
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
