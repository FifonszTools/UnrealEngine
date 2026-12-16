// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IMediaOptions.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "ImgMediaGlobalCache.h"
#include "ImgMediaPrivate.h"
#include "ImgMediaSettings.h"
#include "ImgMediaSource.h"
#include "Loader/ImgMediaLoader.h"
#include "Loader/ImgMediaLoaderUtils.h"
#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "Misc/FileHelper.h"
#include "Misc/FrameRate.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/Timespan.h"
#include "Readers/IImgMediaReader.h"
#include "Scheduler/ImgMediaScheduler.h"
#include "Templates/SharedPointer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::ImgMediaTests::LoaderCache
{
	/** A folder under the automation transient folder that is deleted with everything in it when the scope ends. */
	class FScopedTestFolder
	{
	public:
		explicit FScopedTestFolder(const TCHAR* InName)
			: Path(FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("ImgMediaLoaderCache"), InName, FGuid::NewGuid().ToString())))
		{
			IFileManager::Get().MakeDirectory(*Path, true);
		}

		~FScopedTestFolder()
		{
			IFileManager::Get().DeleteDirectory(*Path, false, true);
		}

		/** Writes a 2x2 image in the format given by the file extension, and returns true when it was written. */
		bool WriteImage(const FString& InFileName) const
		{
			FImage Image(2, 2, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
			TArrayView64<FColor> Pixels = Image.AsBGRA8();
			for (FColor& Pixel : Pixels)
			{
				Pixel = FColor(10, 20, 30, 255);
			}
			return FImageUtils::SaveImageByExtension(*FPaths::Combine(Path, InFileName), Image);
		}

		/** Writes a small file that is not an image. */
		bool WriteText(const FString& InFileName) const
		{
			return FFileHelper::SaveStringToFile(TEXT("not an image"), *FPaths::Combine(Path, InFileName));
		}

		bool MakeSubfolder(const FString& InName) const
		{
			return IFileManager::Get().MakeDirectory(*FPaths::Combine(Path, InName), true);
		}

		FString Path;
	};

	/** A loader with its own scheduler and global cache; the scheduler has no worker threads, so no frame is read. */
	struct FLoaderRig
	{
		explicit FLoaderRig(bool bInFillGaps)
			: Scheduler(MakeShared<FImgMediaScheduler, ESPMode::ThreadSafe>())
			, GlobalCache(MakeShared<FImgMediaGlobalCache, ESPMode::ThreadSafe>())
		{
			GlobalCache->Initialize();
			Loader = MakeShared<FImgMediaLoader, ESPMode::ThreadSafe>(Scheduler, GlobalCache, nullptr, bInFillGaps, FString(), FImgMediaLoaderSmartCacheSettings(false, 0.0f));
		}

		~FLoaderRig()
		{
			Scheduler->UnregisterLoader(Loader.ToSharedRef());
			Scheduler->Shutdown();
			Loader.Reset();
			// The editor build sets up its folder watcher from a game thread task that holds the raw cache pointer.
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			GlobalCache->Shutdown();
		}

		/** Initializes the loader the way a sequencer player does, which skips the memory pool warm-up. */
		void Initialize(const FString& InPath, const FFrameRate& InFrameRateOverride = FFrameRate(0, 0))
		{
			Loader->Initialize(InPath, InFrameRateOverride, false, true);
		}

		/** The file names of the loaded image paths, an empty entry for a gap. */
		TArray<FString> GetFileNames() const
		{
			TArray<FString> Names;
			for (int32 Index = 0; Index < Loader->GetNumImages(); ++Index)
			{
				Names.Add(FPaths::GetCleanFilename(Loader->GetImagePath(Index)));
			}
			return Names;
		}

		TSharedRef<FImgMediaScheduler, ESPMode::ThreadSafe> Scheduler;
		TSharedRef<FImgMediaGlobalCache, ESPMode::ThreadSafe> GlobalCache;
		TSharedPtr<FImgMediaLoader, ESPMode::ThreadSafe> Loader;
	};

	/** Sets the global cache size in the image media settings for the scope, then restores it. */
	class FScopedGlobalCacheSize
	{
	public:
		explicit FScopedGlobalCacheSize(uint64 InBytes)
			: Settings(GetMutableDefault<UImgMediaSettings>())
			, SavedSizeGB(Settings->GlobalCacheSizeGB)
		{
			Set(InBytes);
		}

		~FScopedGlobalCacheSize()
		{
			Settings->GlobalCacheSizeGB = SavedSizeGB;
		}

		/** Byte counts that are a multiple of 1024 are exact in the float setting. */
		void Set(uint64 InBytes)
		{
			Settings->GlobalCacheSizeGB = static_cast<float>(static_cast<double>(InBytes) / (1024.0 * 1024.0 * 1024.0));
		}

		UImgMediaSettings* Settings;
		float SavedSizeGB;
	};

	/** A frame that reports the given uncompressed size and holds no pixels. */
	TSharedPtr<FImgMediaFrame, ESPMode::ThreadSafe> MakeFrame(SIZE_T InSize)
	{
		TSharedPtr<FImgMediaFrame, ESPMode::ThreadSafe> Frame = MakeShared<FImgMediaFrame, ESPMode::ThreadSafe>();
		FImgMediaFrameInfo Info;
		Info.UncompressedSize = InSize;
		Info.Dim = FIntPoint(2, 2);
		Frame->SetInfo(Info);
		return Frame;
	}

	/** A global cache with its own size limit; sequences live in a folder that exists, for the editor file watcher. */
	struct FCacheRig
	{
		FCacheRig(uint64 InMaxBytes)
			: Folder(TEXT("Cache"))
			, CacheSize(InMaxBytes)
			, Cache(MakeShared<FImgMediaGlobalCache, ESPMode::ThreadSafe>())
		{
			Cache->Initialize();
		}

		~FCacheRig()
		{
			// The editor build sets up its folder watcher from a game thread task that holds the raw cache pointer.
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			Cache->Shutdown();
		}

		FName Sequence(const TCHAR* InName) const
		{
			Folder.MakeSubfolder(InName);
			return FName(*(FPaths::Combine(Folder.Path, InName) + TEXT("/")));
		}

		void Add(const FName& InSequence, int32 InIndex, SIZE_T InSize)
		{
			Cache->AddFrame(FString::Printf(TEXT("%s%04d.png"), *InSequence.ToString(), InIndex), InSequence, InIndex, MakeFrame(InSize));
		}

		TArray<int32> Indices(const FName& InSequence) const
		{
			TArray<int32> Result;
			Cache->GetIndices(InSequence, Result);
			return Result;
		}

		FScopedTestFolder Folder;
		FScopedGlobalCacheSize CacheSize;
		TSharedRef<FImgMediaGlobalCache, ESPMode::ThreadSafe> Cache;
	};

	FString JoinIndices(const TArray<int32>& InIndices)
	{
		return FString::JoinBy(InIndices, TEXT(","), [](int32 Index) { return FString::FromInt(Index); });
	}

	FString JoinNames(const TArray<FString>& InNames)
	{
		return FString::Join(InNames, TEXT(","));
	}
}

using namespace UE::ImgMediaTests::LoaderCache;

constexpr EAutomationTestFlags ImgMediaLoaderCacheTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderNumericFrameOrderTest, "Media.ImgMedia.Contract.Loader.FramesAreOrderedByNumberNotByName", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderNumericFrameOrderTest::RunTest(const FString& Parameters)
{
	// Unpadded frame numbers sort wrongly as text (1, 10, 2); the loader must order frames by the number in the name.
	FScopedTestFolder Folder(TEXT("Order"));
	for (const TCHAR* Name : { TEXT("shot_10.png"), TEXT("shot_2.png"), TEXT("shot_1.png"), TEXT("shot_9.png") })
	{
		if (!TestTrue(FString::Printf(TEXT("Writes %s"), Name), Folder.WriteImage(Name)))
		{
			return false;
		}
	}

	FLoaderRig Rig(false);
	Rig.Initialize(Folder.Path);

	TestTrue(TEXT("The loader is initialized"), Rig.Loader->IsInitialized());
	TestEqual(TEXT("Every image is a frame"), Rig.Loader->GetNumImages(), 4);
	TestEqual(TEXT("Frames follow the number in the file name"), JoinNames(Rig.GetFileNames()), FString(TEXT("shot_1.png,shot_2.png,shot_9.png,shot_10.png")));
	TestEqual(TEXT("The dimensions come from the first image"), Rig.Loader->GetSequenceDim(), FIntPoint(2, 2));
	TestEqual(TEXT("A plain image has one mip level"), Rig.Loader->GetNumMipLevels(), 1);
	TestFalse(TEXT("A plain image has no tiles"), Rig.Loader->IsTiled());
	TestTrue(TEXT("The info text reports the frame count"), Rig.Loader->GetInfo().Contains(TEXT("Frames: 4")));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderGapFillTest, "Media.ImgMedia.Contract.Loader.GapsAreFilledOnlyWhenAsked", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderGapFillTest::RunTest(const FString& Parameters)
{
	// Frames 0, 1 and 4: with gap filling the two missing frames become blank entries so that frame 4 keeps its time.
	FScopedTestFolder Folder(TEXT("Gaps"));
	for (const TCHAR* Name : { TEXT("img.0000.png"), TEXT("img.0001.png"), TEXT("img.0004.png") })
	{
		if (!TestTrue(FString::Printf(TEXT("Writes %s"), Name), Folder.WriteImage(Name)))
		{
			return false;
		}
	}

	{
		FLoaderRig Rig(true);
		Rig.Initialize(Folder.Path, FFrameRate(10, 1));
		TestEqual(TEXT("With gap filling: frame count includes the gap"), Rig.Loader->GetNumImages(), 5);
		TestEqual(TEXT("With gap filling: the gap entries have no file"), JoinNames(Rig.GetFileNames()), FString(TEXT("img.0000.png,img.0001.png,,,img.0004.png")));
		TestEqual(TEXT("With gap filling: duration covers five frames at 10 fps"), Rig.Loader->GetSequenceDuration(), FTimespan::FromSeconds(0.5));
	}
	{
		FLoaderRig Rig(false);
		Rig.Initialize(Folder.Path, FFrameRate(10, 1));
		TestEqual(TEXT("Without gap filling: only the files are frames"), Rig.Loader->GetNumImages(), 3);
		TestEqual(TEXT("Without gap filling: frames are packed"), JoinNames(Rig.GetFileNames()), FString(TEXT("img.0000.png,img.0001.png,img.0004.png")));
	}
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderFileFilterTest, "Media.ImgMedia.Contract.Loader.SkipsOtherFilesAndPutsUnnumberedImagesLast", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderFileFilterTest::RunTest(const FString& Parameters)
{
	// A sequence folder often holds notes or sidecar files; only image files count, and images without a number go last.
	FScopedTestFolder Folder(TEXT("Filter"));
	bool bWritten = Folder.WriteImage(TEXT("frame_02.png"));
	bWritten &= Folder.WriteImage(TEXT("frame_01.png"));
	bWritten &= Folder.WriteImage(TEXT("poster.png"));
	bWritten &= Folder.WriteImage(TEXT("cover.png"));
	bWritten &= Folder.WriteText(TEXT("notes_03.txt"));
	bWritten &= Folder.WriteText(TEXT("frame_00.json"));
	if (!TestTrue(TEXT("Fixture files are written"), bWritten))
	{
		return false;
	}

	FLoaderRig Rig(false);
	Rig.Initialize(Folder.Path);
	TestEqual(TEXT("Numbered images in order, then unnumbered images by name"), JoinNames(Rig.GetFileNames()), FString(TEXT("frame_01.png,frame_02.png,cover.png,poster.png")));

	AddExpectedErrorPlain(TEXT("GetImagePath has wrong parameters"), EAutomationExpectedErrorFlags::Contains, 2);
	TestTrue(TEXT("A frame past the end has no path"), Rig.Loader->GetImagePath(4).IsEmpty());
	TestTrue(TEXT("A negative frame has no path"), Rig.Loader->GetImagePath(-1).IsEmpty());
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderFrameRateTest, "Media.ImgMedia.Contract.Loader.FrameRateOverrideSetsDurationAndFrameTimes", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderFrameRateTest::RunTest(const FString& Parameters)
{
	FScopedTestFolder Folder(TEXT("Rate"));
	for (int32 Index = 0; Index < 6; ++Index)
	{
		if (!TestTrue(TEXT("Writes a frame"), Folder.WriteImage(FString::Printf(TEXT("f%03d.png"), Index))))
		{
			return false;
		}
	}

	{
		// PNG files carry no frame rate, so the project default applies.
		FLoaderRig Rig(false);
		Rig.Initialize(Folder.Path);
		const FFrameRate DefaultRate = GetDefault<UImgMediaSettings>()->DefaultFrameRate;
		TestEqual(TEXT("Without override: the default frame rate applies"), Rig.Loader->GetSequenceFrameRate(), DefaultRate);
		TestEqual(TEXT("Without override: duration is six frames at the default rate"), Rig.Loader->GetSequenceDuration(), UE::ImgMediaLoaderUtils::GetFrameStartTime(6, DefaultRate));
	}
	{
		const FFrameRate Ntsc(30000, 1001);
		FLoaderRig Rig(false);
		Rig.Initialize(Folder.Path, Ntsc);
		TestEqual(TEXT("With override: the override is the frame rate"), Rig.Loader->GetSequenceFrameRate(), Ntsc);
		TestEqual(TEXT("With override: duration is the start of the frame after the last"), Rig.Loader->GetSequenceDuration(), UE::ImgMediaLoaderUtils::GetFrameStartTime(6, Ntsc));

		// The completed and pending ranges are made of whole frames, so each range edge is a frame start time.
		TRangeSet<FTimespan> Pending;
		Rig.Loader->GetPendingTimeRanges(Pending);
		TArray<TRange<FTimespan>> Ranges;
		Pending.GetRanges(Ranges);
		for (const TRange<FTimespan>& Range : Ranges)
		{
			const FTimespan Start = Range.GetLowerBoundValue();
			const uint32 Frame = UE::ImgMediaLoaderUtils::TimeToFrameNumber(Start, Ntsc);
			TestEqual(TEXT("A pending range starts on a frame start"), Start, UE::ImgMediaLoaderUtils::GetFrameStartTime(Frame, Ntsc));
			TestTrue(TEXT("A pending range ends inside the sequence"), Range.GetUpperBoundValue() <= Rig.Loader->GetSequenceDuration());
		}
	}
	{
		// A zero numerator is not a usable override and must not replace the default.
		FLoaderRig Rig(false);
		Rig.Initialize(Folder.Path, FFrameRate(0, 1));
		TestEqual(TEXT("A zero override is ignored"), Rig.Loader->GetSequenceFrameRate(), GetDefault<UImgMediaSettings>()->DefaultFrameRate);
	}
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderEmptyFolderTest, "Media.ImgMedia.Contract.Loader.FolderWithoutImagesLoadsNothing", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderEmptyFolderTest::RunTest(const FString& Parameters)
{
	FScopedTestFolder Folder(TEXT("Empty"));
	Folder.WriteText(TEXT("readme_01.txt"));

	AddExpectedErrorPlain(TEXT("does not contain any image files"), EAutomationExpectedErrorFlags::Contains, 2);

	FLoaderRig Rig(false);
	Rig.Initialize(Folder.Path, FFrameRate(24, 1));
	TestTrue(TEXT("The loader still reports initialized, so the player can fail the open"), Rig.Loader->IsInitialized());
	TestEqual(TEXT("No frames"), Rig.Loader->GetNumImages(), 0);
	TestEqual(TEXT("Zero duration"), Rig.Loader->GetSequenceDuration(), FTimespan::Zero());
	TestEqual(TEXT("No dimensions"), Rig.Loader->GetSequenceDim(), FIntPoint::ZeroValue);
	TestFalse(TEXT("No reader"), Rig.Loader->IsReaderValid());

	FLoaderRig MissingRig(false);
	MissingRig.Initialize(FPaths::Combine(Folder.Path, TEXT("DoesNotExist")), FFrameRate(24, 1));
	TestEqual(TEXT("A missing folder has no frames"), MissingRig.Loader->GetNumImages(), 0);
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaLoaderFrameMathTest, "Media.ImgMedia.Contract.Loader.FrameMathHoldsForLongSequencesAndNegativeTime", ImgMediaLoaderCacheTestFlags)
bool FImgMediaLoaderFrameMathTest::RunTest(const FString& Parameters)
{
	// Long sequences (hours of frames) and negative clock times reach the frame math during scrubbing and looping.
	// System.Plugins.ImgMedia.LoaderUtils covers the frame to time round trip, so this test checks only the order of
	// frame start times in long sequences and the frame numbers of negative times.
	const FFrameRate Rates[] = { FFrameRate(60000, 1001), FFrameRate(24000, 1001), FFrameRate(120, 1), FFrameRate(1, 2) };
	const uint32 FrameNumbers[] = { 999999, 1000000, 5000000, 10000001 };
	for (const FFrameRate& Rate : Rates)
	{
		for (uint32 FrameNumber : FrameNumbers)
		{
			const FTimespan Start = UE::ImgMediaLoaderUtils::GetFrameStartTime(FrameNumber, Rate);
			const FTimespan Next = UE::ImgMediaLoaderUtils::GetFrameStartTime(FrameNumber + 1, Rate);
			TestTrue(FString::Printf(TEXT("%s frame %u: frame start times increase"), *Rate.ToPrettyText().ToString(), FrameNumber), Next > Start);
		}

		TestEqual(FString::Printf(TEXT("%s: one tick before zero is frame -1"), *Rate.ToPrettyText().ToString()), UE::ImgMediaLoaderUtils::TimeToFrameNumberUnbound(FTimespan(-1), Rate), int64(-1));
		// Frame -2 covers the times from minus two frame lengths up to minus one frame length.
		const FTimespan MinusTwoFrames = -(UE::ImgMediaLoaderUtils::GetFrameStartTime(2, Rate) - FTimespan(1));
		TestEqual(FString::Printf(TEXT("%s: just after minus two frame lengths is frame -2"), *Rate.ToPrettyText().ToString()), UE::ImgMediaLoaderUtils::TimeToFrameNumberUnbound(MinusTwoFrames, Rate), int64(-2));
	}
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaGlobalCacheLruTest, "Media.ImgMedia.Contract.GlobalCache.EvictsLeastRecentlyUsedFrame", ImgMediaLoaderCacheTestFlags)
bool FImgMediaGlobalCacheLruTest::RunTest(const FString& Parameters)
{
	FCacheRig Rig(3 * 1024);
	TestEqual(TEXT("The size limit comes from the settings"), Rig.Cache->GetMaxSize(), SIZE_T(3 * 1024));

	const FName SequenceA = Rig.Sequence(TEXT("A"));
	const FName SequenceB = Rig.Sequence(TEXT("B"));
	Rig.Add(SequenceA, 0, 1024);
	Rig.Add(SequenceA, 1, 1024);
	Rig.Add(SequenceB, 0, 1024);
	TestEqual(TEXT("Three frames fill the cache"), Rig.Cache->GetCurrentSize(), SIZE_T(3 * 1024));

	// Touching A/0 makes A/1 the least recently used frame.
	TestNotNull(TEXT("A/0 is found"), Rig.Cache->FindAndTouch(SequenceA, 0));
	TestNull(TEXT("A frame that was never added is not found"), Rig.Cache->FindAndTouch(SequenceA, 7));
	Rig.Add(SequenceB, 1, 1024);

	TestFalse(TEXT("The least recently used frame is evicted"), Rig.Cache->Contains(SequenceA, 1));
	TestTrue(TEXT("The touched frame stays"), Rig.Cache->Contains(SequenceA, 0));
	TestTrue(TEXT("B/0 stays"), Rig.Cache->Contains(SequenceB, 0));
	TestTrue(TEXT("The new frame is cached"), Rig.Cache->Contains(SequenceB, 1));
	TestEqual(TEXT("The cache stays at its limit"), Rig.Cache->GetCurrentSize(), SIZE_T(3 * 1024));

	// A frame twice the size evicts the two least recently used frames: B/0 then A/0.
	Rig.Add(SequenceA, 5, 2048);
	TestEqual(TEXT("Sequence A after the large frame, most recent first"), JoinIndices(Rig.Indices(SequenceA)), FString(TEXT("5")));
	TestEqual(TEXT("Sequence B after the large frame, most recent first"), JoinIndices(Rig.Indices(SequenceB)), FString(TEXT("1")));
	TestEqual(TEXT("The cache stays at its limit after the large frame"), Rig.Cache->GetCurrentSize(), SIZE_T(3 * 1024));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaGlobalCacheTooLargeTest, "Media.ImgMedia.Contract.GlobalCache.FrameLargerThanCacheIsRejected", ImgMediaLoaderCacheTestFlags)
bool FImgMediaGlobalCacheTooLargeTest::RunTest(const FString& Parameters)
{
	FCacheRig Rig(2 * 1024);
	const FName Sequence = Rig.Sequence(TEXT("Big"));
	Rig.Add(Sequence, 0, 1024);

	AddExpectedMessagePlain(TEXT("is smaller than frame size"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Rig.Add(Sequence, 1, 4096);

	TestFalse(TEXT("The large frame is not cached"), Rig.Cache->Contains(Sequence, 1));
	TestTrue(TEXT("The frames already cached are kept"), Rig.Cache->Contains(Sequence, 0));
	TestEqual(TEXT("The size is unchanged"), Rig.Cache->GetCurrentSize(), SIZE_T(1024));

	// A frame exactly the size of the cache fits after evicting everything else.
	Rig.Add(Sequence, 2, 2048);
	TestTrue(TEXT("A frame equal to the limit is cached"), Rig.Cache->Contains(Sequence, 2));
	TestFalse(TEXT("It evicts the older frame"), Rig.Cache->Contains(Sequence, 0));
	TestEqual(TEXT("The size equals the limit"), Rig.Cache->GetCurrentSize(), SIZE_T(2048));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaGlobalCacheDuplicateTest, "Media.ImgMedia.Contract.GlobalCache.AddingAFrameAgainReplacesIt", ImgMediaLoaderCacheTestFlags)
bool FImgMediaGlobalCacheDuplicateTest::RunTest(const FString& Parameters)
{
	// Two players on the same folder can both read frame 0 and both add it. The cache is keyed by sequence and frame
	// index, so the second add must replace the first and not be counted twice.
	FCacheRig Rig(3 * 1024);
	const FName Sequence = Rig.Sequence(TEXT("Twice"));
	Rig.Add(Sequence, 0, 1024);
	Rig.Add(Sequence, 0, 1024);

	TestEqual(TEXT("The frame is counted once"), Rig.Cache->GetCurrentSize(), SIZE_T(1024));
	TestEqual(TEXT("The sequence lists the frame once"), JoinIndices(Rig.Indices(Sequence)), FString(TEXT("0")));

	// Fill the cache: the frame must stay findable for as long as it uses space in the cache.
	Rig.Add(Sequence, 1, 1024);
	Rig.Add(Sequence, 2, 1024);
	const bool bFound = Rig.Cache->Contains(Sequence, 0);
	const TArray<int32> Indices = Rig.Indices(Sequence);
	TestEqual(TEXT("A frame listed in the sequence can be found"), bFound, Indices.Contains(0));
	TestEqual(TEXT("The cache size matches the frames it lists"), Rig.Cache->GetCurrentSize(), SIZE_T(Indices.Num()) * 1024);
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaGlobalCacheSequencesTest, "Media.ImgMedia.Contract.GlobalCache.IndicesArePerSequenceAndEmptyClearsAll", ImgMediaLoaderCacheTestFlags)
bool FImgMediaGlobalCacheSequencesTest::RunTest(const FString& Parameters)
{
	FCacheRig Rig(8 * 1024);
	const FName SequenceA = Rig.Sequence(TEXT("SeqA"));
	const FName SequenceB = Rig.Sequence(TEXT("SeqB"));
	Rig.Add(SequenceA, 3, 1024);
	Rig.Add(SequenceB, 3, 1024);
	Rig.Add(SequenceA, 4, 1024);
	Rig.Add(SequenceA, 2, 1024);
	Rig.Cache->FindAndTouch(SequenceA, 3);

	TestEqual(TEXT("Sequence A indices, most recent first"), JoinIndices(Rig.Indices(SequenceA)), FString(TEXT("3,2,4")));
	TestEqual(TEXT("Sequence B indices"), JoinIndices(Rig.Indices(SequenceB)), FString(TEXT("3")));
	TestEqual(TEXT("An unknown sequence has no indices"), Rig.Indices(FName(TEXT("Unknown/"))).Num(), 0);
	TestTrue(TEXT("The same index in another sequence is a different frame"), Rig.Cache->Contains(SequenceB, 3));

	Rig.Cache->EmptyCache();
	TestEqual(TEXT("Empty resets the size"), Rig.Cache->GetCurrentSize(), SIZE_T(0));
	TestFalse(TEXT("Empty removes the frames"), Rig.Cache->Contains(SequenceA, 3));
	TestEqual(TEXT("Empty clears the sequence lists"), Rig.Indices(SequenceA).Num(), 0);

	Rig.Add(SequenceB, 9, 1024);
	TestTrue(TEXT("The cache works after Empty"), Rig.Cache->Contains(SequenceB, 9));
	TestEqual(TEXT("The size after Empty counts only new frames"), Rig.Cache->GetCurrentSize(), SIZE_T(1024));
	return !HasAnyErrors();
}


#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaGlobalCacheShrinkTest, "Media.ImgMedia.Contract.GlobalCache.SmallerSizeSettingEvictsAtOnce", ImgMediaLoaderCacheTestFlags)
bool FImgMediaGlobalCacheShrinkTest::RunTest(const FString& Parameters)
{
	FCacheRig Rig(4 * 1024);
	const FName Sequence = Rig.Sequence(TEXT("Shrink"));
	for (int32 Index = 0; Index < 4; ++Index)
	{
		Rig.Add(Sequence, Index, 1024);
	}

	// The editor reports a settings change to every listener; the cache must apply the new limit straight away.
	Rig.CacheSize.Set(1024);
	UImgMediaSettings::OnSettingsChanged().Broadcast(GetDefault<UImgMediaSettings>());
	TestEqual(TEXT("The new limit is used"), Rig.Cache->GetMaxSize(), SIZE_T(1024));
	TestEqual(TEXT("Only the most recent frame is kept"), JoinIndices(Rig.Indices(Sequence)), FString(TEXT("3")));
	TestEqual(TEXT("The size is within the new limit"), Rig.Cache->GetCurrentSize(), SIZE_T(1024));

	// Put the setting back for the other listeners.
	Rig.CacheSize.Set(static_cast<uint64>(Rig.CacheSize.SavedSizeGB * 1024.0 * 1024.0 * 1024.0));
	UImgMediaSettings::OnSettingsChanged().Broadcast(GetDefault<UImgMediaSettings>());
	return !HasAnyErrors();
}
#endif // WITH_EDITOR


// Disabled: the editor can exit during this test while a worker still reads a frame at scheduler shutdown. Remove this flag when fixed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaSchedulerDispatchTest, "Media.ImgMedia.Contract.Scheduler.RegisteredLoaderWorkIsRunUntilUnregistered", ImgMediaLoaderCacheTestFlags | EAutomationTestFlags::Disabled)
bool FImgMediaSchedulerDispatchTest::RunTest(const FString& Parameters)
{
	FScopedTestFolder Folder(TEXT("Scheduler"));
	for (int32 Index = 0; Index < 3; ++Index)
	{
		if (!TestTrue(TEXT("Writes a frame"), Folder.WriteImage(FString::Printf(TEXT("s%02d.png"), Index))))
		{
			return false;
		}
	}

	FLoaderRig Rig(false);
	Rig.Initialize(Folder.Path, FFrameRate(30, 1));

	TRangeSet<FTimespan> Completed;
	Rig.Loader->GetCompletedTimeRanges(Completed);
	TestTrue(TEXT("Nothing is read before the loader is registered"), Completed.IsEmpty());
	Rig.Scheduler->TickInput(FTimespan::Zero(), FTimespan::Zero());
	Rig.Loader->GetCompletedTimeRanges(Completed);
	TestTrue(TEXT("A scheduler without the loader runs none of its work"), Completed.IsEmpty());

	Rig.Scheduler->Initialize();
	Rig.Scheduler->RegisterLoader(Rig.Loader.ToSharedRef());

	const FTimespan FirstFrameMiddle = FTimespan::FromSeconds(1.0 / 60.0);
	const double Deadline = FPlatformTime::Seconds() + 3.0;
	bool bFirstFrameRead = false;
	while (!bFirstFrameRead && FPlatformTime::Seconds() < Deadline)
	{
		Rig.Scheduler->TickInput(FTimespan::Zero(), FTimespan::Zero());
		FPlatformProcess::Sleep(0.01f);
		TRangeSet<FTimespan> Ranges;
		Rig.Loader->GetCompletedTimeRanges(Ranges);
		bFirstFrameRead = Ranges.Contains(FirstFrameMiddle);
	}
	TestTrue(TEXT("A registered loader gets its first frame read by a worker"), bFirstFrameRead);

	TRangeSet<FTimespan> Busy;
	Rig.Loader->GetBusyTimeRanges(Busy);
	TestFalse(TEXT("A finished frame is no longer busy"), Busy.Contains(FirstFrameMiddle));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaSequenceSourceMissingFolderTest, "Media.ImgMedia.Contract.SequenceSource.MissingFolderFailsValidation", ImgMediaLoaderCacheTestFlags)
bool FImgMediaSequenceSourceMissingFolderTest::RunTest(const FString& Parameters)
{
	FScopedTestFolder Folder(TEXT("Source"));
	TStrongObjectPtr<UImgMediaSource> Source(NewObject<UImgMediaSource>(GetTransientPackage()));

	Source->SetSequencePath(Folder.Path);
	TestTrue(TEXT("An existing absolute folder validates"), Source->Validate());
	TestEqual(TEXT("The URL is the img scheme and the full path"), Source->GetUrl(), FString(TEXT("img://")) + Folder.Path);

	const FString Missing = FPaths::Combine(Folder.Path, TEXT("Missing"));
	Source->SetSequencePath(Missing);
	TestFalse(TEXT("A missing absolute folder does not validate"), Source->Validate());
	TestEqual(TEXT("A missing absolute folder keeps its path"), Source->GetFullPath(), Missing);

	// A relative folder that exists nowhere falls back to the project folder.
	const FString Relative(TEXT("ImgMediaTestNoSuchFolder/Shot"));
	Source->SetSequencePath(Relative);
	TestFalse(TEXT("A missing relative folder does not validate"), Source->Validate());
	TestEqual(TEXT("A missing relative folder resolves under the project folder"), Source->GetFullPath(), FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), Relative)));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaSequenceSourceEmptyPathTest, "Media.ImgMedia.Contract.SequenceSource.EmptyPathFailsValidation", ImgMediaLoaderCacheTestFlags)
bool FImgMediaSequenceSourceEmptyPathTest::RunTest(const FString& Parameters)
{
	// A new image media source has no sequence folder; it must not validate, or the player opens the whole content folder.
	TStrongObjectPtr<UImgMediaSource> Source(NewObject<UImgMediaSource>(GetTransientPackage()));
	TestTrue(TEXT("A new source has no path"), Source->GetSequencePath().IsEmpty());
	TestFalse(TEXT("A source without a path does not validate"), Source->Validate());
	TestFalse(TEXT("A source without a path does not point at the project content folder"),
		FPaths::IsSamePath(Source->GetFullPath(), FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir())));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaSequenceSourceOptionsTest, "Media.ImgMedia.Contract.SequenceSource.FrameRateOverrideIsReportedAsOptions", ImgMediaLoaderCacheTestFlags)
bool FImgMediaSequenceSourceOptionsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UImgMediaSource> Source(NewObject<UImgMediaSource>(GetTransientPackage()));
	Source->FrameRateOverride = FFrameRate(30000, 1001);
	Source->bFillGapsInSequence = true;

	TestTrue(TEXT("The numerator option is known"), Source->HasMediaOption(ImgMedia::FrameRateOverrideNumeratorOption));
	TestTrue(TEXT("The denominator option is known"), Source->HasMediaOption(ImgMedia::FrameRateOverrideDenonimatorOption));
	TestTrue(TEXT("The gap filling option is known"), Source->HasMediaOption(ImgMedia::FillGapsInSequenceOption));
	TestEqual(TEXT("The numerator is the override numerator"), Source->GetMediaOption(ImgMedia::FrameRateOverrideNumeratorOption, int64(0)), int64(30000));
	TestEqual(TEXT("The denominator is the override denominator"), Source->GetMediaOption(ImgMedia::FrameRateOverrideDenonimatorOption, int64(0)), int64(1001));
	TestTrue(TEXT("The gap filling option reports the setting"), Source->GetMediaOption(ImgMedia::FillGapsInSequenceOption, false));
	TestEqual(TEXT("An unknown integer option returns the default"), Source->GetMediaOption(FName(TEXT("ImgMediaTestUnknown")), int64(42)), int64(42));
	TestFalse(TEXT("An unknown option is not known"), Source->HasMediaOption(FName(TEXT("ImgMediaTestUnknown"))));
	return !HasAnyErrors();
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FImgMediaProxyListTest, "Media.ImgMedia.Contract.Proxy.ProxiesAreTheSubfoldersOnly", ImgMediaLoaderCacheTestFlags)
bool FImgMediaProxyListTest::RunTest(const FString& Parameters)
{
	// Proxies are lower resolution copies of a sequence in subfolders of the sequence folder.
	FScopedTestFolder Folder(TEXT("Proxy"));
	bool bWritten = Folder.MakeSubfolder(TEXT("proxy_half"));
	bWritten &= Folder.MakeSubfolder(TEXT("proxy_quarter"));
	bWritten &= Folder.WriteImage(TEXT("frame_0001.png"));
	if (!TestTrue(TEXT("Fixture is written"), bWritten))
	{
		return false;
	}

	TStrongObjectPtr<UImgMediaSource> Source(NewObject<UImgMediaSource>(GetTransientPackage()));
	Source->SetSequencePath(Folder.Path);
	TArray<FString> Proxies;
	Source->GetProxies(Proxies);
	Proxies.Sort();
	TestEqual(TEXT("Only the subfolder names are proxies"), JoinNames(Proxies), FString(TEXT("proxy_half,proxy_quarter")));

	TArray<FString> NoProxies;
	Source->SetSequencePath(FPaths::Combine(Folder.Path, TEXT("proxy_half")));
	Source->GetProxies(NoProxies);
	TestEqual(TEXT("A folder without subfolders has no proxies"), NoProxies.Num(), 0);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
