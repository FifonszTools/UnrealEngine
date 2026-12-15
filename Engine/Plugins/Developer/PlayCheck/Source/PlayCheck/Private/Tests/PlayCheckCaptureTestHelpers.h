// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/AutomationTest.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "HAL/Event.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Slate/SceneViewport.h"
#include "Tasks/Task.h"
#include "UObject/StrongObjectPtr.h"
#include "PlayCheckBurstManager.h"
#include "PlayCheckCaptureTypes.h"
#include "PlayCheckFrameSource.h"
#include "PlayCheckModule.h"
#include "PlayCheckSceneSnapshot.h"

#if WITH_DEV_AUTOMATION_TESTS

// What the capture tests share: frames whose pixels spell their number, and runs filmed from them with no viewport.
namespace PlayCheckCaptureTestHelpers
{
	constexpr int32 Width = 320;
	constexpr int32 Height = 180;
	// H.264 4:2:0 with a limited-range round trip moves a flat colour by a few code values per channel.
	constexpr int32 ColourTolerance = 12;

	// A frame is three horizontal bands of grey spelling its number in base 5, so the pixels of a decoded frame say
	// which frame it is and a decoder handing back a neighbour fails. Grey carries no chroma.
	constexpr int32 DigitBase = 5;
	constexpr int32 GreyStep = 45;
	constexpr int32 FirstGrey = 30;
	static_assert(GreyStep > 2 * ColourTolerance, "neighbouring greys must be told apart");

	// The most frames three digits number.
	constexpr int32 MaxNumberedFrames = DigitBase * DigitBase * DigitBase;

	inline void FillNumberedFrame(const int32 FrameIndex, const FIntPoint Size, TArray<FColor>& OutPixels)
	{
		check(FrameIndex >= 0 && FrameIndex < MaxNumberedFrames);
		OutPixels.SetNumUninitialized(Size.X * Size.Y);
		const int32 Digits[3] = { FrameIndex % DigitBase, (FrameIndex / DigitBase) % DigitBase, FrameIndex / (DigitBase * DigitBase) };
		for (int32 Row = 0; Row < Size.Y; ++Row)
		{
			const uint8 Grey = static_cast<uint8>(FirstGrey + Digits[Row * 3 / Size.Y] * GreyStep);
			for (int32 Column = 0; Column < Size.X; ++Column)
			{
				OutPixels[Row * Size.X + Column] = FColor(Grey, Grey, Grey, 255);
			}
		}
	}

	// The frame number a numbered frame's pixels spell, read at the right of each band (clear of a label at the left);
	// INDEX_NONE when a band is no digit's grey.
	inline int32 ReadFrameNumber(const TArray<FColor>& Pixels, const int32 ImageWidth, const int32 OriginX, const int32 OriginY, const int32 TileWidth, const int32 TileHeight)
	{
		int32 Number = 0;
		int32 Place = 1;
		for (int32 Band = 0; Band < 3; ++Band)
		{
			const FColor& Pixel = Pixels[(OriginY + TileHeight * (2 * Band + 1) / 6) * ImageWidth + OriginX + TileWidth * 3 / 4];
			const int32 Digit = FMath::RoundToInt(static_cast<float>(Pixel.G - FirstGrey) / GreyStep);
			if (Digit < 0 || Digit >= DigitBase || FMath::Abs(Pixel.G - (FirstGrey + Digit * GreyStep)) > ColourTolerance
				|| FMath::Abs(Pixel.R - Pixel.G) > ColourTolerance || FMath::Abs(Pixel.B - Pixel.G) > ColourTolerance)
			{
				return INDEX_NONE;
			}
			Number += Digit * Place;
			Place *= DigitBase;
		}
		return Number;
	}

	inline int32 ReadFrameNumber(const TArray<FColor>& Pixels, const FIntPoint Size = FIntPoint(Width, Height))
	{
		return Pixels.Num() == Size.X * Size.Y ? ReadFrameNumber(Pixels, Size.X, 0, 0, Size.X, Size.Y) : INDEX_NONE;
	}

	// Why a test that needs Media Foundation checked nothing on a machine without it.
	const TCHAR* const SkippedWithoutMediaFoundation = TEXT("skipped, nothing was checked: Media Foundation is not installed on this machine");

	// Runs Work on a worker, where COM is the multithreaded apartment the decoder wants, and waits through an event so
	// the wait cannot run it inline here; inline when there are no worker threads.
	template <typename ResultType>
	ResultType RunOnWorker(TUniqueFunction<ResultType()> Work)
	{
		if (!FPlatformProcess::SupportsMultithreading())
		{
			return Work();
		}
		const FSharedEventRef Finished;
		UE::Tasks::TTask<ResultType> Task = UE::Tasks::Launch(UE_SOURCE_LOCATION,
			[Work = MoveTemp(Work), Finished]() mutable
			{
				ResultType Result = Work();
				Finished->Trigger();
				return Result;
			},
			UE::Tasks::ETaskPriority::BackgroundNormal);
		Finished->Wait();
		return Task.GetResult();
	}

	// What reading Frames from the mp4 at Mp4Path, in that order, handed back.
	struct FReadFrames
	{
		FString OpenError;
		int32 FrameCount = 0;
		FIntPoint FrameSize = FIntPoint::ZeroValue;
		TArray<double> FrameTimes;
		// Per read: the number the pixels spell, or the error.
		TArray<int32> Numbers;
		TArray<FString> Errors;
		FPlayCheckFrameSourceStats Stats;
	};

	inline FReadFrames ReadFramesOnWorker(const FString& Mp4Path, const TArray<int32>& Frames, const FIntPoint PictureSize = FIntPoint::ZeroValue)
	{
		return RunOnWorker<FReadFrames>([Mp4Path, Frames, PictureSize]()
		{
			FReadFrames Read;
			FString Note;
			const TUniquePtr<IPlayCheckFrameSource> Source = OpenPlayCheckMp4FrameSource(Mp4Path, TArray<TSharedPtr<FJsonObject>>(), PictureSize, Note, Read.OpenError);
			if (!Source.IsValid())
			{
				return Read;
			}
			Read.FrameCount = Source->GetFrames().Num();
			Read.FrameSize = Source->GetFrameSize();
			for (const FPlayCheckSourceFrame& Frame : Source->GetFrames())
			{
				Read.FrameTimes.Add(Frame.TimeSeconds);
			}
			TArray<FColor> Pixels;
			for (const int32 Frame : Frames)
			{
				FString Error;
				Read.Numbers.Add(Source->ReadFrame(Frame, Pixels, Error) ? ReadFrameNumber(Pixels, Read.FrameSize) : INDEX_NONE);
				Read.Errors.Add(Error);
			}
			Read.Stats = Source->GetStats();
			return Read;
		});
	}

	inline bool LoadPng(const FString& Path, TArray<FColor>& OutPixels, FIntPoint& OutSize)
	{
		IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName("ImageWrapper"));
		TArray<uint8> Bytes;
		const TSharedPtr<IImageWrapper> Reader = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
		if (!FFileHelper::LoadFileToArray(Bytes, *Path) || !Reader.IsValid() || !Reader->SetCompressed(Bytes.GetData(), Bytes.Num()))
		{
			return false;
		}
		OutSize = FIntPoint(static_cast<int32>(Reader->GetWidth()), static_cast<int32>(Reader->GetHeight()));
		OutPixels.SetNumUninitialized(OutSize.X * OutSize.Y);
		return Reader->GetRaw(ERGBFormat::BGRA, 8, TArrayView64<uint8>(reinterpret_cast<uint8*>(OutPixels.GetData()), static_cast<int64>(OutPixels.Num()) * 4));
	}

	inline TSharedPtr<FJsonObject> LoadJson(const FString& Path)
	{
		FString Text;
		TSharedPtr<FJsonObject> Root;
		if (FFileHelper::LoadFileToString(Text, *Path))
		{
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root);
		}
		return Root;
	}

	// Every file under Directory, relative to it, sorted.
	inline TArray<FString> ListFiles(const FString& Directory)
	{
		TArray<FString> Paths;
		IFileManager::Get().FindFilesRecursive(Paths, *Directory, TEXT("*"), /*Files=*/true, /*Directories=*/false);
		for (FString& Path : Paths)
		{
			FPaths::MakePathRelativeTo(Path, *(Directory / TEXT("")));
		}
		Paths.Sort();
		return Paths;
	}

	inline TArray<FString> ListFramePngs(const FString& Directory)
	{
		return ListFiles(Directory).FilterByPredicate([](const FString& Path) { return Path.Contains(TEXT("_frame_")) && Path.EndsWith(TEXT(".png")); });
	}

	// A transient Game world registered as a world context, which a capture then films: with no game viewport, or as
	// player Player of a play session, with a viewport that never draws.
	class FScopedTestGameWorld
	{
	public:
		explicit FScopedTestGameWorld(const int32 Player = INDEX_NONE)
		{
			check(GEngine);
			World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
			check(World);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			if (Player != INDEX_NONE)
			{
				WorldContext.PIEInstance = Player;
				ViewportClient.Reset(NewObject<UGameViewportClient>(GEngine));
				Viewport = FSceneViewport::Create(TStrongPtrVariant<FViewportClient>(ViewportClient.Get()), nullptr);
				Viewport->SetInitialSize(FIntPoint(FPlayCheckBurstOptions::DefaultResolutionX, FPlayCheckBurstOptions::DefaultResolutionY));
				ViewportClient->Viewport = Viewport.Get();
				WorldContext.GameViewport = ViewportClient.Get();
			}
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
		}

		~FScopedTestGameWorld()
		{
			World->EndPlay(EEndPlayReason::Quit);
			if (ViewportClient.IsValid())
			{
				GEngine->GetWorldContextFromWorldChecked(World).GameViewport = nullptr;
				ViewportClient->Viewport = nullptr;
			}
			// The viewport holds its client, so it goes first.
			Viewport.Reset();
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(/*bInformEngineOfWorld=*/false);
		}

		UWorld* Get() const { return World; }

	private:
		UWorld* World = nullptr;
		TStrongObjectPtr<UGameViewportClient> ViewportClient;
		TSharedPtr<FSceneViewport> Viewport;
	};

	// Holds an integer console variable at Value until it goes out of scope, at the priority it already has; nothing in
	// a build without the variable.
	class FScopedConsoleVariable
	{
	public:
		FScopedConsoleVariable(const TCHAR* const Name, const int32 Value)
			: Variable(IConsoleManager::Get().FindConsoleVariable(Name))
			, ValueBefore(Variable != nullptr ? Variable->GetInt() : 0)
		{
			Set(Value);
		}

		~FScopedConsoleVariable()
		{
			Set(ValueBefore);
		}

	private:
		void Set(const int32 Value) const
		{
			if (Variable != nullptr)
			{
				Variable->SetWithCurrentPriority(Value);
			}
		}

		IConsoleVariable* const Variable;
		const int32 ValueBefore;
	};

	// What a Fixed run of numbered frames left.
	struct FFilmedRun
	{
		FPlayCheckBurstResult Result;
		// The filmed player's folder and its manifest.
		FString Directory;
		TSharedPtr<FJsonObject> Manifest;
		// The frame PNGs under the run's tag once every frame had been delivered, before the run was asked to end.
		TArray<FString> FramePngsWhileFilming;

		FString FrameName(const int32 Frame) const { return FString::Printf(TEXT("%s_%s_frame_%04d.png"), *Result.Tag, *Result.RunTimestamp, Frame); }
		FString Mp4Path() const { return Directory / (Result.Tag + TEXT(".mp4")); }
	};

	// What a run FilmNumberedRun films changes from a Fixed one at 30 a second on the PNG path.
	struct FRunSpec
	{
		// capture.GpuRecorder, and the milliseconds its encoder sleeps over each frame.
		bool bRecorder = false;
		int32 EncodeDelayMs = 0;
		bool bFixed = true;
		int32 FixedFps = 30;
		int32 Every = 1;
		int32 PlaybackFps = 0;
		// The deprecated setting, as a caller's settings give it.
		EPlayCheckCaptureStills Stills = EPlayCheckCaptureStills::None;
		// The players filmed, each a world with a viewport of its own; empty films one world with none.
		TArray<int32> Players;
		// Seconds slept before the tick that may make frame N due.
		TFunction<double(int32 Frame)> SleepBeforeFrame;
	};

	// Films FrameCount numbered frames of Size as a Fixed run on a manager of the test's own, in a world with no viewport,
	// each frame arriving as its viewport's draw would deliver it; then the run's own pipeline writes its mp4 and manifest.
	// With Spec.Players every one of them is delivered each frame, and OutRun's folder and manifest are the run's own.
	// BeforeEnd, when given, runs with the folder the frames are in once they are all on their way to disk.
	inline bool FilmNumberedRun(FAutomationTestBase& Test, const FString& Tag, const FIntPoint Size, const int32 FrameCount,
		const TFunction<void(const FString& Directory)>& BeforeEnd, FFilmedRun& OutRun, const FRunSpec& Spec = FRunSpec())
	{
		if (!FPlayCheckModule::Get().IsIdle() || UE::PlayCheckScene::GetPlayWorld() != nullptr)
		{
			Test.AddError(TEXT("a capture is in flight or a play session is open -- run this with neither"));
			return false;
		}
		const FString TagDirectory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Capture") / Tag);
		IFileManager::Get().DeleteDirectory(*TagDirectory, /*RequireExists=*/false, /*Tree=*/true);
		const FScopedConsoleVariable Recorder(TEXT("capture.GpuRecorder"), Spec.bRecorder ? 1 : 0);
		const auto EncodeDelay = MakeShared<std::atomic<int32>>(Spec.EncodeDelayMs);
		TArray<TUniquePtr<FScopedTestGameWorld>> TestWorlds;
		for (const int32 Player : Spec.Players.IsEmpty() ? TArray<int32>({ INDEX_NONE }) : Spec.Players)
		{
			TestWorlds.Add(MakeUnique<FScopedTestGameWorld>(Player));
		}

		// Through the settings layer, where Stills is read and goes no further.
		FPlayCheckCaptureOptions Settings;
		Settings.Stills = Spec.Stills;
		FPlayCheckBurstOptions Options;
		FString Error;
		Settings.ToBurstOptions(Options, Error);
		Options.bFixedTimestep = Spec.bFixed;
		Options.FixedFps = Spec.FixedFps;
		Options.IntervalRenderFrames = Spec.Every;
		Options.PlaybackFpsRequested = Spec.PlaybackFps;
		Options.bSettleLighting = false;
		Options.Players = Spec.Players;
		if (!Spec.Players.IsEmpty())
		{
			// Each viewport is filmed at its own size.
			Options.Resolution = FIntPoint::ZeroValue;
		}
		// Nothing drawn over the frames: their pixels spell their numbers.
		Options.bInputBurnIn = false;
		FPlayCheckBurstManager Manager;
		const uint64 Token = Manager.Begin(Tag, Options, Error);
		if (!Test.TestNotEqual(FString::Printf(TEXT("%s: the run begins (%s)"), *Tag, *Error), Token, uint64(0)))
		{
			return false;
		}
		const double DeadlineSeconds = FPlatformTime::Seconds() + 120.0;
		int32 Delivered = 0;
		while (Delivered < FrameCount && FPlatformTime::Seconds() < DeadlineSeconds)
		{
			if (Spec.SleepBeforeFrame)
			{
				FPlatformProcess::Sleep(static_cast<float>(Spec.SleepBeforeFrame(Delivered)));
			}
			Manager.Tick(1.0f / 60.0f);
			Delivered += Manager.DeliverDueFramesForTest(Size, [&Delivered, Size](const FString&, TArray<FColor>& OutPixels)
			{
				FillNumberedFrame(Delivered, Size, OutPixels);
			}, EncodeDelay) / TestWorlds.Num();
		}
		// End the artificial push stall before finalization. An encoder stalled throughout Stop
		// exercises the recorder's separate shutdown deadline and can lose already accepted frames.
		EncodeDelay->store(0);
		Test.TestEqual(FString::Printf(TEXT("%s: frames delivered"), *Tag), Delivered, FrameCount);
		OutRun.FramePngsWhileFilming = ListFramePngs(TagDirectory);
		Test.TestTrue(FString::Printf(TEXT("%s: the end is taken"), *Tag), Manager.RequestEnd(Token));
		TArray<FString> FirstFrame;
		while (BeforeEnd && FirstFrame.IsEmpty() && FPlatformTime::Seconds() < DeadlineSeconds)
		{
			IFileManager::Get().FindFilesRecursive(FirstFrame, *TagDirectory, TEXT("*_frame_0000.png"), /*Files=*/true, /*Directories=*/false);
			FPlatformProcess::Sleep(0.002f);
		}
		if (!FirstFrame.IsEmpty())
		{
			BeforeEnd(FPaths::GetPath(FirstFrame[0]));
		}
		while (!Manager.HasResult(Token) && FPlatformTime::Seconds() < DeadlineSeconds)
		{
			Manager.Tick(1.0f / 60.0f);
			FPlatformProcess::Sleep(0.002f);
		}
		if (!Manager.HasResult(Token))
		{
			Test.AddError(FString::Printf(TEXT("%s: the run did not finish in time -- aborting it"), *Tag));
			Manager.AbortForShutdown();
		}
		if (!Test.TestTrue(FString::Printf(TEXT("%s: the run's result is served"), *Tag), Manager.TryConsumeResult(Token, OutRun.Result)))
		{
			return false;
		}
		OutRun.Directory = FPaths::GetPath(OutRun.Result.ManifestPath);
		OutRun.Manifest = LoadJson(OutRun.Result.ManifestPath);
		return Test.TestTrue(FString::Printf(TEXT("%s: the manifest reads back (%s)"), *Tag, *OutRun.Result.ManifestPath), OutRun.Manifest.IsValid());
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
