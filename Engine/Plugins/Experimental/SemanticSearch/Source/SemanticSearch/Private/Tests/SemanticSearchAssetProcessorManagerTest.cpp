// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetProcessorManager.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "DerivedDataRequestOwner.h"
#include "Dom/JsonObject.h"
#include "Engine/CompositeCurveTable.h"
#include "Engine/CurveTable.h"
#include "HAL/CriticalSection.h"
#include "HybridSearchIndex.h"
#include "Interfaces/IAssetProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Interfaces/IVectorIndex.h"
#include "IO/IoHash.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "SemanticSearchDerivedDataBuilder.h"
#include "Serialization/MemoryHasher.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/TopLevelAssetPath.h"
#include "VectorIndex/PQVectorIndex.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{
	constexpr const TCHAR* AssetProcessorManagerTestPreProcessorError = TEXT("The test processor could not prepare the asset");
	constexpr const TCHAR* AssetProcessorManagerTestCaptionError = TEXT("The test caption service failed");
	constexpr const TCHAR* AssetProcessorManagerTestEmbeddingError = TEXT("The test embedding service failed");
	constexpr const TCHAR* AssetProcessorManagerTestRateLimitError = TEXT("The test service is rate limited, try again later");

	/** What the test processor does with a caption request. */
	enum class EAssetProcessorManagerTestBehavior : uint8
	{
		Succeed,
		FailPreProcessor,
		/** Fails on the fast path and succeeds on the slow path. */
		FailFastPath,
		/** Holds the completion until the test takes it. */
		Defer,
	};

	/**
	 * Processor for UCurveTable, which no built-in processor handles. Its cache keys use a GUID made per instance, so the
	 * DDC never serves entries from another run. Configure it on the game thread before submitting requests.
	 */
	class FAssetProcessorManagerTestProcessor : public IAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXT("AssetProcessorManagerTest");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *UCurveTable::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return false;
		}

		virtual TSharedPtr<FJsonObject> GetMetadata(const TSharedRef<const FAssetData>& InAsset) const override
		{
			return nullptr;
		}

		virtual bool GenerateAssetHash(const FAssetData& Asset, FMemoryHasherBlake3& Hasher) const override
		{
			FGuid Version = CacheVersion;
			FString AssetPath = Asset.GetObjectPathString();
			Hasher << Version;
			Hasher << AssetPath;
			return true;
		}

		virtual bool SupportsSlowPath() const override
		{
			return bSupportsSlowPath.load();
		}

		virtual void GenerateCaptionRequest(
			const TSharedRef<const FAssetData>& InAsset,
			bool bUseSlowPath,
			DerivedData::FRequestOwner& RequestOwner,
			FOnRequestComplete OnRequestComplete) const override
		{
			{
				FScopeLock ScopeLock(&Lock);
				SlowPathFlags.Add(bUseSlowPath);
			}

			const EAssetProcessorManagerTestBehavior CurrentBehavior = Behavior.load();
			if (CurrentBehavior == EAssetProcessorManagerTestBehavior::Defer)
			{
				FScopeLock ScopeLock(&Lock);
				DeferredCompletion = MoveTemp(OnRequestComplete);
				return;
			}

			const bool bFail = CurrentBehavior == EAssetProcessorManagerTestBehavior::FailPreProcessor
				|| (CurrentBehavior == EAssetProcessorManagerTestBehavior::FailFastPath && !bUseSlowPath);
			if (bFail)
			{
				OnRequestComplete(false, FCaptionRequest(), FString(AssetProcessorManagerTestPreProcessorError), EAssetIndexFailureReason::PreProcessor);
				return;
			}

			FCaptionRequest Request;
			Request.AssetPath = InAsset->GetObjectPathString();
			Request.AssetType = TEXT("CurveTable");
			OnRequestComplete(true, MoveTemp(Request), FString(), EAssetIndexFailureReason::None);
		}

		void Configure(EAssetProcessorManagerTestBehavior InBehavior, bool bInSupportsSlowPath = false)
		{
			Behavior = InBehavior;
			bSupportsSlowPath = bInSupportsSlowPath;
		}

		void ResetRecordedRequests()
		{
			FScopeLock ScopeLock(&Lock);
			SlowPathFlags.Reset();
		}

		/** The bUseSlowPath value of every caption request, in order. */
		TArray<bool> GetSlowPathFlags() const
		{
			FScopeLock ScopeLock(&Lock);
			return SlowPathFlags;
		}

		int32 GetRequestCount() const
		{
			FScopeLock ScopeLock(&Lock);
			return SlowPathFlags.Num();
		}

		bool HasDeferredCompletion() const
		{
			FScopeLock ScopeLock(&Lock);
			return static_cast<bool>(DeferredCompletion);
		}

		FOnRequestComplete TakeDeferredCompletion()
		{
			FScopeLock ScopeLock(&Lock);
			FOnRequestComplete Completion = MoveTemp(DeferredCompletion);
			DeferredCompletion.Reset();
			return Completion;
		}

	private:
		FGuid CacheVersion = FGuid::NewGuid();
		std::atomic<EAssetProcessorManagerTestBehavior> Behavior{EAssetProcessorManagerTestBehavior::Succeed};
		std::atomic<bool> bSupportsSlowPath{false};
		mutable FCriticalSection Lock;
		mutable TArray<bool> SlowPathFlags;
		mutable FOnRequestComplete DeferredCompletion;
	};

	/** Same as FAssetProcessorManagerTestProcessor, but also handles the subclasses of UCurveTable. */
	class FAssetProcessorManagerDerivedTestProcessor : public FAssetProcessorManagerTestProcessor
	{
	public:
		virtual bool SupportDerivedClasses() const override
		{
			return true;
		}
	};

	/** An unregistered asset description; the test processor does not need registry data to key it. */
	static FAssetData MakeAssetProcessorManagerTestAsset(const TCHAR* AssetName, const UClass* AssetClass)
	{
		const FString PackagePath = TEXT("/Game/SemanticSearchTests/AssetProcessorManager");
		FAssetData Asset;
		Asset.PackageName = FName(*(PackagePath / AssetName));
		Asset.PackagePath = FName(*PackagePath);
		Asset.AssetName = FName(AssetName);
		Asset.AssetClassPath = AssetClass->GetClassPathName();
		return Asset;
	}

	/** Registering over another processor would replace and then remove its entries, so the test class must be unused. */
	static bool IsAssetProcessorManagerTestClassFree(FAutomationTestBase& Test)
	{
		const FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		const UClass* TestClass = UCurveTable::StaticClass();
		for (const TPair<UClass*, bool>& Root : Manager.GetSupportedRootClasses())
		{
			if (Root.Key->IsChildOf(TestClass) || TestClass->IsChildOf(Root.Key))
			{
				Test.AddError(TEXT("The test processor class is not already related to a registered processor class."));
				return false;
			}
		}
		if (Manager.GetProcessorForAsset(MakeAssetProcessorManagerTestAsset(TEXT("FreeRoot"), UCurveTable::StaticClass()))
			|| Manager.GetProcessorForAsset(MakeAssetProcessorManagerTestAsset(TEXT("FreeDerived"), UCompositeCurveTable::StaticClass())))
		{
			Test.AddError(TEXT("The test processor classes have no processor before the test registers one."));
			return false;
		}
		return true;
	}

	/**
	 * Registers TProcessor for the scope. On destruction, cancels and drains every indexing request if the test submits any
	 * (CancelAllTasks also invalidates the module's own submissions), then unregisters it.
	 * Declare it after FScopedSemanticSearchIndexFixture so requests are drained before the index is restored. Game thread only.
	 */
	template<typename TProcessor>
	class TAssetProcessorManagerTestRegistration : public FNoncopyable
	{
	public:
		explicit TAssetProcessorManagerTestRegistration(FAutomationTestBase& Test, bool bInSubmitsRequests = true)
			: bSubmitsRequests(bInSubmitsRequests)
		{
			check(IsInGameThread());
			if (!IsAssetProcessorManagerTestClassFree(Test))
			{
				return;
			}
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			Manager.RegisterAssetProcessor<TProcessor>();
			bRegistered = true;
			const TSharedPtr<IAssetProcessor> Registered =
				Manager.GetProcessorForAsset(MakeAssetProcessorManagerTestAsset(TEXT("RegistrationLookup"), UCurveTable::StaticClass()));
			if (Registered && Registered->GetProcessSubBucketName() == TEXTVIEW("AssetProcessorManagerTest"))
			{
				Processor = StaticCastSharedPtr<FAssetProcessorManagerTestProcessor>(Registered);
			}
			Test.TestTrue(TEXT("The registered test processor handles its class"), Processor.IsValid());
		}

		~TAssetProcessorManagerTestRegistration()
		{
			if (!bRegistered)
			{
				return;
			}
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			if (bSubmitsRequests)
			{
				Manager.CancelAllTasks();
				if (Processor)
				{
					// A held completion keeps its build task alive; release it without completing.
					Processor->TakeDeferredCompletion();
				}
				Manager.WaitForCancellation();
			}
			Manager.UnregisterAssetProcessor<TProcessor>();
		}

		bool IsValid() const
		{
			return Processor.IsValid();
		}

		FAssetProcessorManagerTestProcessor& Get() const
		{
			return *Processor;
		}

	private:
		/** Keeps the records the test builds out of every DDC store. Destroyed after the destructor drains the requests. */
		FScopedSessionOnlyCacheForTesting SessionOnlyCache;
		TSharedPtr<FAssetProcessorManagerTestProcessor> Processor;
		bool bSubmitsRequests = true;
		bool bRegistered = false;
	};

	struct FAssetProcessorManagerTestOutcome
	{
		FAssetIndexingResult Data;
		FString Error;
		EAssetIndexFailureReason Reason = EAssetIndexFailureReason::None;
	};

	/** Collects request callbacks by asset name. Callbacks may run on any thread. */
	class FAssetProcessorManagerTestCollector
	{
	public:
		void Record(FName AssetName, FAssetIndexingResult&& Data, FString&& Error, EAssetIndexFailureReason Reason)
		{
			FScopeLock ScopeLock(&Lock);
			FAssetProcessorManagerTestOutcome& Outcome = Outcomes.FindOrAdd(AssetName);
			Outcome.Data = MoveTemp(Data);
			Outcome.Error = MoveTemp(Error);
			Outcome.Reason = Reason;
			++CallbackCount;
		}

		int32 GetCallbackCount() const
		{
			return CallbackCount.load();
		}

		/** Runs game thread tasks until Count callbacks arrived. Game thread only. */
		bool WaitForCallbacks(int32 Count) const
		{
			return PumpGameThreadUntil([this, Count]()
			{
				return CallbackCount.load() >= Count;
			});
		}

		TOptional<FAssetProcessorManagerTestOutcome> Find(FName AssetName) const
		{
			FScopeLock ScopeLock(&Lock);
			if (const FAssetProcessorManagerTestOutcome* Outcome = Outcomes.Find(AssetName))
			{
				return *Outcome;
			}
			return {};
		}

	private:
		mutable FCriticalSection Lock;
		TMap<FName, FAssetProcessorManagerTestOutcome> Outcomes;
		std::atomic<int32> CallbackCount{0};
	};

	/** A context captured like the module does, with the test provider in place of the module's provider. Game thread only. */
	static FAssetIndexingContext MakeAssetProcessorManagerTestContext(const TSharedRef<FTestEmbeddingProvider>& Provider)
	{
		FAssetIndexingContext Context = FAssetProcessorManager::Get().CaptureIndexingContext();
		Context.EmbeddingProvider = Provider;
		Context.ProviderConfigHash = Provider->GetConfigHash();
		return Context;
	}

	static bool RequestAssetProcessorManagerTestCaptionData(
		const FAssetData& Asset,
		const FAssetIndexingContext& Context,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector)
	{
		return FAssetProcessorManager::Get().GetCaptionData(Asset, Context,
			[Collector, AssetName = Asset.AssetName](FAssetCaptionResult&& Caption, FString&& Error, EAssetIndexFailureReason Reason)
			{
				FAssetIndexingResult Data;
				Data.Caption = MoveTemp(Caption.Caption);
				Data.Keywords = MoveTemp(Caption.Keywords);
				Collector->Record(AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			});
	}

	static bool RequestAssetProcessorManagerTestIndexingData(
		const FAssetData& Asset,
		const FAssetIndexingContext& Context,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		return FAssetProcessorManager::Get().GetIndexingData(Asset, Context,
			[Collector, AssetName = Asset.AssetName](FAssetIndexingResult&& Data, FString&& Error, EAssetIndexFailureReason Reason)
			{
				Collector->Record(AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	static bool RequestAssetProcessorManagerTestEmbeddingData(
		const FAssetData& Asset,
		const FAssetIndexingContext& Context,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		return FAssetProcessorManager::Get().GetEmbeddingData(Asset, Context,
			[Collector, AssetName = Asset.AssetName](FAssetEmbeddingResult&& Embedding, FString&& Error, EAssetIndexFailureReason Reason)
			{
				FAssetIndexingResult Data;
				Data.Embedding = MoveTemp(Embedding.Embedding);
				Collector->Record(AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	static bool RequestAssetProcessorManagerTestQuantizedEmbeddingData(
		const FAssetData& Asset,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		return FAssetProcessorManager::Get().GetQuantizedEmbeddingData(Asset, Context, CodebookHash,
			[Collector, AssetName = Asset.AssetName](FAssetQuantizedEmbeddingResult&& Quantized, FString&& Error, EAssetIndexFailureReason Reason)
			{
				FAssetIndexingResult Data;
				Data.QuantizedCodes = MoveTemp(Quantized.QuantizedCodes);
				Collector->Record(AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	static bool RequestAssetProcessorManagerTestQuantizedIndexingData(
		const FAssetData& Asset,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		return FAssetProcessorManager::Get().GetQuantizedIndexingData(Asset, Context, CodebookHash,
			[Collector, AssetName = Asset.AssetName](FAssetIndexingResult&& Data, FString&& Error, EAssetIndexFailureReason Reason)
			{
				Collector->Record(AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	static void RequestAssetProcessorManagerTestBatchIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		FAssetProcessorManager::Get().BatchGetIndexingData(Assets, Context,
			[Collector](const FAssetData& Asset, FAssetIndexingResult&& Data, FString&& Error, EAssetIndexFailureReason Reason)
			{
				Collector->Record(Asset.AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	static void RequestAssetProcessorManagerTestBatchQuantizedIndexingData(
		TConstArrayView<FAssetData> Assets,
		const FAssetIndexingContext& Context,
		const FIoHash& CodebookHash,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector,
		bool bBuildOnMiss = true)
	{
		FAssetProcessorManager::Get().BatchGetQuantizedIndexingData(Assets, Context, CodebookHash,
			[Collector](const FAssetData& Asset, FAssetIndexingResult&& Data, FString&& Error, EAssetIndexFailureReason Reason)
			{
				Collector->Record(Asset.AssetName, MoveTemp(Data), MoveTemp(Error), Reason);
			}, bBuildOnMiss);
	}

	/** Checks that a request for Asset failed with ExpectedError and ExpectedReason, and returned no data. */
	static void TestAssetProcessorManagerFailure(
		FAutomationTestBase& Test,
		const FAssetProcessorManagerTestCollector& Collector,
		const FAssetData& Asset,
		const TCHAR* RequestName,
		const TCHAR* ExpectedError,
		EAssetIndexFailureReason ExpectedReason)
	{
		const TOptional<FAssetProcessorManagerTestOutcome> Outcome = Collector.Find(Asset.AssetName);
		if (!Test.TestTrue(*FString::Printf(TEXT("%s reports a result for %s"), RequestName, *Asset.AssetName.ToString()), Outcome.IsSet()))
		{
			return;
		}
		Test.TestEqual(*FString::Printf(TEXT("%s passes the failure message through"), RequestName), Outcome->Error, FString(ExpectedError));
		Test.TestTrue(*FString::Printf(TEXT("%s classifies the failure by its cause"), RequestName), Outcome->Reason == ExpectedReason);
		Test.TestTrue(*FString::Printf(TEXT("%s returns no caption or embedding on failure"), RequestName),
			Outcome->Data.Caption.IsEmpty() && Outcome->Data.Keywords.IsEmpty() && Outcome->Data.Embedding.IsEmpty()
			&& Outcome->Data.QuantizedCodes.IsEmpty());
	}

	/** The getters the failure tests check besides GetIndexingData and BatchGetIndexingData. */
	enum class EAssetProcessorManagerTestRequest : uint8
	{
		Caption,
		Embedding,
		QuantizedEmbedding,
		QuantizedIndexing,
		BatchQuantizedIndexing,
	};

	struct FAssetProcessorManagerTestRequestKind
	{
		EAssetProcessorManagerTestRequest Request;
		const TCHAR* Name;
	};

	static const FAssetProcessorManagerTestRequestKind AssetProcessorManagerTestFailureRequests[] = {
		{EAssetProcessorManagerTestRequest::Caption, TEXT("GetCaptionData")},
		{EAssetProcessorManagerTestRequest::Embedding, TEXT("GetEmbeddingData")},
		{EAssetProcessorManagerTestRequest::QuantizedEmbedding, TEXT("GetQuantizedEmbeddingData")},
		{EAssetProcessorManagerTestRequest::QuantizedIndexing, TEXT("GetQuantizedIndexingData")},
		{EAssetProcessorManagerTestRequest::BatchQuantizedIndexing, TEXT("BatchGetQuantizedIndexingData")},
	};
	constexpr int32 AssetProcessorManagerTestFailureRequestCount = static_cast<int32>(UE_ARRAY_COUNT(AssetProcessorManagerTestFailureRequests));

	static FAssetData MakeAssetProcessorManagerTestRequestAsset(const TCHAR* Prefix, const FAssetProcessorManagerTestRequestKind& Kind)
	{
		return MakeAssetProcessorManagerTestAsset(*FString::Printf(TEXT("%s%s"), Prefix, Kind.Name), UCurveTable::StaticClass());
	}

	/**
	 * Requests the asset Prefix + Name through each getter of AssetProcessorManagerTestFailureRequests, the quantized ones
	 * with a codebook no index has. Each accepted request reports one callback. Returns false if a request was rejected.
	 */
	static bool RequestAssetProcessorManagerTestFailureData(
		const TCHAR* Prefix,
		const FAssetIndexingContext& Context,
		const TSharedRef<FAssetProcessorManagerTestCollector>& Collector)
	{
		const FGuid CodebookSeed = FGuid::NewGuid();
		const FIoHash CodebookHash = FIoHash::HashBuffer(&CodebookSeed, sizeof(CodebookSeed));
		bool bAccepted = true;
		for (const FAssetProcessorManagerTestRequestKind& Kind : AssetProcessorManagerTestFailureRequests)
		{
			const FAssetData Asset = MakeAssetProcessorManagerTestRequestAsset(Prefix, Kind);
			switch (Kind.Request)
			{
			case EAssetProcessorManagerTestRequest::Caption:
				bAccepted &= RequestAssetProcessorManagerTestCaptionData(Asset, Context, Collector);
				break;
			case EAssetProcessorManagerTestRequest::Embedding:
				bAccepted &= RequestAssetProcessorManagerTestEmbeddingData(Asset, Context, Collector);
				break;
			case EAssetProcessorManagerTestRequest::QuantizedEmbedding:
				bAccepted &= RequestAssetProcessorManagerTestQuantizedEmbeddingData(Asset, Context, CodebookHash, Collector);
				break;
			case EAssetProcessorManagerTestRequest::QuantizedIndexing:
				bAccepted &= RequestAssetProcessorManagerTestQuantizedIndexingData(Asset, Context, CodebookHash, Collector);
				break;
			case EAssetProcessorManagerTestRequest::BatchQuantizedIndexing:
				RequestAssetProcessorManagerTestBatchQuantizedIndexingData(TArray<FAssetData>{Asset}, Context, CodebookHash, Collector);
				break;
			}
		}
		return bAccepted;
	}

	/** Checks every request RequestAssetProcessorManagerTestFailureData made for Prefix with TestAssetProcessorManagerFailure. */
	static void TestAssetProcessorManagerFailures(
		FAutomationTestBase& Test,
		const FAssetProcessorManagerTestCollector& Collector,
		const TCHAR* Prefix,
		const TCHAR* Cause,
		const TCHAR* ExpectedError,
		EAssetIndexFailureReason ExpectedReason)
	{
		for (const FAssetProcessorManagerTestRequestKind& Kind : AssetProcessorManagerTestFailureRequests)
		{
			TestAssetProcessorManagerFailure(Test, Collector, MakeAssetProcessorManagerTestRequestAsset(Prefix, Kind),
				*FString::Printf(TEXT("%s with %s"), Kind.Name, Cause), ExpectedError, ExpectedReason);
		}
	}

	/** Checks that a request for Asset succeeded with the default FTestEmbeddingProvider caption. */
	static bool TestAssetProcessorManagerCaptionSuccess(
		FAutomationTestBase& Test,
		const FAssetProcessorManagerTestCollector& Collector,
		const FAssetData& Asset,
		const TCHAR* RequestName,
		FAssetProcessorManagerTestOutcome& OutOutcome)
	{
		const TOptional<FAssetProcessorManagerTestOutcome> Outcome = Collector.Find(Asset.AssetName);
		if (!Test.TestTrue(*FString::Printf(TEXT("%s reports a result for %s"), RequestName, *Asset.AssetName.ToString()), Outcome.IsSet()))
		{
			return false;
		}
		Test.TestTrue(*FString::Printf(TEXT("%s succeeds without an error"), RequestName), Outcome->Error.IsEmpty());
		Test.TestTrue(*FString::Printf(TEXT("%s reports no failure reason"), RequestName), Outcome->Reason == EAssetIndexFailureReason::None);
		Test.TestEqual(*FString::Printf(TEXT("%s returns the provider caption"), RequestName), Outcome->Data.Caption, FString(TEXT("test caption")));
		Test.TestTrue(*FString::Printf(TEXT("%s returns the provider keywords"), RequestName), Outcome->Data.Keywords == TArray<FString>{TEXT("test")});
		OutOutcome = *Outcome;
		return true;
	}

	static bool ContainsAssetProcessorManagerTestRoot(TConstArrayView<TPair<UClass*, bool>> Roots, const UClass* Class, bool* bOutExpanded = nullptr)
	{
		for (const TPair<UClass*, bool>& Root : Roots)
		{
			if (Root.Key == Class)
			{
				if (bOutExpanded)
				{
					*bOutExpanded = Root.Value;
				}
				return true;
			}
		}
		return false;
	}

	/** Checks that neither test class is reported by any registry query, as before registration. */
	static void TestAssetProcessorManagerClassesUnregistered(FAutomationTestBase& Test, const FAssetData& RootAsset, const FAssetData& DerivedAsset)
	{
		const FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		Test.TestNull(TEXT("Unregistering removes the processor of the class"), Manager.GetProcessorForAsset(RootAsset).Get());
		Test.TestNull(TEXT("Unregistering removes the processor of the subclasses"), Manager.GetProcessorForAsset(DerivedAsset).Get());
		const TSet<FName> Names = Manager.GetSupportedClassNames();
		Test.TestFalse(TEXT("Unregistering removes the class name"), Names.Contains(UCurveTable::StaticClass()->GetFName()));
		Test.TestFalse(TEXT("Unregistering removes the subclass name"), Names.Contains(UCompositeCurveTable::StaticClass()->GetFName()));
		Test.TestFalse(TEXT("Unregistering removes the root class"),
			ContainsAssetProcessorManagerTestRoot(Manager.GetSupportedRootClasses(), UCurveTable::StaticClass()));
		const FARFilter Filter = Manager.MakeSupportedAssetFilter();
		Test.TestFalse(TEXT("Unregistering removes the class from the supported filter"),
			Filter.ClassPaths.Contains(UCurveTable::StaticClass()->GetClassPathName()));
		Test.TestFalse(TEXT("Unregistering removes the subclass from the supported filter"),
			Filter.ClassPaths.Contains(UCompositeCurveTable::StaticClass()->GetClassPathName()));
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerExactClassRegistryTest,
		"System.SemanticSearch.AssetProcessorManager.Registry.ExactClass",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerExactClassRegistryTest::RunTest(const FString& Parameters)
	{
		const FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		const FAssetData RootAsset = MakeAssetProcessorManagerTestAsset(TEXT("ExactRoot"), UCurveTable::StaticClass());
		const FAssetData DerivedAsset = MakeAssetProcessorManagerTestAsset(TEXT("ExactDerived"), UCompositeCurveTable::StaticClass());
		FAssetData UnknownAsset = RootAsset;
		UnknownAsset.AssetClassPath = FTopLevelAssetPath(FName(TEXT("/Script/SemanticSearchTests")), FName(TEXT("AssetProcessorManagerTestMissingClass")));
		TestNull(TEXT("An asset class without a processor has no processor"), Manager.GetProcessorForAsset(UnknownAsset).Get());
		{
			TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this, false);
			if (!Registration.IsValid())
			{
				return false;
			}
			const IAssetProcessor* Processor = &Registration.Get();
			TestTrue(TEXT("The registered class resolves to its processor"), Manager.GetProcessorForAsset(RootAsset).Get() == Processor);
			TestNull(TEXT("A subclass has no processor when the processor does not support derived classes"),
				Manager.GetProcessorForAsset(DerivedAsset).Get());
			TestNull(TEXT("An unrelated class still has no processor"), Manager.GetProcessorForAsset(UnknownAsset).Get());

			const TSet<FName> Names = Manager.GetSupportedClassNames();
			TestTrue(TEXT("The supported class names include the registered class"), Names.Contains(UCurveTable::StaticClass()->GetFName()));
			TestFalse(TEXT("The supported class names exclude subclasses the processor does not handle"),
				Names.Contains(UCompositeCurveTable::StaticClass()->GetFName()));

			const TArray<TPair<UClass*, bool>> Roots = Manager.GetSupportedRootClasses();
			bool bExpanded = true;
			TestTrue(TEXT("The root classes include the registered class"),
				ContainsAssetProcessorManagerTestRoot(Roots, UCurveTable::StaticClass(), &bExpanded));
			TestFalse(TEXT("The root class reports that its subclasses are not handled"), bExpanded);
			TestFalse(TEXT("The root classes exclude unhandled subclasses"),
				ContainsAssetProcessorManagerTestRoot(Roots, UCompositeCurveTable::StaticClass()));

			const FARFilter Filter = Manager.MakeSupportedAssetFilter();
			TestTrue(TEXT("The supported filter matches the registered class"), Filter.ClassPaths.Contains(UCurveTable::StaticClass()->GetClassPathName()));
			TestFalse(TEXT("The supported filter excludes unhandled subclasses"),
				Filter.ClassPaths.Contains(UCompositeCurveTable::StaticClass()->GetClassPathName()));
			TestFalse(TEXT("The supported filter lists classes exactly instead of recursively"), Filter.bRecursiveClasses);
			TestTrue(TEXT("The supported filter only matches on-disk assets"), Filter.bIncludeOnlyOnDiskAssets);
		}
		TestAssetProcessorManagerClassesUnregistered(*this, RootAsset, DerivedAsset);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerDerivedClassRegistryTest,
		"System.SemanticSearch.AssetProcessorManager.Registry.DerivedClasses",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerDerivedClassRegistryTest::RunTest(const FString& Parameters)
	{
		const FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		const FAssetData RootAsset = MakeAssetProcessorManagerTestAsset(TEXT("DerivedRoot"), UCurveTable::StaticClass());
		const FAssetData DerivedAsset = MakeAssetProcessorManagerTestAsset(TEXT("DerivedChild"), UCompositeCurveTable::StaticClass());
		{
			TAssetProcessorManagerTestRegistration<FAssetProcessorManagerDerivedTestProcessor> Registration(*this, false);
			if (!Registration.IsValid())
			{
				return false;
			}
			const IAssetProcessor* Processor = &Registration.Get();
			TestTrue(TEXT("The registered class resolves to its processor"), Manager.GetProcessorForAsset(RootAsset).Get() == Processor);
			TestTrue(TEXT("A subclass resolves to the processor of its registered base class"),
				Manager.GetProcessorForAsset(DerivedAsset).Get() == Processor);

			const TSet<FName> Names = Manager.GetSupportedClassNames();
			TestTrue(TEXT("The supported class names include the registered class"), Names.Contains(UCurveTable::StaticClass()->GetFName()));
			TestTrue(TEXT("The supported class names include handled subclasses"), Names.Contains(UCompositeCurveTable::StaticClass()->GetFName()));

			const TArray<TPair<UClass*, bool>> Roots = Manager.GetSupportedRootClasses();
			bool bExpanded = false;
			TestTrue(TEXT("The root classes include the registered class"),
				ContainsAssetProcessorManagerTestRoot(Roots, UCurveTable::StaticClass(), &bExpanded));
			TestTrue(TEXT("The root class reports that its subclasses are handled"), bExpanded);
			TestFalse(TEXT("The root classes are not expanded to subclasses"),
				ContainsAssetProcessorManagerTestRoot(Roots, UCompositeCurveTable::StaticClass()));

			const FARFilter Filter = Manager.MakeSupportedAssetFilter();
			TestTrue(TEXT("The supported filter matches the registered class"), Filter.ClassPaths.Contains(UCurveTable::StaticClass()->GetClassPathName()));
			TestTrue(TEXT("The supported filter matches handled subclasses"),
				Filter.ClassPaths.Contains(UCompositeCurveTable::StaticClass()->GetClassPathName()));
		}
		TestAssetProcessorManagerClassesUnregistered(*this, RootAsset, DerivedAsset);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerPreProcessorFailureTest,
		"System.SemanticSearch.AssetProcessorManager.FailureReason.PreProcessor",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerPreProcessorFailureTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		Registration.Get().Configure(EAssetProcessorManagerTestBehavior::FailPreProcessor);
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		const FAssetData Single = MakeAssetProcessorManagerTestAsset(TEXT("PreProcessorSingle"), UCurveTable::StaticClass());
		const TArray<FAssetData> Batch{
			MakeAssetProcessorManagerTestAsset(TEXT("PreProcessorBatchA"), UCurveTable::StaticClass()),
			MakeAssetProcessorManagerTestAsset(TEXT("PreProcessorBatchB"), UCurveTable::StaticClass())};
		if (!TestTrue(TEXT("The indexing request is accepted"), RequestAssetProcessorManagerTestIndexingData(Single, Context, Collector)))
		{
			return false;
		}
		RequestAssetProcessorManagerTestBatchIndexingData(Batch, Context, Collector);
		if (!TestTrue(TEXT("Every other getter accepts its request"), RequestAssetProcessorManagerTestFailureData(TEXT("PreProcessor"), Context, Collector)))
		{
			return false;
		}
		const int32 ExpectedCallbacks = 3 + AssetProcessorManagerTestFailureRequestCount;
		if (!TestTrue(TEXT("Every request completes"), Collector->WaitForCallbacks(ExpectedCallbacks)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), ExpectedCallbacks);
		TestAssetProcessorManagerFailure(*this, *Collector, Single, TEXT("GetIndexingData"),
			AssetProcessorManagerTestPreProcessorError, EAssetIndexFailureReason::PreProcessor);
		for (const FAssetData& Asset : Batch)
		{
			TestAssetProcessorManagerFailure(*this, *Collector, Asset, TEXT("BatchGetIndexingData"),
				AssetProcessorManagerTestPreProcessorError, EAssetIndexFailureReason::PreProcessor);
		}
		TestAssetProcessorManagerFailures(*this, *Collector, TEXT("PreProcessor"), TEXT("a processor error"),
			AssetProcessorManagerTestPreProcessorError, EAssetIndexFailureReason::PreProcessor);
		TestEqual(TEXT("A processor failure does not reach the caption provider"), Provider->CaptionRequestCount.load(), 0);
		TestEqual(TEXT("A processor failure does not reach the embedding provider"), Provider->EmbeddingRequestCount.load(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerProviderFailureTest,
		"System.SemanticSearch.AssetProcessorManager.FailureReason.Provider",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerProviderFailureTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}

		const TSharedRef<FTestEmbeddingProvider> CaptionProvider = MakeShared<FTestEmbeddingProvider>(2, 0xCA9u);
		CaptionProvider->MakeCaption = [](const FCaptionRequest&)
		{
			FCaptionResponse Response;
			Response.ErrorMessage = AssetProcessorManagerTestCaptionError;
			Response.FailureReason = EAssetIndexFailureReason::Provider;
			return Response;
		};
		const TSharedRef<FTestEmbeddingProvider> EmbeddingProvider = MakeShared<FTestEmbeddingProvider>(2, 0xE3Bu);
		EmbeddingProvider->MakeEmbedding = [](FStringView)
		{
			FEmbeddingResponse Response;
			Response.ErrorMessage = AssetProcessorManagerTestEmbeddingError;
			Response.FailureReason = EAssetIndexFailureReason::Provider;
			return Response;
		};
		const FAssetIndexingContext CaptionContext = MakeAssetProcessorManagerTestContext(CaptionProvider);
		const FAssetIndexingContext EmbeddingContext = MakeAssetProcessorManagerTestContext(EmbeddingProvider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		const FAssetData CaptionSingle = MakeAssetProcessorManagerTestAsset(TEXT("ProviderCaptionSingle"), UCurveTable::StaticClass());
		const TArray<FAssetData> CaptionBatch{MakeAssetProcessorManagerTestAsset(TEXT("ProviderCaptionBatch"), UCurveTable::StaticClass())};
		const FAssetData EmbeddingSingle = MakeAssetProcessorManagerTestAsset(TEXT("ProviderEmbeddingSingle"), UCurveTable::StaticClass());
		const TArray<FAssetData> EmbeddingBatch{MakeAssetProcessorManagerTestAsset(TEXT("ProviderEmbeddingBatch"), UCurveTable::StaticClass())};
		if (!TestTrue(TEXT("The caption-failure request is accepted"), RequestAssetProcessorManagerTestIndexingData(CaptionSingle, CaptionContext, Collector))
			|| !TestTrue(TEXT("The embedding-failure request is accepted"), RequestAssetProcessorManagerTestIndexingData(EmbeddingSingle, EmbeddingContext, Collector)))
		{
			return false;
		}
		RequestAssetProcessorManagerTestBatchIndexingData(CaptionBatch, CaptionContext, Collector);
		RequestAssetProcessorManagerTestBatchIndexingData(EmbeddingBatch, EmbeddingContext, Collector);
		if (!TestTrue(TEXT("Every other getter accepts its caption-failure request"),
				RequestAssetProcessorManagerTestFailureData(TEXT("ProviderCaption"), CaptionContext, Collector))
			|| !TestTrue(TEXT("Every other getter accepts its embedding-failure request"),
				RequestAssetProcessorManagerTestFailureData(TEXT("ProviderEmbedding"), EmbeddingContext, Collector)))
		{
			return false;
		}
		const int32 ExpectedCallbacks = 4 + 2 * AssetProcessorManagerTestFailureRequestCount;
		if (!TestTrue(TEXT("Every request completes"), Collector->WaitForCallbacks(ExpectedCallbacks)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), ExpectedCallbacks);
		TestAssetProcessorManagerFailures(*this, *Collector, TEXT("ProviderCaption"), TEXT("a caption error"),
			AssetProcessorManagerTestCaptionError, EAssetIndexFailureReason::Provider);
		// GetCaptionData fails on an embedding error too: the build reports one error to every waiter.
		TestAssetProcessorManagerFailures(*this, *Collector, TEXT("ProviderEmbedding"), TEXT("an embedding error"),
			AssetProcessorManagerTestEmbeddingError, EAssetIndexFailureReason::Provider);
		TestAssetProcessorManagerFailure(*this, *Collector, CaptionSingle, TEXT("GetIndexingData with a caption error"),
			AssetProcessorManagerTestCaptionError, EAssetIndexFailureReason::Provider);
		TestAssetProcessorManagerFailure(*this, *Collector, CaptionBatch[0], TEXT("BatchGetIndexingData with a caption error"),
			AssetProcessorManagerTestCaptionError, EAssetIndexFailureReason::Provider);
		TestAssetProcessorManagerFailure(*this, *Collector, EmbeddingSingle, TEXT("GetIndexingData with an embedding error"),
			AssetProcessorManagerTestEmbeddingError, EAssetIndexFailureReason::Provider);
		TestAssetProcessorManagerFailure(*this, *Collector, EmbeddingBatch[0], TEXT("BatchGetIndexingData with an embedding error"),
			AssetProcessorManagerTestEmbeddingError, EAssetIndexFailureReason::Provider);
		TestEqual(TEXT("A failed caption is not embedded"), CaptionProvider->EmbeddingRequestCount.load(), 0);
		TestTrue(TEXT("The embedding step runs after a successful caption"), EmbeddingProvider->EmbeddingRequestCount.load() > 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerRateLimitedTest,
		"System.SemanticSearch.AssetProcessorManager.FailureReason.RateLimited",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerRateLimitedTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}

		// A rate-limited response leaves FailureReason at None, as IEmbeddingProvider documents.
		const TSharedRef<FTestEmbeddingProvider> CaptionProvider = MakeShared<FTestEmbeddingProvider>(2, 0x7A1u);
		CaptionProvider->MakeCaption = [](const FCaptionRequest&)
		{
			FCaptionResponse Response;
			Response.ErrorMessage = AssetProcessorManagerTestRateLimitError;
			Response.bRateLimited = true;
			return Response;
		};
		const TSharedRef<FTestEmbeddingProvider> EmbeddingProvider = MakeShared<FTestEmbeddingProvider>(2, 0x7A2u);
		EmbeddingProvider->MakeEmbedding = [](FStringView)
		{
			FEmbeddingResponse Response;
			Response.ErrorMessage = AssetProcessorManagerTestRateLimitError;
			Response.bRateLimited = true;
			return Response;
		};
		const FAssetIndexingContext CaptionContext = MakeAssetProcessorManagerTestContext(CaptionProvider);
		const FAssetIndexingContext EmbeddingContext = MakeAssetProcessorManagerTestContext(EmbeddingProvider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		const FAssetData CaptionSingle = MakeAssetProcessorManagerTestAsset(TEXT("RateLimitedCaptionSingle"), UCurveTable::StaticClass());
		const TArray<FAssetData> CaptionBatch{MakeAssetProcessorManagerTestAsset(TEXT("RateLimitedCaptionBatch"), UCurveTable::StaticClass())};
		const FAssetData EmbeddingSingle = MakeAssetProcessorManagerTestAsset(TEXT("RateLimitedEmbeddingSingle"), UCurveTable::StaticClass());
		if (!TestTrue(TEXT("The rate-limited caption request is accepted"), RequestAssetProcessorManagerTestIndexingData(CaptionSingle, CaptionContext, Collector))
			|| !TestTrue(TEXT("The rate-limited embedding request is accepted"), RequestAssetProcessorManagerTestIndexingData(EmbeddingSingle, EmbeddingContext, Collector)))
		{
			return false;
		}
		RequestAssetProcessorManagerTestBatchIndexingData(CaptionBatch, CaptionContext, Collector);
		if (!TestTrue(TEXT("Every other getter accepts its rate-limited caption request"),
				RequestAssetProcessorManagerTestFailureData(TEXT("RateLimitedCaption"), CaptionContext, Collector))
			|| !TestTrue(TEXT("Every other getter accepts its rate-limited embedding request"),
				RequestAssetProcessorManagerTestFailureData(TEXT("RateLimitedEmbedding"), EmbeddingContext, Collector)))
		{
			return false;
		}
		const int32 ExpectedCallbacks = 3 + 2 * AssetProcessorManagerTestFailureRequestCount;
		if (!TestTrue(TEXT("Every request completes"), Collector->WaitForCallbacks(ExpectedCallbacks)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), ExpectedCallbacks);
		TestAssetProcessorManagerFailures(*this, *Collector, TEXT("RateLimitedCaption"), TEXT("a rate-limited caption"),
			AssetProcessorManagerTestRateLimitError, EAssetIndexFailureReason::None);
		TestAssetProcessorManagerFailures(*this, *Collector, TEXT("RateLimitedEmbedding"), TEXT("a rate-limited embedding"),
			AssetProcessorManagerTestRateLimitError, EAssetIndexFailureReason::None);
		TestAssetProcessorManagerFailure(*this, *Collector, CaptionSingle, TEXT("GetIndexingData with a rate-limited caption"),
			AssetProcessorManagerTestRateLimitError, EAssetIndexFailureReason::None);
		TestAssetProcessorManagerFailure(*this, *Collector, CaptionBatch[0], TEXT("BatchGetIndexingData with a rate-limited caption"),
			AssetProcessorManagerTestRateLimitError, EAssetIndexFailureReason::None);
		TestAssetProcessorManagerFailure(*this, *Collector, EmbeddingSingle, TEXT("GetIndexingData with a rate-limited embedding"),
			AssetProcessorManagerTestRateLimitError, EAssetIndexFailureReason::None);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerColdKeyNoBuildTest,
		"System.SemanticSearch.AssetProcessorManager.BuildOnMiss.ColdKeyDoesNotBuild",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerColdKeyNoBuildTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		// The processor's fresh GUID makes every key a guaranteed cache miss.
		const FAssetData Embedding = MakeAssetProcessorManagerTestAsset(TEXT("ColdEmbedding"), UCurveTable::StaticClass());
		const FAssetData Indexing = MakeAssetProcessorManagerTestAsset(TEXT("ColdIndexing"), UCurveTable::StaticClass());
		const FAssetData Quantized = MakeAssetProcessorManagerTestAsset(TEXT("ColdQuantized"), UCurveTable::StaticClass());
		const FAssetData QuantizedIndexing = MakeAssetProcessorManagerTestAsset(TEXT("ColdQuantizedIndexing"), UCurveTable::StaticClass());
		const TArray<FAssetData> Batch{MakeAssetProcessorManagerTestAsset(TEXT("ColdBatch"), UCurveTable::StaticClass())};
		const TArray<FAssetData> QuantizedBatch{MakeAssetProcessorManagerTestAsset(TEXT("ColdQuantizedBatch"), UCurveTable::StaticClass())};
		const FGuid CodebookSeed = FGuid::NewGuid();
		const FIoHash CodebookHash = FIoHash::HashBuffer(&CodebookSeed, sizeof(CodebookSeed));
		TestTrue(TEXT("GetEmbeddingData accepts a request that must not build"),
			RequestAssetProcessorManagerTestEmbeddingData(Embedding, Context, Collector, false));
		TestTrue(TEXT("GetIndexingData accepts a request that must not build"),
			RequestAssetProcessorManagerTestIndexingData(Indexing, Context, Collector, false));
		TestTrue(TEXT("GetQuantizedEmbeddingData accepts a request that must not build"),
			RequestAssetProcessorManagerTestQuantizedEmbeddingData(Quantized, Context, CodebookHash, Collector, false));
		TestTrue(TEXT("GetQuantizedIndexingData accepts a request that must not build"),
			RequestAssetProcessorManagerTestQuantizedIndexingData(QuantizedIndexing, Context, CodebookHash, Collector, false));
		RequestAssetProcessorManagerTestBatchIndexingData(Batch, Context, Collector, false);
		RequestAssetProcessorManagerTestBatchQuantizedIndexingData(QuantizedBatch, Context, CodebookHash, Collector, false);
		if (!TestTrue(TEXT("Every request completes on a cache miss"), Collector->WaitForCallbacks(6)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), 6);

		struct FColdKeyRequest
		{
			const FAssetData* Asset;
			const TCHAR* Name;
		};
		const FColdKeyRequest Requests[] = {
			{&Embedding, TEXT("GetEmbeddingData")},
			{&Indexing, TEXT("GetIndexingData")},
			{&Quantized, TEXT("GetQuantizedEmbeddingData")},
			{&QuantizedIndexing, TEXT("GetQuantizedIndexingData")},
			{&Batch[0], TEXT("BatchGetIndexingData")},
			{&QuantizedBatch[0], TEXT("BatchGetQuantizedIndexingData")},
		};
		for (const FColdKeyRequest& Request : Requests)
		{
			const TOptional<FAssetProcessorManagerTestOutcome> Outcome = Collector->Find(Request.Asset->AssetName);
			if (!TestTrue(*FString::Printf(TEXT("%s reports a result on a cache miss"), Request.Name), Outcome.IsSet()))
			{
				continue;
			}
			TestFalse(*FString::Printf(TEXT("%s reports the cache miss"), Request.Name), Outcome->Error.IsEmpty());
			TestTrue(*FString::Printf(TEXT("%s does not classify a cache miss as a failure"), Request.Name),
				Outcome->Reason == EAssetIndexFailureReason::None);
			TestTrue(*FString::Printf(TEXT("%s returns no data on a cache miss"), Request.Name),
				Outcome->Data.Caption.IsEmpty() && Outcome->Data.Embedding.IsEmpty() && Outcome->Data.QuantizedCodes.IsEmpty());
		}
		TestEqual(TEXT("A request that must not build does not run the processor"), Registration.Get().GetRequestCount(), 0);
		TestEqual(TEXT("A request that must not build does not request a caption"), Provider->CaptionRequestCount.load(), 0);
		TestEqual(TEXT("A request that must not build does not request an embedding"), Provider->EmbeddingRequestCount.load(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerQuantizedDataTest,
		"System.SemanticSearch.AssetProcessorManager.Quantized.HappyPath",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerQuantizedDataTest::RunTest(const FString& Parameters)
	{
		constexpr int32 Dimension = 2;
		FScopedSemanticSearchIndexFixture Fixture(*this, Dimension);
		if (!Fixture.IsReady())
		{
			return false;
		}

		// Codes are computed by the live index, so give it a trained codebook; the fixture restores the previous index.
		const TArray<uint8> Codebook = MakeTestPQCodebook();
		TUniquePtr<FPQVectorIndex> LiveIndex = FPQVectorIndex::DeserializeCodebook(Codebook, Dimension);
		const TUniquePtr<FPQVectorIndex> ReferenceIndex = FPQVectorIndex::DeserializeCodebook(Codebook, Dimension);
		if (!TestTrue(TEXT("The test codebook loads"), LiveIndex.IsValid() && ReferenceIndex.IsValid()))
		{
			return false;
		}
		const FIoHash CodebookHash = ReferenceIndex->GetCodebookHash();
		const TArray<float> Embedding{3.0f, 0.0f};
		const TArray<uint8> ExpectedCodes = ReferenceIndex->Quantize(Embedding, 1);
		TestEqual(TEXT("The reference encoding has one code"), ExpectedCodes.Num(), ReferenceIndex->GetCodeSize());
		Fixture.GetIndex().SetVectorIndex(TSharedPtr<IVectorIndex>(LiveIndex.Release()));
		const bool bTrained = PumpGameThreadUntil([CodebookHash]()
		{
			const FHybridSearchIndex& Index = FHybridSearchIndex::Get();
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			return Stats.bSupportsQuantization && Stats.bIsTrained && Index.GetCachedCodebookHash() == CodebookHash;
		});
		if (!TestTrue(TEXT("The live index uses the trained test codebook"), bTrained))
		{
			return false;
		}

		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(Dimension, 0x9Cu);
		Provider->MakeEmbedding = [Embedding](FStringView)
		{
			FEmbeddingResponse Response;
			Response.Embedding = Embedding;
			return Response;
		};
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		const FAssetData Float = MakeAssetProcessorManagerTestAsset(TEXT("QuantizedFloat"), UCurveTable::StaticClass());
		const FAssetData Codes = MakeAssetProcessorManagerTestAsset(TEXT("QuantizedCodes"), UCurveTable::StaticClass());
		const FAssetData Indexing = MakeAssetProcessorManagerTestAsset(TEXT("QuantizedIndexing"), UCurveTable::StaticClass());
		const TArray<FAssetData> Batch{
			MakeAssetProcessorManagerTestAsset(TEXT("QuantizedBatchA"), UCurveTable::StaticClass()),
			MakeAssetProcessorManagerTestAsset(TEXT("QuantizedBatchB"), UCurveTable::StaticClass())};
		if (!TestTrue(TEXT("GetEmbeddingData accepts the request"), RequestAssetProcessorManagerTestEmbeddingData(Float, Context, Collector))
			|| !TestTrue(TEXT("GetQuantizedEmbeddingData accepts the request"),
				RequestAssetProcessorManagerTestQuantizedEmbeddingData(Codes, Context, CodebookHash, Collector))
			|| !TestTrue(TEXT("GetQuantizedIndexingData accepts the request"),
				RequestAssetProcessorManagerTestQuantizedIndexingData(Indexing, Context, CodebookHash, Collector)))
		{
			return false;
		}
		RequestAssetProcessorManagerTestBatchQuantizedIndexingData(Batch, Context, CodebookHash, Collector);
		if (!TestTrue(TEXT("Every request completes"), Collector->WaitForCallbacks(5)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), 5);

		const TOptional<FAssetProcessorManagerTestOutcome> FloatOutcome = Collector->Find(Float.AssetName);
		if (TestTrue(TEXT("GetEmbeddingData reports a result"), FloatOutcome.IsSet()))
		{
			TestTrue(TEXT("GetEmbeddingData succeeds without an error"), FloatOutcome->Error.IsEmpty());
			TestTrue(TEXT("GetEmbeddingData returns the provider embedding"), FloatOutcome->Data.Embedding == Embedding);
		}

		const TOptional<FAssetProcessorManagerTestOutcome> CodesOutcome = Collector->Find(Codes.AssetName);
		if (TestTrue(TEXT("GetQuantizedEmbeddingData reports a result"), CodesOutcome.IsSet()))
		{
			TestTrue(TEXT("GetQuantizedEmbeddingData succeeds without an error"), CodesOutcome->Error.IsEmpty());
			TestTrue(TEXT("GetQuantizedEmbeddingData reports no failure reason"), CodesOutcome->Reason == EAssetIndexFailureReason::None);
			TestTrue(TEXT("GetQuantizedEmbeddingData returns the embedding encoded with the codebook"), CodesOutcome->Data.QuantizedCodes == ExpectedCodes);
		}

		FAssetProcessorManagerTestOutcome Outcome;
		if (TestAssetProcessorManagerCaptionSuccess(*this, *Collector, Indexing, TEXT("GetQuantizedIndexingData"), Outcome))
		{
			TestTrue(TEXT("GetQuantizedIndexingData returns the embedding encoded with the codebook"), Outcome.Data.QuantizedCodes == ExpectedCodes);
			TestTrue(TEXT("GetQuantizedIndexingData returns no float embedding"), Outcome.Data.Embedding.IsEmpty());
		}
		for (const FAssetData& Asset : Batch)
		{
			if (TestAssetProcessorManagerCaptionSuccess(*this, *Collector, Asset, TEXT("BatchGetQuantizedIndexingData"), Outcome))
			{
				TestTrue(TEXT("BatchGetQuantizedIndexingData returns the embedding encoded with the codebook"), Outcome.Data.QuantizedCodes == ExpectedCodes);
				TestTrue(TEXT("BatchGetQuantizedIndexingData returns no float embedding"), Outcome.Data.Embedding.IsEmpty());
			}
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerQuantizedUntrainedTest,
		"System.SemanticSearch.AssetProcessorManager.Quantized.UntrainedIndexIsRetryable",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerQuantizedUntrainedTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		const FSemanticSearchIndexStats Stats = Fixture.GetIndex().GetCachedIndexStats();
		if (!TestFalse(TEXT("The fixture's live index cannot quantize"), Stats.bSupportsQuantization && Stats.bIsTrained))
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();

		const FAssetData Codes = MakeAssetProcessorManagerTestAsset(TEXT("UntrainedCodes"), UCurveTable::StaticClass());
		const FAssetData Indexing = MakeAssetProcessorManagerTestAsset(TEXT("UntrainedIndexing"), UCurveTable::StaticClass());
		const FGuid CodebookSeed = FGuid::NewGuid();
		const FIoHash CodebookHash = FIoHash::HashBuffer(&CodebookSeed, sizeof(CodebookSeed));
		if (!TestTrue(TEXT("GetQuantizedEmbeddingData accepts the request"),
				RequestAssetProcessorManagerTestQuantizedEmbeddingData(Codes, Context, CodebookHash, Collector))
			|| !TestTrue(TEXT("GetQuantizedIndexingData accepts the request"),
				RequestAssetProcessorManagerTestQuantizedIndexingData(Indexing, Context, CodebookHash, Collector)))
		{
			return false;
		}
		if (!TestTrue(TEXT("Every request completes"), Collector->WaitForCallbacks(2)))
		{
			return false;
		}
		TestEqual(TEXT("Every request completes exactly once"), Collector->GetCallbackCount(), 2);
		TestTrue(TEXT("The float embedding is built before quantizing"), Provider->EmbeddingRequestCount.load() > 0);

		const TCHAR* const ExpectedError = TEXT("No trained quantized index");
		TestAssetProcessorManagerFailure(*this, *Collector, Codes, TEXT("GetQuantizedEmbeddingData without a trained index"),
			ExpectedError, EAssetIndexFailureReason::Provider);
		const TOptional<FAssetProcessorManagerTestOutcome> IndexingOutcome = Collector->Find(Indexing.AssetName);
		if (TestTrue(TEXT("GetQuantizedIndexingData reports a result"), IndexingOutcome.IsSet()))
		{
			TestEqual(TEXT("GetQuantizedIndexingData reports the untrained index"), IndexingOutcome->Error, FString(ExpectedError));
			TestTrue(TEXT("GetQuantizedIndexingData classifies an untrained index as retryable"),
				IndexingOutcome->Reason == EAssetIndexFailureReason::Provider);
			TestTrue(TEXT("GetQuantizedIndexingData returns no codes without a trained index"), IndexingOutcome->Data.QuantizedCodes.IsEmpty());
		}
		return true;
	}

	/** Runs one GetIndexingData request under Mode and returns its outcome and the processor's bUseSlowPath values. */
	static bool RunAssetProcessorManagerSlowPathCase(
		FAutomationTestBase& Test,
		FAssetProcessorManagerTestProcessor& Processor,
		ESlowPathMode Mode,
		bool bSupportsSlowPath,
		EAssetProcessorManagerTestBehavior Behavior,
		const TCHAR* AssetName,
		FAssetProcessorManagerTestOutcome& OutOutcome,
		TArray<bool>& OutSlowPathFlags)
	{
		FAssetProcessorManager::Get().SetSlowPathMode(Mode);
		Processor.Configure(Behavior, bSupportsSlowPath);
		Processor.ResetRecordedRequests();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		Test.TestTrue(*FString::Printf(TEXT("%s: the captured context carries the slow-path mode"), AssetName), Context.SlowPathMode == Mode);

		const FAssetData Asset = MakeAssetProcessorManagerTestAsset(AssetName, UCurveTable::StaticClass());
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();
		if (!Test.TestTrue(*FString::Printf(TEXT("%s: the request is accepted"), AssetName), RequestAssetProcessorManagerTestIndexingData(Asset, Context, Collector))
			|| !Test.TestTrue(*FString::Printf(TEXT("%s: the request completes"), AssetName), Collector->WaitForCallbacks(1)))
		{
			return false;
		}
		const TOptional<FAssetProcessorManagerTestOutcome> Outcome = Collector->Find(Asset.AssetName);
		if (!Test.TestTrue(*FString::Printf(TEXT("%s: the request reports a result"), AssetName), Outcome.IsSet()))
		{
			return false;
		}
		OutOutcome = *Outcome;
		OutSlowPathFlags = Processor.GetSlowPathFlags();
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerSlowPathModeTest,
		"System.SemanticSearch.AssetProcessorManager.SlowPathMode",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerSlowPathModeTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		const ESlowPathMode OriginalMode = Manager.CaptureIndexingContext().SlowPathMode;
		ON_SCOPE_EXIT
		{
			Manager.SetSlowPathMode(OriginalMode);
		};
		FAssetProcessorManagerTestProcessor& Processor = Registration.Get();
		FAssetProcessorManagerTestOutcome Outcome;
		TArray<bool> Flags;

		if (RunAssetProcessorManagerSlowPathCase(*this, Processor, ESlowPathMode::Disabled, true,
			EAssetProcessorManagerTestBehavior::FailFastPath, TEXT("SlowPathDisabled"), Outcome, Flags))
		{
			TestTrue(TEXT("Disabled mode only tries the fast path"), Flags == TArray<bool>{false});
			TestTrue(TEXT("Disabled mode reports the fast-path failure"), Outcome.Reason == EAssetIndexFailureReason::PreProcessor);
		}

		if (RunAssetProcessorManagerSlowPathCase(*this, Processor, ESlowPathMode::Force, true,
			EAssetProcessorManagerTestBehavior::FailFastPath, TEXT("SlowPathForce"), Outcome, Flags))
		{
			TestTrue(TEXT("Force mode only tries the slow path"), Flags == TArray<bool>{true});
			TestTrue(TEXT("Force mode succeeds through the slow path"), Outcome.Error.IsEmpty() && Outcome.Data.Caption == TEXT("test caption"));
		}

		if (RunAssetProcessorManagerSlowPathCase(*this, Processor, ESlowPathMode::Fallback, true,
			EAssetProcessorManagerTestBehavior::FailFastPath, TEXT("SlowPathFallback"), Outcome, Flags))
		{
			TestTrue(TEXT("Fallback mode retries on the slow path after a fast-path failure"), Flags == TArray<bool>{false, true});
			TestTrue(TEXT("Fallback mode succeeds through the slow path"), Outcome.Error.IsEmpty() && Outcome.Data.Caption == TEXT("test caption"));
		}

		if (RunAssetProcessorManagerSlowPathCase(*this, Processor, ESlowPathMode::Fallback, true,
			EAssetProcessorManagerTestBehavior::FailPreProcessor, TEXT("SlowPathFallbackBothFail"), Outcome, Flags))
		{
			TestTrue(TEXT("Fallback mode tries each path once"), Flags == TArray<bool>{false, true});
			TestTrue(TEXT("Fallback mode reports the slow-path failure"), Outcome.Reason == EAssetIndexFailureReason::PreProcessor);
			TestEqual(TEXT("Fallback mode passes the processor error through"), Outcome.Error, FString(AssetProcessorManagerTestPreProcessorError));
		}

		if (RunAssetProcessorManagerSlowPathCase(*this, Processor, ESlowPathMode::Force, false,
			EAssetProcessorManagerTestBehavior::Succeed, TEXT("SlowPathUnsupported"), Outcome, Flags))
		{
			TestTrue(TEXT("A processor without slow-path support only gets fast-path requests"), Flags == TArray<bool>{false});
			TestTrue(TEXT("A processor without slow-path support still succeeds"), Outcome.Error.IsEmpty());
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetProcessorManagerClearBuildCacheTest,
		"System.SemanticSearch.AssetProcessorManager.ClearBuildCache",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetProcessorManagerClearBuildCacheTest::RunTest(const FString& Parameters)
	{
		FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		TAssetProcessorManagerTestRegistration<FAssetProcessorManagerTestProcessor> Registration(*this);
		if (!Registration.IsValid())
		{
			return false;
		}
		FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
		FAssetProcessorManagerTestProcessor& Processor = Registration.Get();

		Manager.ClearBuildCache();
		Manager.ClearBuildCache();
		Manager.WaitForCancellation();

		Processor.Configure(EAssetProcessorManagerTestBehavior::Defer);
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>();
		const FAssetIndexingContext Context = MakeAssetProcessorManagerTestContext(Provider);
		TestTrue(TEXT("A context captured after clearing an idle build cache is current"), Manager.IsIndexingContextCurrent(Context));
		const TSharedRef<FAssetProcessorManagerTestCollector> Collector = MakeShared<FAssetProcessorManagerTestCollector>();
		const FAssetData InFlight = MakeAssetProcessorManagerTestAsset(TEXT("ClearInFlight"), UCurveTable::StaticClass());
		if (!TestTrue(TEXT("The in-flight request is accepted"), RequestAssetProcessorManagerTestIndexingData(InFlight, Context, Collector))
			|| !TestTrue(TEXT("The in-flight request reaches the processor"), PumpGameThreadUntil([&Processor]() { return Processor.HasDeferredCompletion(); })))
		{
			return false;
		}

		Manager.ClearBuildCache();
		TestFalse(TEXT("Clearing the build cache invalidates captured contexts"), Manager.IsIndexingContextCurrent(Context));
		TestTrue(TEXT("A captured context observes the cancellation"), Context.IsCanceled());
		const FAssetData Stale = MakeAssetProcessorManagerTestAsset(TEXT("ClearStale"), UCurveTable::StaticClass());
		TestFalse(TEXT("A request with a canceled context is rejected"), RequestAssetProcessorManagerTestIndexingData(Stale, Context, Collector));

		FOnRequestComplete Completion = Processor.TakeDeferredCompletion();
		if (!TestTrue(TEXT("The processor holds the in-flight completion"), static_cast<bool>(Completion)))
		{
			return false;
		}
		// The processor finishing after the cancellation must not produce data.
		Completion(true, FCaptionRequest(), FString(), EAssetIndexFailureReason::None);
		if (!TestTrue(TEXT("The canceled request completes"), Collector->WaitForCallbacks(1)))
		{
			return false;
		}
		Manager.WaitForCancellation();
		TestEqual(TEXT("The rejected request does not invoke its callback"), Collector->GetCallbackCount(), 1);
		const TOptional<FAssetProcessorManagerTestOutcome> Canceled = Collector->Find(InFlight.AssetName);
		if (TestTrue(TEXT("The canceled request reports a result"), Canceled.IsSet()))
		{
			TestFalse(TEXT("The canceled request reports an error"), Canceled->Error.IsEmpty());
			TestTrue(TEXT("A cancellation is not classified as a failure"), Canceled->Reason == EAssetIndexFailureReason::None);
			TestTrue(TEXT("The canceled request returns no caption"), Canceled->Data.Caption.IsEmpty());
		}
		TestEqual(TEXT("A canceled request does not reach the provider"), Provider->CaptionRequestCount.load(), 0);

		Processor.Configure(EAssetProcessorManagerTestBehavior::Succeed);
		const FAssetIndexingContext NewContext = MakeAssetProcessorManagerTestContext(Provider);
		TestTrue(TEXT("A context captured after clearing the build cache is current"), Manager.IsIndexingContextCurrent(NewContext));
		const FAssetData Fresh = MakeAssetProcessorManagerTestAsset(TEXT("ClearFresh"), UCurveTable::StaticClass());
		if (!TestTrue(TEXT("A request after clearing the build cache is accepted"), RequestAssetProcessorManagerTestIndexingData(Fresh, NewContext, Collector))
			|| !TestTrue(TEXT("A request after clearing the build cache completes"), Collector->WaitForCallbacks(2)))
		{
			return false;
		}
		FAssetProcessorManagerTestOutcome Outcome;
		TestAssetProcessorManagerCaptionSuccess(*this, *Collector, Fresh, TEXT("GetIndexingData after clearing the build cache"), Outcome);
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
