// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetDataTagMap.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetThumbnail.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "Dom/JsonObject.h"
#include "Hash/Blake3.h"
#include "HAL/PlatformTime.h"
#include "HybridSearchIndex.h"
#include "Implementations/GraphAssetProcessorBase.h"
#include "Implementations/ThumbnailBaseProcessor.h"
#include "Interfaces/IAssetProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Misc/App.h"
#include "Misc/Optional.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/MemoryHasher.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{
	/** Engine textures used as custom thumbnails. Any registered asset works, the lookup does not check the type. */
	static const TCHAR* const ProcessorBaseDefaultTexturePath = TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture");
	static const TCHAR* const ProcessorBaseDefaultTextureTag = TEXT("/Script/Engine.Texture2D'/Engine/EngineResources/DefaultTexture.DefaultTexture'");
	static const TCHAR* const ProcessorBaseBlackTextureTag = TEXT("/Script/Engine.Texture2D'/Engine/EngineResources/Black.Black'");
	static const TCHAR* const ProcessorBaseMissingTextureTag = TEXT("/Script/Engine.Texture2D'/Engine/SemanticSearchProcessorBaseTest/Missing.Missing'");

	/** Processor that keeps every IAssetProcessor default. */
	class FProcessorBasePlainProcessor : public IAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXTVIEW("FProcessorBasePlainProcessor");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *UObject::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return true;
		}

		virtual TSharedPtr<FJsonObject> GetMetadata(const TSharedRef<const FAssetData>& InAsset) const override
		{
			return nullptr;
		}

		virtual void GenerateCaptionRequest(const TSharedRef<const FAssetData>& InAsset, bool bUseSlowPath, DerivedData::FRequestOwner& RequestOwner, FOnRequestComplete OnRequestComplete) const override
		{
			OnRequestComplete(false, FCaptionRequest(), FString(TEXT("Not used by the processor base tests")), EAssetIndexFailureReason::PreProcessor);
		}
	};

	/** Processor that bumped its revision to invalidate its cached data. */
	class FProcessorBaseRevisedProcessor : public FProcessorBasePlainProcessor
	{
	public:
		virtual int32 GetRevision() const override
		{
			return 2;
		}
	};

	/** Thumbnail processor that keeps the FThumbnailBaseAssetProcessor defaults. */
	class FProcessorBaseThumbnailProcessor : public FThumbnailBaseAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXTVIEW("FProcessorBaseThumbnailProcessor");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *UObject::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return true;
		}

		virtual TSharedPtr<FJsonObject> GetMetadata(const TSharedRef<const FAssetData>& InAsset) const override
		{
			return nullptr;
		}
	};

	/**
	 * Graph processor returning GraphJson and recording where it was asked for it. Accepts every asset unless
	 * bUseDefaultCanLoadAsset or LoadError is set, so the tests can use synthetic assets.
	 */
	class FProcessorBaseGraphProcessor : public FGraphAssetProcessorBase
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXTVIEW("FProcessorBaseGraphProcessor");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *UObject::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return true;
		}

		virtual bool CanLoadAsset(const FAssetData& InAsset, FString& OutError) const override
		{
			if (bUseDefaultCanLoadAsset)
			{
				return FGraphAssetProcessorBase::CanLoadAsset(InAsset, OutError);
			}
			if (!LoadError.IsEmpty())
			{
				OutError = LoadError;
				return false;
			}
			return true;
		}

		virtual TSharedPtr<FJsonObject> GetGraphJson(const TSharedRef<const FAssetData>& InAsset) const override
		{
			++GraphJsonCallCount;
			if (!IsInGameThread())
			{
				bGraphJsonCalledOffGameThread = true;
			}
			return GraphJson;
		}

		TSharedPtr<FJsonObject> GraphJson;
		FString LoadError;
		bool bUseDefaultCanLoadAsset = false;
		mutable std::atomic<int32> GraphJsonCallCount{0};
		mutable std::atomic<bool> bGraphJsonCalledOffGameThread{false};
	};

	/** What a GenerateCaptionRequest call reported. The callback may run on any thread. */
	struct FProcessorBaseCaptionOutcome
	{
		std::atomic<int32> CallCount{0};
		std::atomic<bool> bCompleted{false};
		bool bHasGeneratedCaptionRequest = false;
		FCaptionRequest CaptionRequest;
		FString ErrorMessage;
		EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None;
	};

	static FOnRequestComplete MakeProcessorBaseCaptionCallback(const TSharedRef<FProcessorBaseCaptionOutcome>& Outcome)
	{
		return [Outcome](bool bHasGeneratedCaptionRequest, FCaptionRequest&& CaptionRequest, FString&& ErrorMessage, EAssetIndexFailureReason Reason)
		{
			if (Outcome->CallCount.fetch_add(1, std::memory_order_acq_rel) == 0)
			{
				Outcome->bHasGeneratedCaptionRequest = bHasGeneratedCaptionRequest;
				Outcome->CaptionRequest = MoveTemp(CaptionRequest);
				Outcome->ErrorMessage = MoveTemp(ErrorMessage);
				Outcome->Reason = Reason;
				Outcome->bCompleted.store(true, std::memory_order_release);
			}
		};
	}

	/**
	 * Calls GenerateCaptionRequest from the game thread, or from a worker when bCallFromWorker is set, and pumps the
	 * game thread until it completes. Returns null on timeout; the processor and request owner are then leaked on
	 * purpose, because a late completion would still use them. Game thread only.
	 */
	static TSharedPtr<FProcessorBaseCaptionOutcome> RunProcessorBaseCaptionRequest(
		FAutomationTestBase& Test,
		TUniquePtr<FProcessorBaseGraphProcessor>& Processor,
		const FAssetData& Asset,
		bool bUseSlowPath,
		bool bCallFromWorker = false)
	{
		const TSharedRef<FProcessorBaseCaptionOutcome> Outcome = MakeShared<FProcessorBaseCaptionOutcome>();
		TUniquePtr<DerivedData::FRequestOwner> Owner = MakeUnique<DerivedData::FRequestOwner>(DerivedData::EPriority::Normal);
		const TSharedRef<const FAssetData> SharedAsset = MakeShared<FAssetData>(Asset);
		bool bCompleted = false;
		if (bCallFromWorker)
		{
			const FProcessorBaseGraphProcessor* RawProcessor = Processor.Get();
			DerivedData::FRequestOwner* RawOwner = Owner.Get();
			const UE::Tasks::FTask Caller = UE::Tasks::Launch(UE_SOURCE_LOCATION,
				[RawProcessor, RawOwner, SharedAsset, Outcome, bUseSlowPath]()
				{
					RawProcessor->GenerateCaptionRequest(SharedAsset, bUseSlowPath, *RawOwner, MakeProcessorBaseCaptionCallback(Outcome));
				});
			bCompleted = PumpGameThreadUntil([&Caller, Outcome]()
			{
				return Caller.IsCompleted() && Outcome->bCompleted.load(std::memory_order_acquire);
			});
		}
		else
		{
			Processor->GenerateCaptionRequest(SharedAsset, bUseSlowPath, *Owner, MakeProcessorBaseCaptionCallback(Outcome));
			bCompleted = PumpGameThreadUntil([Outcome]()
			{
				return Outcome->bCompleted.load(std::memory_order_acquire);
			});
		}
		if (!bCompleted)
		{
			Test.AddError(TEXT("The caption request completes within the timeout."));
			(void)Processor.Release();
			(void)Owner.Release();
			return nullptr;
		}
		// The worker that completed the request may still hold its request barrier.
		Owner->Wait();
		return Outcome;
	}

	/** A registered-looking asset whose package does not exist. */
	static FAssetData MakeProcessorBaseSyntheticAsset(const TCHAR* AssetName, FTopLevelAssetPath ClassPath)
	{
		return FAssetData(
			FName(*FString::Printf(TEXT("/Game/SemanticSearchProcessorBaseTest/%s"), AssetName)),
			FName(TEXT("/Game/SemanticSearchProcessorBaseTest")),
			FName(AssetName),
			ClassPath);
	}

	static FTopLevelAssetPath GetProcessorBaseMissingClassPath()
	{
		return FTopLevelAssetPath(FName(TEXT("/Script/SemanticSearchProcessorBaseTestMissing")), FName(TEXT("MissingClass")));
	}

	/** A copy of Asset whose Content Browser thumbnail is set to TagValue. */
	static FAssetData MakeProcessorBaseCustomThumbnailAsset(const FAssetData& Asset, const TCHAR* TagValue)
	{
		FAssetData Tagged = Asset;
		FAssetDataTagMap Tags = Asset.TagsAndValues.CopyMap();
		Tags.Add(FAssetThumbnailPool::CustomThumbnailTagName, FString(TagValue));
		Tagged.SetTagsAndAssetBundles(MoveTemp(Tags));
		return Tagged;
	}

	static TOptional<FBlake3Hash> HashProcessorBaseAsset(const IAssetProcessor& Processor, const FAssetData& Asset)
	{
		FMemoryHasherBlake3 Hasher;
		if (!Processor.GenerateAssetHash(Asset, Hasher))
		{
			return {};
		}
		return TOptional<FBlake3Hash>(Hasher.Finalize());
	}

	static bool AreProcessorBaseHashesEqual(const TOptional<FBlake3Hash>& A, const TOptional<FBlake3Hash>& B)
	{
		return A.IsSet() && B.IsSet() && *A == *B;
	}

	static bool AreProcessorBaseHashesDifferent(const TOptional<FBlake3Hash>& A, const TOptional<FBlake3Hash>& B)
	{
		return A.IsSet() && B.IsSet() && *A != *B;
	}

	/**
	 * Whether engine assets lack saved package versions, which the default asset hash needs: the cooked UEFN editor
	 * keeps none for cooked packages.
	 */
	static bool ProcessorBaseLacksSavedPackageVersions(const FAssetData& Asset)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		return true;
#else
		return Asset.HasAnyPackageFlags(PKG_Cooked);
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseInterfaceDefaultsTest,
		"System.SemanticSearch.ProcessorBase.InterfaceDefaults",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseInterfaceDefaultsTest::RunTest(const FString& Parameters)
	{
		const TSharedRef<const FAssetData> Asset = MakeShared<FAssetData>(
			MakeProcessorBaseSyntheticAsset(TEXT("Defaults"), UObject::StaticClass()->GetClassPathName()));

		const FProcessorBasePlainProcessor Plain;
		TestEqual(TEXT("The default revision is 1"), Plain.GetRevision(), 1);
		TestTrue(TEXT("The default user prompt is empty"), Plain.GetUserPrompt(Asset).IsEmpty());
		TestFalse(TEXT("Processors do not support the slow path by default"), Plain.SupportsSlowPath());

		const FProcessorBaseThumbnailProcessor Thumbnail;
		TestTrue(TEXT("Thumbnail processors support the slow path"), Thumbnail.SupportsSlowPath());
		TestEqual(TEXT("Thumbnail processors keep the default revision"), Thumbnail.GetRevision(), 1);

		const FProcessorBaseGraphProcessor Graph;
		TestFalse(TEXT("Graph processors have no metadata by default"), Graph.GetMetadata(Asset).IsValid());
		TestFalse(TEXT("Graph processors do not support the slow path by default"), Graph.SupportsSlowPath());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseAssetHashTest,
		"System.SemanticSearch.ProcessorBase.AssetHash",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseAssetHashTest::RunTest(const FString& Parameters)
	{
		const FProcessorBasePlainProcessor Plain;
		const FAssetData Unregistered = MakeProcessorBaseSyntheticAsset(TEXT("Unregistered"), UObject::StaticClass()->GetClassPathName());
		TestFalse(TEXT("An asset without a registered package version has no hash"), HashProcessorBaseAsset(Plain, Unregistered).IsSet());

		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
		if (!TestTrue(TEXT("The fixture assets are registered"), Cube.IsValid() && Cone.IsValid()))
		{
			return false;
		}
		if (ProcessorBaseLacksSavedPackageVersions(Cube))
		{
			AddInfo(TEXT("Skipped: engine packages have no saved versions in this editor."));
			return true;
		}

		const TOptional<FBlake3Hash> CubeHash = HashProcessorBaseAsset(Plain, Cube);
		TestTrue(TEXT("A registered asset has a hash"), CubeHash.IsSet());
		TestTrue(TEXT("The same asset hashes the same every time"), AreProcessorBaseHashesEqual(CubeHash, HashProcessorBaseAsset(Plain, Cube)));
		TestTrue(TEXT("Different assets hash differently"), AreProcessorBaseHashesDifferent(CubeHash, HashProcessorBaseAsset(Plain, Cone)));
		TestTrue(TEXT("Bumping the revision changes the hash"),
			AreProcessorBaseHashesDifferent(CubeHash, HashProcessorBaseAsset(FProcessorBaseRevisedProcessor(), Cube)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseCanLoadAssetTest,
		"System.SemanticSearch.ProcessorBase.CanLoadAsset",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseCanLoadAssetTest::RunTest(const FString& Parameters)
	{
		const FProcessorBasePlainProcessor Plain;

		const FTopLevelAssetPath MissingClass = GetProcessorBaseMissingClassPath();
		FString Error;
		TestFalse(TEXT("An asset whose class does not resolve is rejected"),
			Plain.CanLoadAsset(MakeProcessorBaseSyntheticAsset(TEXT("MissingClass"), MissingClass), Error));
		TestTrue(TEXT("The rejection names the unresolved class"), Error.Contains(MissingClass.ToString()));

		Error.Reset();
		TestTrue(TEXT("An asset whose class is loaded is accepted"),
			Plain.CanLoadAsset(MakeProcessorBaseSyntheticAsset(TEXT("LoadedClass"), UObject::StaticClass()->GetClassPathName()), Error));

		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		if (ProcessorBaseLacksSavedPackageVersions(Cube))
		{
			AddInfo(TEXT("Skipped the dependency walk: engine packages are cooked in this editor."));
			return true;
		}
		Error.Reset();
		TestTrue(TEXT("A registered asset whose dependencies all resolve is accepted"), Plain.CanLoadAsset(Cube, Error));
		TestTrue(TEXT("An accepted asset reports no error"), Error.IsEmpty());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseGraphRequiresSlowPathTest,
		"System.SemanticSearch.ProcessorBase.GraphCaptionRequiresSlowPath",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseGraphRequiresSlowPathTest::RunTest(const FString& Parameters)
	{
		TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
		Processor->GraphJson = MakeShared<FJsonObject>();
		Processor->GraphJson->SetStringField(TEXT("Node"), TEXT("Fast"));
		const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("FastPath"), UObject::StaticClass()->GetClassPathName());

		const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/false);
		if (!Outcome)
		{
			return false;
		}
		TestFalse(TEXT("The fast path generates no caption request"), Outcome->bHasGeneratedCaptionRequest);
		TestEqual(TEXT("The fast path fails as a pre-processor failure"), Outcome->Reason, EAssetIndexFailureReason::PreProcessor);
		TestFalse(TEXT("The fast path failure explains itself"), Outcome->ErrorMessage.IsEmpty());
		TestEqual(TEXT("The fast path does not ask for the graph"), Processor->GraphJsonCallCount.load(), 0);
		TestEqual(TEXT("The request completes once"), Outcome->CallCount.load(), 1);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseGraphMissingJsonTest,
		"System.SemanticSearch.ProcessorBase.GraphCaptionRejectsMissingJson",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseGraphMissingJsonTest::RunTest(const FString& Parameters)
	{
		// The processor warns about each failure, possibly from a worker thread.
		AddExpectedMessagePlain(TEXT("failed to produce graph JSON"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

		const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("MissingJson"), UObject::StaticClass()->GetClassPathName());
		for (const bool bEmptyObject : {false, true})
		{
			TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
			if (bEmptyObject)
			{
				Processor->GraphJson = MakeShared<FJsonObject>();
			}
			const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/true);
			if (!Outcome)
			{
				return false;
			}
			const TCHAR* const Case = bEmptyObject ? TEXT("empty graph JSON") : TEXT("null graph JSON");
			TestFalse(FString::Printf(TEXT("A %s generates no caption request"), Case), Outcome->bHasGeneratedCaptionRequest);
			TestEqual(FString::Printf(TEXT("A %s is a pre-processor failure"), Case), Outcome->Reason, EAssetIndexFailureReason::PreProcessor);
			TestFalse(FString::Printf(TEXT("A %s failure explains itself"), Case), Outcome->ErrorMessage.IsEmpty());
			TestEqual(FString::Printf(TEXT("A %s is asked for once"), Case), Processor->GraphJsonCallCount.load(), 1);
			TestEqual(FString::Printf(TEXT("A %s request completes once"), Case), Outcome->CallCount.load(), 1);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseGraphJsonMediaTest,
		"System.SemanticSearch.ProcessorBase.GraphCaptionSendsJsonMedia",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseGraphJsonMediaTest::RunTest(const FString& Parameters)
	{
		TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
		Processor->GraphJson = MakeShared<FJsonObject>();
		Processor->GraphJson->SetStringField(TEXT("Node"), TEXT("Spawn"));
		Processor->GraphJson->SetNumberField(TEXT("EdgeCount"), 3.0);
		const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("JsonMedia"), UObject::StaticClass()->GetClassPathName());

		const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/true);
		if (!Outcome)
		{
			return false;
		}
		TestTrue(TEXT("Graph JSON generates a caption request"), Outcome->bHasGeneratedCaptionRequest);
		TestEqual(TEXT("A generated caption request reports no failure"), Outcome->Reason, EAssetIndexFailureReason::None);
		TestTrue(TEXT("A generated caption request reports no error"), Outcome->ErrorMessage.IsEmpty());
		TestEqual(TEXT("The request completes once"), Outcome->CallCount.load(), 1);

		const FCaptionRequest& Request = Outcome->CaptionRequest;
		TestEqual(TEXT("The request names the asset"), Request.AssetPath, Asset.GetObjectPathString());
		TestEqual(TEXT("The request names the asset class"), Request.AssetType, Asset.AssetClassPath.ToString());
		TestFalse(TEXT("The graph is not sent as metadata"), Request.Metadata.IsValid());
		if (!TestEqual(TEXT("The graph is sent as one media item"), Request.AssetMedia.Num(), 1))
		{
			return false;
		}
		const FAssetMedia& Media = Request.AssetMedia[0];
		TestEqual(TEXT("The graph media is JSON"), Media.MimeType, FString(TEXT("application/json")));

		const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Media.Data.GetData()), Media.Data.Num());
		const FString Json = FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
		TSharedPtr<FJsonObject> Parsed;
		if (!TestTrue(TEXT("The graph media is UTF-8 JSON"), FJsonSerializer::Deserialize(TJsonReaderFactory<TCHAR>::Create(Json), Parsed) && Parsed.IsValid()))
		{
			return false;
		}
		FString Node;
		double EdgeCount = 0.0;
		TestTrue(TEXT("The graph media carries the string field"), Parsed->TryGetStringField(TEXT("Node"), Node) && Node == TEXT("Spawn"));
		TestTrue(TEXT("The graph media carries the number field"), Parsed->TryGetNumberField(TEXT("EdgeCount"), EdgeCount) && EdgeCount == 3.0);
		TestEqual(TEXT("The graph media carries only the graph fields"), Parsed->Values.Num(), 2);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseGraphGameThreadTest,
		"System.SemanticSearch.ProcessorBase.GraphCaptionReadsGraphOnGameThread",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseGraphGameThreadTest::RunTest(const FString& Parameters)
	{
		TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
		Processor->GraphJson = MakeShared<FJsonObject>();
		Processor->GraphJson->SetStringField(TEXT("Node"), TEXT("Worker"));
		const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("WorkerCaller"), UObject::StaticClass()->GetClassPathName());

		const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/true, /*bCallFromWorker=*/true);
		if (!Outcome)
		{
			return false;
		}
		TestTrue(TEXT("A request made from a worker generates a caption request"), Outcome->bHasGeneratedCaptionRequest);
		TestEqual(TEXT("The graph is asked for once"), Processor->GraphJsonCallCount.load(), 1);
		TestFalse(TEXT("The graph is asked for on the game thread"), Processor->bGraphJsonCalledOffGameThread.load());
		TestEqual(TEXT("The request completes once"), Outcome->CallCount.load(), 1);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseGraphCanLoadAssetTest,
		"System.SemanticSearch.ProcessorBase.GraphCaptionHonorsCanLoadAsset",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseGraphCanLoadAssetTest::RunTest(const FString& Parameters)
	{
		{
			TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
			Processor->GraphJson = MakeShared<FJsonObject>();
			Processor->GraphJson->SetStringField(TEXT("Node"), TEXT("Rejected"));
			Processor->LoadError = TEXT("Rejected by the processor base test");
			const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("Rejected"), UObject::StaticClass()->GetClassPathName());
			const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/true);
			if (!Outcome)
			{
				return false;
			}
			TestFalse(TEXT("An asset the processor cannot load generates no caption request"), Outcome->bHasGeneratedCaptionRequest);
			TestEqual(TEXT("An asset the processor cannot load is a pre-processor failure"), Outcome->Reason, EAssetIndexFailureReason::PreProcessor);
			TestEqual(TEXT("The failure carries the processor's rejection"), Outcome->ErrorMessage, Processor->LoadError);
			TestEqual(TEXT("A rejected asset's graph is not asked for"), Processor->GraphJsonCallCount.load(), 0);
		}
		{
			TUniquePtr<FProcessorBaseGraphProcessor> Processor = MakeUnique<FProcessorBaseGraphProcessor>();
			Processor->GraphJson = MakeShared<FJsonObject>();
			Processor->GraphJson->SetStringField(TEXT("Node"), TEXT("Unresolved"));
			Processor->bUseDefaultCanLoadAsset = true;
			const FTopLevelAssetPath MissingClass = GetProcessorBaseMissingClassPath();
			const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("UnresolvedClass"), MissingClass);
			const TSharedPtr<FProcessorBaseCaptionOutcome> Outcome = RunProcessorBaseCaptionRequest(*this, Processor, Asset, /*bUseSlowPath=*/true);
			if (!Outcome)
			{
				return false;
			}
			TestFalse(TEXT("An asset whose class does not resolve generates no caption request"), Outcome->bHasGeneratedCaptionRequest);
			TestEqual(TEXT("An asset whose class does not resolve is a pre-processor failure"), Outcome->Reason, EAssetIndexFailureReason::PreProcessor);
			TestTrue(TEXT("The failure names the unresolved class"), Outcome->ErrorMessage.Contains(MissingClass.ToString()));
			TestEqual(TEXT("An unloadable asset's graph is not asked for"), Processor->GraphJsonCallCount.load(), 0);
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseFindCustomThumbnailTest,
		"System.SemanticSearch.ProcessorBase.FindCustomThumbnailTexture",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseFindCustomThumbnailTest::RunTest(const FString& Parameters)
	{
		const FAssetData Asset = MakeProcessorBaseSyntheticAsset(TEXT("CustomThumbnail"), UObject::StaticClass()->GetClassPathName());
		TestFalse(TEXT("An asset without the custom thumbnail tag has no custom thumbnail"), FindCustomThumbnailTexture(Asset).IsValid());
		TestFalse(TEXT("A custom thumbnail tag naming an unregistered asset means no custom thumbnail"),
			FindCustomThumbnailTexture(MakeProcessorBaseCustomThumbnailAsset(Asset, ProcessorBaseMissingTextureTag)).IsValid());

		const FAssetData Texture = IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(ProcessorBaseDefaultTexturePath), true);
		if (!Texture.IsValid())
		{
			AddInfo(TEXT("Skipped the tagged lookup: the engine default texture is not registered on disk."));
			return true;
		}
		const FAssetData Found = FindCustomThumbnailTexture(MakeProcessorBaseCustomThumbnailAsset(Asset, ProcessorBaseDefaultTextureTag));
		TestTrue(TEXT("A custom thumbnail tag yields the texture it names"), Found.IsValid() && Found.GetSoftObjectPath() == Texture.GetSoftObjectPath());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseThumbnailHashTest,
		"System.SemanticSearch.ProcessorBase.ThumbnailHashFollowsCustomThumbnail",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseThumbnailHashTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		if (ProcessorBaseLacksSavedPackageVersions(Cube))
		{
			AddInfo(TEXT("Skipped: engine packages have no saved versions in this editor."));
			return true;
		}
		if (!TestFalse(TEXT("The fixture asset has no custom thumbnail of its own"), FindCustomThumbnailTexture(Cube).IsValid()))
		{
			return false;
		}
		const FAssetData DefaultTextureCube = MakeProcessorBaseCustomThumbnailAsset(Cube, ProcessorBaseDefaultTextureTag);
		const FAssetData BlackTextureCube = MakeProcessorBaseCustomThumbnailAsset(Cube, ProcessorBaseBlackTextureTag);
		if (!FindCustomThumbnailTexture(DefaultTextureCube).IsValid() || !FindCustomThumbnailTexture(BlackTextureCube).IsValid())
		{
			AddInfo(TEXT("Skipped: the engine textures used as custom thumbnails are not registered on disk."));
			return true;
		}

		const FProcessorBaseThumbnailProcessor Thumbnail;
		const TOptional<FBlake3Hash> Untagged = HashProcessorBaseAsset(Thumbnail, Cube);
		TestTrue(TEXT("Without a custom thumbnail the hash matches the default asset hash"),
			AreProcessorBaseHashesEqual(Untagged, HashProcessorBaseAsset(FProcessorBasePlainProcessor(), Cube)));
		const TOptional<FBlake3Hash> DefaultTextureHash = HashProcessorBaseAsset(Thumbnail, DefaultTextureCube);
		TestTrue(TEXT("Setting a custom thumbnail changes the hash"), AreProcessorBaseHashesDifferent(Untagged, DefaultTextureHash));
		TestTrue(TEXT("The hash with a custom thumbnail is stable"), AreProcessorBaseHashesEqual(DefaultTextureHash, HashProcessorBaseAsset(Thumbnail, DefaultTextureCube)));
		TestTrue(TEXT("Changing the custom thumbnail changes the hash"),
			AreProcessorBaseHashesDifferent(DefaultTextureHash, HashProcessorBaseAsset(Thumbnail, BlackTextureCube)));
		TestTrue(TEXT("A custom thumbnail naming an unregistered texture keeps the hash"),
			AreProcessorBaseHashesEqual(Untagged, HashProcessorBaseAsset(Thumbnail, MakeProcessorBaseCustomThumbnailAsset(Cube, ProcessorBaseMissingTextureTag))));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseLoadPackageThumbnailTest,
		"System.SemanticSearch.ProcessorBase.LoadPackageThumbnail",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseLoadPackageThumbnailTest::RunTest(const FString& Parameters)
	{
		FAssetMedia Media;
		FString Error;
		TestFalse(TEXT("An asset whose package does not exist has no package thumbnail"),
			LoadPackageThumbnail(MakeProcessorBaseSyntheticAsset(TEXT("NoPackage"), UObject::StaticClass()->GetClassPathName()), Media, Error));
		TestFalse(TEXT("A missing package reports why it has no package thumbnail"), Error.IsEmpty());

		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		const FAssetData NotInPackage(Cube.PackageName, Cube.PackagePath, FName(TEXT("SemanticSearchProcessorBaseTestNotInPackage")), Cube.AssetClassPath);
		Media = FAssetMedia();
		Error.Reset();
		TestFalse(TEXT("An object without a thumbnail in an existing package has no package thumbnail"), LoadPackageThumbnail(NotInPackage, Media, Error));
		TestFalse(TEXT("An object without a saved thumbnail reports why it has no package thumbnail"), Error.IsEmpty());

		for (const TCHAR* const ShapeName : {TEXT("Cube"), TEXT("Cone"), TEXT("Cylinder"), TEXT("Plane"), TEXT("Sphere")})
		{
			const FAssetData Shape = GetBasicShapeAsset(ShapeName);
			FAssetMedia ShapeMedia;
			FString ShapeError;
			if (Shape.IsValid() && LoadPackageThumbnail(Shape, ShapeMedia, ShapeError))
			{
				TestTrue(TEXT("A loaded package thumbnail is an image"), ShapeMedia.MimeType.StartsWith(TEXT("image/")));
				TestTrue(TEXT("A loaded package thumbnail has image bytes"), ShapeMedia.Data.Num() > 0);
				TestTrue(TEXT("A loaded package thumbnail reports no error"), ShapeError.IsEmpty());
				return true;
			}
		}
		AddInfo(TEXT("Skipped the successful load: no basic shape has a thumbnail saved in its package in this editor."));
		return true;
	}

	/** A basic shape and the thumbnail saved in its package. */
	struct FProcessorBaseShapeThumbnail
	{
		FAssetData Shape;
		FAssetMedia Media;
	};

	/** The uncooked basic shapes whose packages hold a saved thumbnail; none where engine packages are cooked. */
	static TArray<FProcessorBaseShapeThumbnail> GetProcessorBaseShapeThumbnails()
	{
		TArray<FProcessorBaseShapeThumbnail> Thumbnails;
		for (const TCHAR* const ShapeName : {TEXT("Cube"), TEXT("Cone"), TEXT("Cylinder"), TEXT("Plane"), TEXT("Sphere")})
		{
			FProcessorBaseShapeThumbnail Thumbnail;
			Thumbnail.Shape = GetBasicShapeAsset(ShapeName);
			FString Error;
			if (Thumbnail.Shape.IsValid() && !Thumbnail.Shape.HasAnyPackageFlags(PKG_Cooked) && LoadPackageThumbnail(Thumbnail.Shape, Thumbnail.Media, Error))
			{
				Thumbnails.Add(MoveTemp(Thumbnail));
			}
		}
		return Thumbnails;
	}

	static FAssetData MakeProcessorBaseCookedAsset(const FAssetData& Asset)
	{
		FAssetData Cooked = Asset;
		Cooked.PackageFlags |= PKG_Cooked;
		return Cooked;
	}

	/** Checks that Outcome is a caption request for Asset carrying ExpectedMedia as its only media. */
	static void TestProcessorBaseThumbnailCaption(
		FAutomationTestBase& Test,
		const TCHAR* Case,
		const FProcessorBaseCaptionOutcome& Outcome,
		const FAssetData& Asset,
		const FAssetMedia& ExpectedMedia)
	{
		Test.TestEqual(FString::Printf(TEXT("%s completes once"), Case), Outcome.CallCount.load(), 1);
		Test.TestTrue(FString::Printf(TEXT("%s generates a caption request"), Case), Outcome.bHasGeneratedCaptionRequest);
		Test.TestTrue(FString::Printf(TEXT("%s reports no error"), Case), Outcome.ErrorMessage.IsEmpty());
		Test.TestEqual(FString::Printf(TEXT("%s reports no failure"), Case), Outcome.Reason, EAssetIndexFailureReason::None);
		Test.TestEqual(FString::Printf(TEXT("%s names the asset"), Case), Outcome.CaptionRequest.AssetPath, Asset.GetObjectPathString());
		Test.TestEqual(FString::Printf(TEXT("%s names the asset class"), Case), Outcome.CaptionRequest.AssetType, Asset.AssetClassPath.ToString());
		if (Test.TestEqual(FString::Printf(TEXT("%s sends one image"), Case), Outcome.CaptionRequest.AssetMedia.Num(), 1))
		{
			const FAssetMedia& Media = Outcome.CaptionRequest.AssetMedia[0];
			Test.TestEqual(FString::Printf(TEXT("%s sends the expected image type"), Case), Media.MimeType, ExpectedMedia.MimeType);
			Test.TestTrue(FString::Printf(TEXT("%s sends the expected thumbnail"), Case), Media.Data == ExpectedMedia.Data);
		}
	}

	static void TestProcessorBaseThumbnailFailure(FAutomationTestBase& Test, const TCHAR* Case, const FProcessorBaseCaptionOutcome& Outcome, const FString& ExpectedError)
	{
		Test.TestEqual(FString::Printf(TEXT("%s completes once"), Case), Outcome.CallCount.load(), 1);
		Test.TestFalse(FString::Printf(TEXT("%s generates no caption request"), Case), Outcome.bHasGeneratedCaptionRequest);
		Test.TestEqual(FString::Printf(TEXT("%s is a pre-processor failure"), Case), Outcome.Reason, EAssetIndexFailureReason::PreProcessor);
		Test.TestEqual(FString::Printf(TEXT("%s explains the failure"), Case), Outcome.ErrorMessage, ExpectedError);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseThumbnailFastPathTest,
		"System.SemanticSearch.ProcessorBase.ThumbnailCaptionPrefersCustomThumbnail",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseThumbnailFastPathTest::RunTest(const FString& Parameters)
	{
		const FProcessorBaseThumbnailProcessor Processor;
		// The uncooked fast path completes on the calling thread, so a local request owner outlives it.
		const auto RunFastPath = [&Processor](const FAssetData& Asset)
		{
			const TSharedRef<FProcessorBaseCaptionOutcome> Outcome = MakeShared<FProcessorBaseCaptionOutcome>();
			DerivedData::FRequestOwner Owner(DerivedData::EPriority::Normal);
			Processor.GenerateCaptionRequest(MakeShared<FAssetData>(Asset), /*bUseSlowPath=*/false, Owner, MakeProcessorBaseCaptionCallback(Outcome));
			return Outcome;
		};

		const FAssetData NoPackage = MakeProcessorBaseSyntheticAsset(TEXT("NoThumbnail"), UObject::StaticClass()->GetClassPathName());
		const TSharedRef<FProcessorBaseCaptionOutcome> Failed = RunFastPath(NoPackage);
		TestProcessorBaseThumbnailFailure(*this, TEXT("An asset without a package thumbnail"), *Failed,
			FString::Printf(TEXT("Package %s does not exist"), *NoPackage.PackageName.ToString()));

		const TArray<FProcessorBaseShapeThumbnail> Thumbnails = GetProcessorBaseShapeThumbnails();
		if (Thumbnails.Num() < 2)
		{
			AddInfo(TEXT("Skipped the thumbnail captions: fewer than two basic shapes have a thumbnail saved in their package in this editor."));
			return true;
		}
		const FProcessorBaseShapeThumbnail& Own = Thumbnails[0];
		const FProcessorBaseShapeThumbnail& Custom = Thumbnails[1];
		if (!TestFalse(TEXT("The two shapes have different thumbnails"), Own.Media.Data == Custom.Media.Data))
		{
			return false;
		}

		TestProcessorBaseThumbnailCaption(*this, TEXT("An asset without a custom thumbnail"), *RunFastPath(Own.Shape), Own.Shape, Own.Media);
		const FAssetData Tagged = MakeProcessorBaseCustomThumbnailAsset(Own.Shape, *Custom.Shape.GetExportTextName());
		TestProcessorBaseThumbnailCaption(*this, TEXT("An asset with a custom thumbnail"), *RunFastPath(Tagged), Own.Shape, Custom.Media);
		return true;
	}

	/**
	 * A processor and the caption requests a latent test waits for. The processor's deferred work keeps references to the
	 * processor and the request owners, so the latent command holds this after RunTest returns.
	 */
	struct FProcessorBaseLatentCaptionRun : public FNoncopyable
	{
		// Debug captures would write image folders under Saved.
		FScopedConsoleVariable Debug{TEXT("SemanticSearch.CaptureVisuals.Debug"), TEXT("0")};
		TUniquePtr<FProcessorBaseThumbnailProcessor> Processor = MakeUnique<FProcessorBaseThumbnailProcessor>();
		TArray<TUniquePtr<DerivedData::FRequestOwner>> Owners;
		TArray<TSharedRef<FProcessorBaseCaptionOutcome>> Outcomes;
		double StartTime = FPlatformTime::Seconds();

		TSharedRef<FProcessorBaseCaptionOutcome> Start(const FAssetData& Asset, bool bUseSlowPath)
		{
			const TSharedRef<FProcessorBaseCaptionOutcome> Outcome = MakeShared<FProcessorBaseCaptionOutcome>();
			DerivedData::FRequestOwner& Owner = *Owners.Add_GetRef(MakeUnique<DerivedData::FRequestOwner>(DerivedData::EPriority::Normal));
			Processor->GenerateCaptionRequest(MakeShared<FAssetData>(Asset), bUseSlowPath, Owner, MakeProcessorBaseCaptionCallback(Outcome));
			Outcomes.Add(Outcome);
			return Outcome;
		}

		/**
		 * Returns false while a request is still running and the 10 s deadline has not passed. Waits for the request
		 * owners once every request completed. On timeout, reports an error and leaks the processor and the owners on
		 * purpose, because a late completion would still use them.
		 */
		bool IsDone(FAutomationTestBase& Test)
		{
			bool bAllCompleted = true;
			for (const TSharedRef<FProcessorBaseCaptionOutcome>& Outcome : Outcomes)
			{
				bAllCompleted &= Outcome->bCompleted.load(std::memory_order_acquire);
			}
			if (bAllCompleted)
			{
				// The worker that completed a request may still hold its request barrier.
				for (const TUniquePtr<DerivedData::FRequestOwner>& Owner : Owners)
				{
					Owner->Wait();
				}
				return true;
			}
			if (FPlatformTime::Seconds() - StartTime < 10.0)
			{
				return false;
			}
			Test.AddError(TEXT("Every caption request completes within 10 seconds."));
			(void)Processor.Release();
			for (TUniquePtr<DerivedData::FRequestOwner>& Owner : Owners)
			{
				(void)Owner.Release();
			}
			return true;
		}

		bool HasTimedOut() const
		{
			return !Processor.IsValid();
		}
	};

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseCookedThumbnailTest,
		"System.SemanticSearch.ProcessorBase.CookedThumbnailCaptionPrefersCustomThumbnail",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseCookedThumbnailTest::RunTest(const FString& Parameters)
	{
		const TSharedRef<FProcessorBaseLatentCaptionRun> Run = MakeShared<FProcessorBaseLatentCaptionRun>();
		const FAssetData NoPackage = MakeProcessorBaseCookedAsset(MakeProcessorBaseSyntheticAsset(TEXT("CookedNoThumbnail"), UObject::StaticClass()->GetClassPathName()));
		const TSharedRef<FProcessorBaseCaptionOutcome> Failed = Run->Start(NoPackage, /*bUseSlowPath=*/false);

		// Marking an uncooked shape cooked takes the cooked branch, whose loader reads the package before the external cache.
		const TArray<FProcessorBaseShapeThumbnail> Thumbnails = GetProcessorBaseShapeThumbnails();
		TSharedPtr<FProcessorBaseCaptionOutcome> Untagged;
		TSharedPtr<FProcessorBaseCaptionOutcome> Tagged;
		if (Thumbnails.Num() >= 2 && TestFalse(TEXT("The two shapes have different thumbnails"), Thumbnails[0].Media.Data == Thumbnails[1].Media.Data))
		{
			const FAssetData CookedShape = MakeProcessorBaseCookedAsset(Thumbnails[0].Shape);
			Untagged = Run->Start(CookedShape, /*bUseSlowPath=*/false);
			Tagged = Run->Start(MakeProcessorBaseCustomThumbnailAsset(CookedShape, *Thumbnails[1].Shape.GetExportTextName()), /*bUseSlowPath=*/false);
		}
		else
		{
			AddInfo(TEXT("Skipped the cooked thumbnail captions: fewer than two basic shapes have a thumbnail saved in their package in this editor."));
		}

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Run, Failed, Untagged, Tagged, Thumbnails]()
		{
			if (!Run->IsDone(*this))
			{
				return false;
			}
			if (Run->HasTimedOut())
			{
				return true;
			}
			TestProcessorBaseThumbnailFailure(*this, TEXT("A cooked asset without a cached thumbnail"), *Failed,
				FString(TEXT("Couldn't fetch a cached thumbnail for the cooked asset")));
			if (Untagged && Tagged)
			{
				TestProcessorBaseThumbnailCaption(*this, TEXT("A cooked asset without a custom thumbnail"), *Untagged, Thumbnails[0].Shape, Thumbnails[0].Media);
				TestProcessorBaseThumbnailCaption(*this, TEXT("A cooked asset with a custom thumbnail"), *Tagged, Thumbnails[0].Shape, Thumbnails[1].Media);
			}
			return true;
		}));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FProcessorBaseThumbnailSlowPathFailuresTest,
		"System.SemanticSearch.ProcessorBase.ThumbnailSlowPathFailures",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FProcessorBaseThumbnailSlowPathFailuresTest::RunTest(const FString& Parameters)
	{
		const TSharedRef<FProcessorBaseLatentCaptionRun> Run = MakeShared<FProcessorBaseLatentCaptionRun>();
		const FTopLevelAssetPath MissingClass = GetProcessorBaseMissingClassPath();
		const TSharedRef<FProcessorBaseCaptionOutcome> Unresolved = Run->Start(MakeProcessorBaseSyntheticAsset(TEXT("SlowPathUnresolvedClass"), MissingClass), /*bUseSlowPath=*/true);

		TSharedPtr<FProcessorBaseCaptionOutcome> Unsupported;
		const FAssetData Material = IAssetRegistry::GetChecked().GetAssetByObjectPath(
			FSoftObjectPath(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial")), true);
		if (!Material.IsValid())
		{
			AddInfo(TEXT("Skipped the unsupported type: the basic shape material is not registered on disk."));
		}
		else if (!SkipIfAssetsHidden(*this, {Material}))
		{
			Unsupported = Run->Start(Material, /*bUseSlowPath=*/true);
		}

		TSharedPtr<FProcessorBaseCaptionOutcome> NoRender;
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (FApp::CanEverRender())
		{
			AddInfo(TEXT("Skipped the capture failure: with rendering, the orbit capture succeeds, which the rendering tests cover."));
		}
		else if (TestTrue(TEXT("The Cube fixture asset is registered"), Cube.IsValid()) && !SkipIfAssetsHidden(*this, {Cube}))
		{
			NoRender = Run->Start(Cube, /*bUseSlowPath=*/true);
		}

		ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, Run, Unresolved, Unsupported, NoRender, MissingClass]()
		{
			if (!Run->IsDone(*this))
			{
				return false;
			}
			if (Run->HasTimedOut())
			{
				return true;
			}
			TestFalse(TEXT("An asset whose class does not resolve generates no caption request"), Unresolved->bHasGeneratedCaptionRequest);
			TestEqual(TEXT("An asset whose class does not resolve is a pre-processor failure"), Unresolved->Reason, EAssetIndexFailureReason::PreProcessor);
			TestTrue(TEXT("The failure names the unresolved class"), Unresolved->ErrorMessage.Contains(MissingClass.ToString()));
			TestEqual(TEXT("An asset whose class does not resolve completes once"), Unresolved->CallCount.load(), 1);
			if (Unsupported)
			{
				TestProcessorBaseThumbnailFailure(*this, TEXT("A loaded asset that is not a mesh"), *Unsupported, FString(TEXT("Unsupported asset type for slow path")));
			}
			if (NoRender)
			{
				TestFalse(TEXT("A mesh that cannot be rendered generates no caption request"), NoRender->bHasGeneratedCaptionRequest);
				TestEqual(TEXT("A mesh that cannot be rendered is a pre-processor failure"), NoRender->Reason, EAssetIndexFailureReason::PreProcessor);
				TestFalse(TEXT("A mesh that cannot be rendered reports the capture failure"), NoRender->ErrorMessage.IsEmpty());
				TestEqual(TEXT("A mesh that cannot be rendered completes once"), NoRender->CallCount.load(), 1);
			}
			return true;
		}));
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
