// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetProcessorManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryState.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "EditorFramework/AssetImportData.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HybridSearchIndex.h"
#include "IAssetTools.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IAssetProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "IO/IoHash.h"
#include "Logging/LogVerbosity.h"
#include "Misc/CString.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeLock.h"
#include "SemanticSearchDerivedDataBuilder.h"
#include "SemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/TopLevelAssetPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{
#if !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	/** Assets whose name starts with this fail in the test processor, before any provider call. */
	constexpr const TCHAR* SemanticSearchModuleIndexingPreProcessorFailurePrefix = TEXT("PreProcessorFail");

	/** Assets whose name starts with this fail in the test provider while FSemanticSearchModuleIndexingProviderControl says so. */
	constexpr const TCHAR* SemanticSearchModuleIndexingProviderFailurePrefix = TEXT("ProviderFail");

	/** The asset name of an object path such as /Game/Folder/Name.Name. */
	FString GetSemanticSearchModuleIndexingAssetWord(const FString& ObjectPath)
	{
		FString Word;
		if (!ObjectPath.Split(TEXT("."), nullptr, &Word, ESearchCase::CaseSensitive, ESearchDir::FromEnd))
		{
			Word = ObjectPath;
		}
		return Word;
	}

	/** A caption request the test processor holds back until the test releases it. */
	struct FSemanticSearchModuleIndexingHeldRequest
	{
		FCaptionRequest Request;
		FOnRequestComplete OnComplete;
	};

	/**
	 * Builds caption requests for synthetic UAssetImportData registry entries without loading or rendering anything.
	 * Fails assets named with the pre-processor prefix, and can hold requests so a test controls when they complete.
	 */
	class FSemanticSearchModuleIndexingTestProcessor : public IAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXTVIEW("ModuleIndexingTest");
		}

		virtual UClass& GetSupportedClass() const override
		{
			return *UAssetImportData::StaticClass();
		}

		virtual bool SupportDerivedClasses() const override
		{
			return false;
		}

		virtual TSharedPtr<FJsonObject> GetMetadata(const TSharedRef<const FAssetData>& InAsset) const override
		{
			return MakeShared<FJsonObject>();
		}

		virtual void GenerateCaptionRequest(const TSharedRef<const FAssetData>& InAsset, bool bUseSlowPath,
			DerivedData::FRequestOwner& RequestOwner, FOnRequestComplete OnRequestComplete) const override
		{
			++RequestCount;
			if (InAsset->AssetName.ToString().StartsWith(SemanticSearchModuleIndexingPreProcessorFailurePrefix))
			{
				OnRequestComplete(false, FCaptionRequest(), FString(TEXT("Simulated pre-processor failure.")), EAssetIndexFailureReason::PreProcessor);
				return;
			}

			FCaptionRequest Request;
			Request.AssetPath = InAsset->GetObjectPathString();
			Request.AssetType = InAsset->AssetClassPath.ToString();
			Request.Metadata = GetMetadata(InAsset);
			if (bHoldRequests.load())
			{
				FScopeLock Lock(&HeldLock);
				HeldRequests.Add(FSemanticSearchModuleIndexingHeldRequest{MoveTemp(Request), MoveTemp(OnRequestComplete)});
				return;
			}
			OnRequestComplete(true, MoveTemp(Request), FString(), EAssetIndexFailureReason::None);
		}

		int32 GetHeldRequestCount() const
		{
			FScopeLock Lock(&HeldLock);
			return HeldRequests.Num();
		}

		/** Stops holding and completes the held requests successfully, on the calling thread. */
		void ReleaseHeldRequests() const
		{
			bHoldRequests = false;
			TArray<FSemanticSearchModuleIndexingHeldRequest> Released;
			{
				FScopeLock Lock(&HeldLock);
				Released = MoveTemp(HeldRequests);
				HeldRequests.Reset();
			}
			for (FSemanticSearchModuleIndexingHeldRequest& Held : Released)
			{
				Held.OnComplete(true, MoveTemp(Held.Request), FString(), EAssetIndexFailureReason::None);
			}
		}

		/** Caption requests the indexing pipeline asked this processor for. Any thread. */
		mutable std::atomic<int32> RequestCount{0};

		/** While true, caption requests wait for ReleaseHeldRequests. */
		mutable std::atomic<bool> bHoldRequests{false};

	private:
		mutable FCriticalSection HeldLock;
		mutable TArray<FSemanticSearchModuleIndexingHeldRequest> HeldRequests;
	};

	/** Switches provider failures on and off while the provider is installed. */
	struct FSemanticSearchModuleIndexingProviderControl
	{
		std::atomic<bool> bFailProviderAssets{false};
	};

	/**
	 * A provider whose caption is the asset name and whose embedding is {1, 0} for captions starting with Alpha and
	 * {0, 1} otherwise. Its configuration hash is new on every call, so the DDC never has its results.
	 */
	TSharedRef<FTestEmbeddingProvider> MakeSemanticSearchModuleIndexingProvider(const TSharedRef<FSemanticSearchModuleIndexingProviderControl>& Control)
	{
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeShared<FTestEmbeddingProvider>(2, GetTypeHash(FGuid::NewGuid()));
		Provider->MakeCaption = [Control](const FCaptionRequest& Request)
		{
			FCaptionResponse Response;
			const FString Word = GetSemanticSearchModuleIndexingAssetWord(Request.AssetPath);
			if (Control->bFailProviderAssets.load() && Word.StartsWith(SemanticSearchModuleIndexingProviderFailurePrefix))
			{
				Response.ErrorMessage = TEXT("Simulated provider failure.");
				Response.FailureReason = EAssetIndexFailureReason::Provider;
				return Response;
			}
			Response.Caption = Word;
			Response.Keywords = {Word};
			return Response;
		};
		Provider->MakeEmbedding = [](FStringView Text)
		{
			FEmbeddingResponse Response;
			Response.Embedding = Text.StartsWith(TEXT("Alpha")) ? TArray<float>{1.0f, 0.0f} : TArray<float>{0.0f, 1.0f};
			return Response;
		};
		return Provider;
	}

	/**
	 * Everything a module indexing test needs, undone in an order that keeps the real index safe:
	 * - starts from a disabled feature, so no earlier indexing outcome is pending;
	 * - enables it on an empty Flat fixture index (FScopedSemanticSearchIndexFixture);
	 * - indexes only <Root>/Indexed (USemanticSearchSettings::IndexedPaths);
	 * - makes the module use the given provider, and registers FSemanticSearchModuleIndexingTestProcessor;
	 * - registers synthetic assets under a unique /Game root and optionally hides one of its folders.
	 * The destructor disables the feature before putting the provider back. Canceling while enabled would save the
	 * fixture index over the saved index once anything was indexed (FSemanticSearchModule::CancelIndexing, SaveIndex).
	 * Game thread only.
	 */
	class FSemanticSearchModuleIndexingEnv : public FNoncopyable
	{
	public:
		FSemanticSearchModuleIndexingEnv(FAutomationTestBase& InTest, const TSharedRef<FTestEmbeddingProvider>& InProvider)
			: Test(InTest)
			, Id(FGuid::NewGuid().ToString())
			, Root(TEXT("/Game/SemanticSearchModuleIndexingTest_") + Id)
			, DenyOwner(*(TEXT("SemanticSearchModuleIndexingTest_") + Id))
			, FeatureOff(TEXT("SemanticSearch.Enabled"), TEXT("0"))
			, Fixture(InTest, 2)
			, IndexedPathsGuard(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, MakeIndexedPaths(Root))
			, Provider(InProvider)
		{
			if (!Fixture.IsReady())
			{
				return;
			}
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			FAssetData Probe;
			Probe.AssetClassPath = UAssetImportData::StaticClass()->GetClassPathName();
			bool bClassFree = !Manager.GetProcessorForAsset(Probe).IsValid();
			for (const TPair<UClass*, bool>& RootClass : Manager.GetSupportedRootClasses())
			{
				bClassFree = bClassFree && !RootClass.Key->IsChildOf(UAssetImportData::StaticClass());
			}
			if (!bClassFree)
			{
				Test.AddError(TEXT("The test processor class already has a registered processor, which the test would replace."));
				return;
			}

			ProviderScope.Emplace(Provider);
			Manager.RegisterAssetProcessor<FSemanticSearchModuleIndexingTestProcessor>();
			bProcessorRegistered = true;
			Processor = StaticCastSharedPtr<FSemanticSearchModuleIndexingTestProcessor>(Manager.GetProcessorForAsset(Probe));
			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			bReady = Test.TestTrue(TEXT("The test processor handles the fixture asset class"), Processor.IsValid())
				&& Test.TestTrue(TEXT("The module is initialized on the fixture index"), Module.IsInitialized())
				&& Test.TestFalse(TEXT("No indexing is in progress before the test starts"), Module.IsIndexingInProgress());
		}

		~FSemanticSearchModuleIndexingEnv()
		{
			// Disabled, CancelIndexing neither saves nor keeps results; the fixture restores the CVar value and flags.
			if (IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled")))
			{
				Enabled->Set(TEXT("0"), ECVF_SetByConsole);
				IConsoleManager::Get().CallAllConsoleVariableSinks();
			}
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			if (Processor)
			{
				// Completes as a cancellation now that the feature is off, and releases the tasks the requests hold.
				Processor->ReleaseHeldRequests();
			}
			ProviderScope.Reset();
			// Drains the requests both cancellations detached, so no task keeps the processor once it is unregistered.
			Manager.WaitForCancellation();
			Processor.Reset();
			if (bProcessorRegistered)
			{
				Manager.UnregisterAssetProcessor<FSemanticSearchModuleIndexingTestProcessor>();
			}
			if (bDenyRegistered)
			{
				IAssetTools::Get().GetFolderPermissionList()->UnregisterOwner(DenyOwner);
			}
			IAssetRegistry& Registry = IAssetRegistry::GetChecked();
			for (const FName PackageName : PackageNames)
			{
				Registry.PackageDeleted(CreatePackage(*PackageName.ToString()));
			}
			if (!PackageNames.IsEmpty())
			{
				Registry.RemovePath(Root);
			}
		}

		bool IsReady() const
		{
			return bReady;
		}

		const FString& GetRoot() const
		{
			return Root;
		}

		const FScopedSemanticSearchIndexFixture& GetFixture() const
		{
			return Fixture;
		}

		FSemanticSearchModuleIndexingTestProcessor& GetProcessor() const
		{
			check(Processor);
			return *Processor;
		}

		/** An asset under <Root>/Folder. Unsupported assets have a class no processor handles. Not registered yet. */
		FAssetData MakeAsset(const TCHAR* Folder, const TCHAR* Name, bool bSupported = true) const
		{
			const FString PackagePath = Root / Folder;
			FAssetData Asset;
			Asset.PackagePath = FName(*PackagePath);
			Asset.PackageName = FName(*(PackagePath / Name));
			Asset.AssetName = FName(Name);
			Asset.AssetClassPath = bSupported ? UAssetImportData::StaticClass()->GetClassPathName() : UObject::StaticClass()->GetClassPathName();
			return Asset;
		}

		/** Adds the assets to the asset registry with a saved package version, which indexing keys its results on. */
		bool RegisterAssets(const TArray<FAssetData>& Assets)
		{
			FAssetRegistryState RegistryState;
			for (const FAssetData& Asset : Assets)
			{
				RegistryState.AddAssetData(new FAssetData(Asset));
				const FString PackageString = Asset.PackageName.ToString();
				RegistryState.CreateOrGetAssetPackageData(Asset.PackageName)->SetPackageSavedHash(
					FIoHash::HashBuffer(*PackageString, PackageString.Len() * sizeof(TCHAR)));
				PackageNames.AddUnique(Asset.PackageName);
			}
			IAssetRegistry& Registry = IAssetRegistry::GetChecked();
			Registry.AppendState(RegistryState);
			bool bRegistered = true;
			for (const FAssetData& Asset : Assets)
			{
				bRegistered = bRegistered && Registry.GetAssetByObjectPath(Asset.GetSoftObjectPath(), true).IsValid();
			}
			return Test.TestTrue(TEXT("The synthetic assets are registered"), bRegistered);
		}

		/** Hides <Root>/Folder from the editor user through the AssetTools folder permission list. */
		bool HideFolder(const TCHAR* Folder)
		{
			bDenyRegistered = true;
			const FString Path = Root / Folder;
			return Test.TestTrue(TEXT("The folder deny rule is registered"),
				IAssetTools::Get().GetFolderPermissionList()->AddDenyListItem(DenyOwner, *Path));
		}

		/** Undoes every HideFolder, so the editor user can see all folders again. */
		bool ShowFolders()
		{
			return Test.TestTrue(TEXT("The folder deny rules are removed"),
				IAssetTools::Get().GetFolderPermissionList()->UnregisterOwner(DenyOwner));
		}

		/** Waits until no indexing is in progress and the index stats satisfy IsDone. Reports What on timeout. */
		bool WaitUntilIdle(const TCHAR* What, TFunctionRef<bool(const FSemanticSearchIndexStats&)> IsDone) const
		{
			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			const bool bDone = PumpGameThreadUntil([&Module, &IsDone]()
			{
				return !Module.IsIndexingInProgress() && IsDone(FHybridSearchIndex::Get().GetCachedIndexStats());
			}, 5.0);
			if (!bDone)
			{
				Test.AddError(FString::Printf(TEXT("Timed out waiting until %s."), What));
			}
			return bDone;
		}

		/** Whether the closest result for the query is exactly Expected. */
		bool SearchFinds(const TCHAR* QueryText, TArray<float> QueryEmbedding, const FAssetData& Expected) const
		{
			const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(FString(QueryText), MoveTemp(QueryEmbedding), 1);
			return Results && Results->Num() == 1 && (*Results)[0].ID == GetAssetIndexID(Expected);
		}

	private:
		static TArray<FDirectoryPath> MakeIndexedPaths(const FString& InRoot)
		{
			FDirectoryPath Indexed;
			Indexed.Path = InRoot / TEXT("Indexed");
			return {Indexed};
		}

		FAutomationTestBase& Test;
		FString Id;
		FString Root;
		FName DenyOwner;
		FScopedConsoleVariable FeatureOff;
		FScopedSemanticSearchIndexFixture Fixture;
		TGuardValue<TArray<FDirectoryPath>> IndexedPathsGuard;
		TSharedRef<FTestEmbeddingProvider> Provider;
		TOptional<FScopedModuleEmbeddingProvider> ProviderScope;
		TSharedPtr<FSemanticSearchModuleIndexingTestProcessor> Processor;
		TArray<FName> PackageNames;
		bool bProcessorRegistered = false;
		bool bDenyRegistered = false;
		bool bReady = false;
		/**
		 * Keeps the records the test builds out of every DDC store. Declared last so it covers only the test's own work: it
		 * ends after the destructor drains the requests and before the fixture turns the feature back on.
		 */
		FScopedSessionOnlyCacheForTesting SessionOnlyCache;
	};

	/** Records whether a log line containing the given text was logged while it exists, from any thread. Game thread only to construct and destroy. */
	class FSemanticSearchModuleIndexingLogWatch : public FOutputDevice
	{
	public:
		explicit FSemanticSearchModuleIndexingLogWatch(const FString& InText)
			: Text(InText)
		{
			GLog->AddOutputDevice(this);
		}

		virtual ~FSemanticSearchModuleIndexingLogWatch()
		{
			GLog->RemoveOutputDevice(this);
		}

		using FOutputDevice::Serialize;

		virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (FCString::Strstr(V, *Text))
			{
				bSeen = true;
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override
		{
			return true;
		}

		virtual bool CanBeUsedOnMultipleThreads() const override
		{
			return true;
		}

		/** Runs game thread tasks until the text was logged. Returns false on timeout. */
		bool WaitUntilSeen() const
		{
			return PumpGameThreadUntil([this]() { return bSeen.load(); }, 5.0);
		}

	private:
		const FString Text;
		std::atomic<bool> bSeen{false};
	};
#endif // !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK

#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	// The cooked editor ships an index that CancelIndexing re-applies to the current index, and its visibility rules
	// can hide /Game, so these tests skip there.
	constexpr const TCHAR* SemanticSearchModuleIndexingSkipMessage =
		TEXT("Skipped in the cooked editor: the shipped index and its visibility rules change what the fixture index holds.");
#endif

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexAssetTest,
		"System.SemanticSearch.ModuleIndexing.IndexAssetMakesAssetSearchable",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexAssetTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Alpha = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData Unsupported = Env.MakeAsset(TEXT("Indexed"), TEXT("Unsupported"), /*bSupported=*/false);
		if (!Env.RegisterAssets({Alpha}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();

		Module.IndexAsset(Unsupported);
		TestFalse(TEXT("Indexing an asset no processor handles does not start indexing"), Module.IsIndexingInProgress());

		Module.SetIndexingPending();
		Module.IndexAsset(Alpha);
		TestTrue(TEXT("Indexing is in progress as soon as IndexAsset returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the asset is indexed"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 1; }))
		{
			return false;
		}

		TestEqual(TEXT("The asset is captioned by the provider once"), Provider->CaptionRequestCount.load(), 1);
		TestEqual(TEXT("The caption is embedded by the provider once"), Provider->EmbeddingRequestCount.load(), 1);
		TestTrue(TEXT("The indexed asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, Alpha));
		TestFalse(TEXT("The pending flag clears when indexing starts, so nothing reports busy once it finishes"), Module.GetIndexStats().bIsIndexing);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexAssetsTest,
		"System.SemanticSearch.ModuleIndexing.IndexAssetsSkipsUnsupportedAssets",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexAssetsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Alpha = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData Beta = Env.MakeAsset(TEXT("Indexed"), TEXT("Beta"));
		const FAssetData Unsupported = Env.MakeAsset(TEXT("Indexed"), TEXT("Unsupported"), /*bSupported=*/false);
		if (!Env.RegisterAssets({Alpha, Beta}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();

		const TArray<FAssetData> Batch = {Alpha, Unsupported, Beta};
		Module.IndexAssets(Batch);
		TestTrue(TEXT("Indexing is in progress as soon as IndexAssets returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the batch is indexed"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 2; }))
		{
			return false;
		}

		TestEqual(TEXT("Only the supported assets reach a processor"), Env.GetProcessor().RequestCount.load(), 2);
		TestEqual(TEXT("Only the supported assets are captioned"), Provider->CaptionRequestCount.load(), 2);
		TestTrue(TEXT("The first indexed asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, Alpha));
		TestTrue(TEXT("The second indexed asset is searchable"), Env.SearchFinds(TEXT("Beta"), {0.0f, 1.0f}, Beta));
		TestTrue(TEXT("The unsupported asset is never added"), Env.GetFixture().Flush()
			&& FHybridSearchIndex::Get().GetCachedIndexStats().VectorCount == 2);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexingPendingTest,
		"System.SemanticSearch.ModuleIndexing.IndexingPendingFlag",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexingPendingTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		FSemanticSearchModuleIndexingEnv Env(*this, MakeSemanticSearchModuleIndexingProvider(Control));
		if (!Env.IsReady())
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		TestFalse(TEXT("The index reports idle before anything is pending"), Module.GetIndexStats().bIsIndexing);

		Module.SetIndexingPending();
		TestTrue(TEXT("SetIndexingPending reports indexing immediately"), Module.GetIndexStats().bIsIndexing);
		Module.ClearIndexingPending();
		TestFalse(TEXT("ClearIndexingPending reports idle again immediately"), Module.GetIndexStats().bIsIndexing);

		const TArray<FAssetData> NothingToIndex = {Env.MakeAsset(TEXT("Indexed"), TEXT("Unsupported"), /*bSupported=*/false)};
		Module.SetIndexingPending();
		Module.IndexAssets(NothingToIndex);
		TestFalse(TEXT("The pending flag clears when no work ends up being queued"), Module.GetIndexStats().bIsIndexing);
		TestFalse(TEXT("No indexing starts when no work is queued"), Module.IsIndexingInProgress());

		FSemanticSearchModule& ModuleImpl = FSemanticSearchModule::Get();
		if (!GEditor)
		{
			AddInfo(TEXT("Skipped the safety timeout checks: there is no editor timer manager to arm it."));
			return true;
		}
		Module.SetIndexingPending();
		TestTrue(TEXT("SetIndexingPending arms the safety timeout"), ModuleImpl.ExpirePendingOpTimeoutForTesting());
		TestFalse(TEXT("The safety timeout clears the pending flag when no indexing starts"), Module.GetIndexStats().bIsIndexing);
		TestFalse(TEXT("The safety timeout fires once"), ModuleImpl.ExpirePendingOpTimeoutForTesting());

		Module.SetIndexingPending();
		Module.ClearIndexingPending();
		TestFalse(TEXT("ClearIndexingPending disarms the safety timeout"), ModuleImpl.ExpirePendingOpTimeoutForTesting());
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleCancelIndexingTest,
		"System.SemanticSearch.ModuleIndexing.CancelIndexingDropsInFlightResults",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleCancelIndexingTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Alpha = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData Beta = Env.MakeAsset(TEXT("Indexed"), TEXT("Beta"));
		if (!Env.RegisterAssets({Alpha, Beta}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		FSemanticSearchModuleIndexingTestProcessor& Processor = Env.GetProcessor();

		// Nothing completes before the cancel, so CancelIndexing has no outcome to save while enabled.
		Processor.bHoldRequests = true;
		const TArray<FAssetData> Batch = {Alpha, Beta};
		Module.IndexAssets(Batch);
		if (!PumpGameThreadUntil([&Processor]() { return Processor.GetHeldRequestCount() == 2; }, 5.0))
		{
			AddError(TEXT("Timed out waiting for the batch to reach the processor."));
			return false;
		}
		TestTrue(TEXT("Indexing is in progress while the batch is in flight"), Module.IsIndexingInProgress());

		Module.CancelIndexing();
		TestFalse(TEXT("CancelIndexing ends indexing immediately"), Module.IsIndexingInProgress());
		TestFalse(TEXT("CancelIndexing reports idle immediately"), Module.GetIndexStats().bIsIndexing);

		// The in-flight requests complete after the cancel, as a late backend response would.
		Processor.ReleaseHeldRequests();
		if (!TestTrue(TEXT("The index processes everything queued after the late completions"), Env.GetFixture().Flush()))
		{
			return false;
		}
		const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
		TestEqual(TEXT("No canceled asset is added"), Stats.VectorCount, 0);
		TestEqual(TEXT("A canceled asset is not a retryable failure"), Stats.FailedCount, 0);
		TestEqual(TEXT("A canceled asset is not a permanent failure"), Stats.PreProcessorFailedCount, 0);
		TestEqual(TEXT("Canceled work never reaches the provider"), Provider->CaptionRequestCount.load(), 0);
		TestFalse(TEXT("Late completions do not restart indexing"), Module.IsIndexingInProgress());
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexUnindexedAssetsTest,
		"System.SemanticSearch.ModuleIndexing.IndexUnindexedAssetsSkipsIndexedAndFailed",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexUnindexedAssetsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		// Indexed paths are <Root>/Indexed; the package roots are <Root>/Indexed/Batch and <Root>/Outside.
		const FAssetData Indexed = Env.MakeAsset(TEXT("Indexed/Batch"), TEXT("AlreadyIndexed"));
		const FAssetData PermanentFailure = Env.MakeAsset(TEXT("Indexed/Batch"), TEXT("PermanentFailure"));
		const FAssetData RetryableFailure = Env.MakeAsset(TEXT("Indexed/Batch"), TEXT("RetryableFailure"));
		const FAssetData First = Env.MakeAsset(TEXT("Indexed/Batch"), TEXT("Alpha"));
		const FAssetData Second = Env.MakeAsset(TEXT("Indexed/Batch"), TEXT("Beta"));
		const FAssetData OutsideRoots = Env.MakeAsset(TEXT("Indexed"), TEXT("OutsideRoots"));
		const FAssetData OutsideIndexedPaths = Env.MakeAsset(TEXT("Outside"), TEXT("OutsideIndexedPaths"));
		if (!Env.RegisterAssets({Indexed, PermanentFailure, RetryableFailure, First, Second, OutsideRoots, OutsideIndexedPaths}))
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Env.GetFixture().Add(Indexed, {0.0f, 1.0f}, TEXT("AlreadyIndexed"));
		Index.MarkFailed(PermanentFailure, EAssetIndexFailureReason::PreProcessor, Index.GetIndexId());
		Index.MarkFailed(RetryableFailure, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!Env.WaitUntilIdle(TEXT("the prepared index state is applied"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == 1 && Stats.FailedCount == 1 && Stats.PreProcessorFailedCount == 1;
			}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		const FSemanticSearchIndexStats ModuleStats = Module.GetIndexStats();
		TestEqual(TEXT("The module stats report the retryable failure"), ModuleStats.FailedCount, 1);
		TestEqual(TEXT("The module stats report the permanent failure"), ModuleStats.PreProcessorFailedCount, 1);
		const TArray<FString> PackageRoots = {Env.GetRoot() / TEXT("Indexed/Batch"), Env.GetRoot() / TEXT("Outside")};

		Module.IndexUnindexedAssets(PackageRoots);
		TestTrue(TEXT("Indexing is in progress as soon as IndexUnindexedAssets returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the unindexed assets are indexed"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 3; }))
		{
			return false;
		}
		TestEqual(TEXT("Only the unindexed, unfailed assets in indexed folders under the roots are captioned"), Provider->CaptionRequestCount.load(), 2);
		TestTrue(TEXT("Nothing else is added"), Env.GetFixture().Flush() && Index.GetCachedIndexStats().VectorCount == 3);
		TestTrue(TEXT("A newly indexed asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, First));

		Module.IndexUnindexedAssets(PackageRoots);
		if (!Env.WaitUntilIdle(TEXT("the second pass finishes"), [](const FSemanticSearchIndexStats&) { return true; }))
		{
			return false;
		}
		TestEqual(TEXT("A second pass finds nothing left to index"), Provider->CaptionRequestCount.load(), 2);
		TestTrue(TEXT("A second pass adds nothing"), Env.GetFixture().Flush() && Index.GetCachedIndexStats().VectorCount == 3);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexUnindexedInFoldersTest,
		"System.SemanticSearch.ModuleIndexing.IndexUnindexedAssetsUsesIndexedFolders",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexUnindexedInFoldersTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Indexed = Env.MakeAsset(TEXT("Indexed"), TEXT("AlreadyIndexed"));
		const FAssetData Failed = Env.MakeAsset(TEXT("Indexed"), TEXT("RetryableFailure"));
		const FAssetData Unindexed = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData Outside = Env.MakeAsset(TEXT("Outside"), TEXT("OutsideIndexedPaths"));
		if (!Env.RegisterAssets({Indexed, Failed, Unindexed, Outside}))
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Env.GetFixture().Add(Indexed, {0.0f, 1.0f}, TEXT("AlreadyIndexed"));
		Index.MarkFailed(Failed, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!Env.WaitUntilIdle(TEXT("the prepared index state is applied"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == 1 && Stats.FailedCount == 1;
			}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();

		// The indexed folders are only <Root>/Indexed, so the rest of the project is out of scope.
		Module.IndexUnindexedAssets();
		TestTrue(TEXT("Indexing is in progress as soon as IndexUnindexedAssets returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the unindexed asset is indexed"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 2; }))
		{
			return false;
		}
		TestEqual(TEXT("Only the unindexed, unfailed asset in the indexed folders is captioned"), Provider->CaptionRequestCount.load(), 1);
		TestTrue(TEXT("Nothing else is added"), Env.GetFixture().Flush() && Index.GetCachedIndexStats().VectorCount == 2);
		TestTrue(TEXT("The newly indexed asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, Unindexed));
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleRetryFailedAssetsTest,
		"System.SemanticSearch.ModuleIndexing.RetryFailedAssetsRetriesOnlyProviderFailures",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleRetryFailedAssetsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData ProviderFailure = Env.MakeAsset(TEXT("Indexed"), TEXT("ProviderFailAsset"));
		const FAssetData PreProcessorFailure = Env.MakeAsset(TEXT("Indexed"), TEXT("PreProcessorFailAsset"));
		const FAssetData Succeeds = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData OutsideFailure = Env.MakeAsset(TEXT("Outside"), TEXT("OutsideFailure"));
		if (!Env.RegisterAssets({ProviderFailure, PreProcessorFailure, Succeeds, OutsideFailure}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		FSemanticSearchModuleIndexingTestProcessor& Processor = Env.GetProcessor();

		// The module warns once about the provider failure of the first pass.
		AddExpectedMessagePlain(TEXT("Simulated provider failure"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Control->bFailProviderAssets = true;
		const TArray<FAssetData> Batch = {ProviderFailure, PreProcessorFailure, Succeeds};
		Module.IndexAssets(Batch);
		if (!Env.WaitUntilIdle(TEXT("the first pass records its failures"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == 1 && Stats.FailedCount == 1 && Stats.PreProcessorFailedCount == 1;
			}))
		{
			return false;
		}
		TestEqual(TEXT("The pre-processor failure never reaches the provider"), Provider->CaptionRequestCount.load(), 2);
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Index.MarkFailed(OutsideFailure, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		if (!Env.WaitUntilIdle(TEXT("the failure outside the indexed folders is recorded"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.FailedCount == 2;
			}))
		{
			return false;
		}

		Control->bFailProviderAssets = false;
		const int32 ProcessorRequestsBeforeRetry = Processor.RequestCount.load();
		Module.RetryFailedAssets();
		TestTrue(TEXT("Indexing is in progress as soon as RetryFailedAssets returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the retry finishes"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == 2 && Stats.FailedCount == 1;
			}))
		{
			return false;
		}
		TestEqual(TEXT("Only the provider failure in an indexed folder is resubmitted"), Processor.RequestCount.load() - ProcessorRequestsBeforeRetry, 1);
		TestEqual(TEXT("The retried asset is captioned again"), Provider->CaptionRequestCount.load(), 3);
		const FSemanticSearchIndexStats Stats = FHybridSearchIndex::Get().GetCachedIndexStats();
		TestEqual(TEXT("The permanent failure stays failed"), Stats.PreProcessorFailedCount, 1);
		TestEqual(TEXT("Only the failure outside the indexed folders stays retryable"), Stats.FailedCount, 1);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleRetryableFailedCountTest,
		"System.SemanticSearch.ModuleIndexing.RetryableFailedCountScope",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleRetryableFailedCountTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		FSemanticSearchModuleIndexingEnv Env(*this, MakeSemanticSearchModuleIndexingProvider(Control));
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData First = Env.MakeAsset(TEXT("Indexed"), TEXT("FirstFailure"));
		const FAssetData Second = Env.MakeAsset(TEXT("Indexed"), TEXT("SecondFailure"));
		const FAssetData Permanent = Env.MakeAsset(TEXT("Indexed"), TEXT("PermanentFailure"));
		const FAssetData Hidden = Env.MakeAsset(TEXT("Indexed/Hidden"), TEXT("HiddenFailure"));
		const FAssetData Outside = Env.MakeAsset(TEXT("Outside"), TEXT("OutsideFailure"));
		if (!Env.RegisterAssets({First, Second, Permanent, Hidden, Outside}) || !Env.HideFolder(TEXT("Indexed/Hidden")))
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const TArray<FAssetData> RetryableFailures = {First, Second, Hidden, Outside};
		for (const FAssetData& Asset : RetryableFailures)
		{
			Index.MarkFailed(Asset, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		}
		Index.MarkFailed(Permanent, EAssetIndexFailureReason::PreProcessor, Index.GetIndexId());
		if (!Env.WaitUntilIdle(TEXT("the failures are recorded"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.FailedCount == 4 && Stats.PreProcessorFailedCount == 1;
			}))
		{
			return false;
		}

		// The first call after enabling pushes the scope, and the index recounts on its queue.
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		const auto RecountedFailures = [&Module, &Env]()
		{
			Module.GetRetryableFailedCount();
			return Env.GetFixture().Flush() ? Module.GetRetryableFailedCount() : INDEX_NONE;
		};
		if (!TestEqual(TEXT("Only the retryable failures in indexed folders that the user can see are counted"), RecountedFailures(), 2))
		{
			return false;
		}
		TestTrue(TEXT("The count is stable once every queued change is applied"), Env.GetFixture().Flush() && Module.GetRetryableFailedCount() == 2);
		TestEqual(TEXT("The module stats report the retry-scope count"), Module.GetIndexStats().FailedInRetryScopeCount, 2);

		// GetAssetVisibilityFilter stands in for the editor's visibility ticker, which recaptures the rules after a change.
		if (!Env.ShowFolders())
		{
			return false;
		}
		ISemanticSearchModule::GetAssetVisibilityFilter();
		TestEqual(TEXT("Showing the hidden folder counts its failure at once"), RecountedFailures(), 3);
		TestEqual(TEXT("The module stats follow the recounted retry scope"), Module.GetIndexStats().FailedInRetryScopeCount, 3);
		if (!Env.HideFolder(TEXT("Indexed/Hidden")))
		{
			return false;
		}
		ISemanticSearchModule::GetAssetVisibilityFilter();
		TestEqual(TEXT("Hiding the folder again drops its failure at once"), RecountedFailures(), 2);

		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		FDirectoryPath Indexed;
		Indexed.Path = Env.GetRoot() / TEXT("Indexed");
		FDirectoryPath OutsideFolder;
		OutsideFolder.Path = Env.GetRoot() / TEXT("Outside");
		TGuardValue<TArray<FDirectoryPath>> IndexedPathsGuard(Settings->IndexedPaths, TArray<FDirectoryPath>{Indexed, OutsideFolder});
		FProperty* IndexedPathsProperty = USemanticSearchSettings::StaticClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(USemanticSearchSettings, IndexedPaths));
		if (!TestNotNull(TEXT("The IndexedPaths property exists"), IndexedPathsProperty))
		{
			return false;
		}
		FPropertyChangedEvent IndexedPathsChanged(IndexedPathsProperty);
		Settings->PostEditChangeProperty(IndexedPathsChanged);
		TestEqual(TEXT("Adding an indexed folder in Project Settings counts its failure at once"), RecountedFailures(), 3);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexAllAssetsForceBuildTest,
		"System.SemanticSearch.ModuleIndexing.IndexAllAssetsForceBuildStartsOver",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexAllAssetsForceBuildTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Alpha = Env.MakeAsset(TEXT("Indexed"), TEXT("Alpha"));
		const FAssetData Beta = Env.MakeAsset(TEXT("Indexed"), TEXT("Beta"));
		const FAssetData Stale = Env.MakeAsset(TEXT("Outside"), TEXT("Stale"));
		const FAssetData RetryableFailure = Env.MakeAsset(TEXT("Outside"), TEXT("RetryableFailure"));
		const FAssetData PermanentFailure = Env.MakeAsset(TEXT("Outside"), TEXT("PermanentFailure"));
		if (!Env.RegisterAssets({Alpha, Beta, Stale, RetryableFailure, PermanentFailure}))
		{
			return false;
		}
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		Env.GetFixture().Add(Stale, {1.0f, 0.0f}, TEXT("Stale"));
		Index.MarkFailed(RetryableFailure, EAssetIndexFailureReason::Provider, Index.GetIndexId());
		Index.MarkFailed(PermanentFailure, EAssetIndexFailureReason::PreProcessor, Index.GetIndexId());
		if (!Env.WaitUntilIdle(TEXT("the prepared index state is applied"), [](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == 1 && Stats.BM25Count == 1 && Stats.FailedCount == 1 && Stats.PreProcessorFailedCount == 1;
			}))
		{
			return false;
		}
		ISemanticSearchModule& Module = ISemanticSearchModule::Get();

		Module.IndexAllAssets(/*bForceBuild=*/true);
		TestTrue(TEXT("Indexing is in progress as soon as IndexAllAssets returns"), Module.IsIndexingInProgress());
		if (!Env.WaitUntilIdle(TEXT("the rebuild finishes"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 2; })
			|| !TestTrue(TEXT("The index processes everything queued by the rebuild"), Env.GetFixture().Flush()))
		{
			return false;
		}
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		TestEqual(TEXT("Only the assets in the indexed folders are back in the vector index"), Stats.VectorCount, 2);
		TestEqual(TEXT("Only the rebuilt assets have BM25 text"), Stats.BM25Count, 2);
		TestEqual(TEXT("The rebuild clears the retryable failures"), Stats.FailedCount, 0);
		TestEqual(TEXT("The rebuild clears the permanent failures"), Stats.PreProcessorFailedCount, 0);
		TestEqual(TEXT("Every asset in the indexed folders is captioned again"), Provider->CaptionRequestCount.load(), 2);
		const TOptional<TArray<FHybridSearchResult>> StaleResults = Env.GetFixture().Search(TEXT("Stale"), {1.0f, 0.0f}, 1, {GetAssetIndexID(Stale)});
		TestTrue(TEXT("The record outside the indexed folders is gone"), StaleResults && StaleResults->IsEmpty());
		TestTrue(TEXT("A rebuilt asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, Alpha));
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleIndexAllCommandTest,
		"System.SemanticSearch.ModuleIndexing.IndexAllCommandQueuesUnindexedFolderAssets",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleIndexAllCommandTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(SemanticSearchModuleIndexingSkipMessage);
		return true;
#else
		const TSharedRef<FSemanticSearchModuleIndexingProviderControl> Control = MakeShared<FSemanticSearchModuleIndexingProviderControl>();
		const TSharedRef<FTestEmbeddingProvider> Provider = MakeSemanticSearchModuleIndexingProvider(Control);
		FSemanticSearchModuleIndexingEnv Env(*this, Provider);
		if (!Env.IsReady())
		{
			return false;
		}
		const FAssetData Indexed = Env.MakeAsset(TEXT("Indexed"), TEXT("AlreadyIndexed"));
		const FAssetData Unindexed = Env.MakeAsset(TEXT("Indexed/Sub"), TEXT("Alpha"));
		const FAssetData Outside = Env.MakeAsset(TEXT("Outside"), TEXT("OutsideIndexedPaths"));
		if (!Env.RegisterAssets({Indexed, Unindexed, Outside}))
		{
			return false;
		}
		Env.GetFixture().Add(Indexed, {0.0f, 1.0f}, TEXT("AlreadyIndexed"));
		if (!Env.WaitUntilIdle(TEXT("the indexed asset is added"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 1; }))
		{
			return false;
		}
		IConsoleObject* Object = IConsoleManager::Get().FindConsoleObject(TEXT("SemanticSearch.IndexAll"));
		IConsoleCommand* Command = Object ? Object->AsCommand() : nullptr;
		if (!TestNotNull(TEXT("The SemanticSearch.IndexAll console command is registered"), Command))
		{
			return false;
		}
		const FSemanticSearchModuleIndexingLogWatch FoundLine(TEXT("IndexAll: found 2 assets in indexed folders"));
		const FSemanticSearchModuleIndexingLogWatch QueuedLine(TEXT("IndexAll: queuing 1 assets for indexing, 1 already indexed"));

		Command->Execute(TArray<FString>(), nullptr, *GLog);
		TestTrue(TEXT("IndexAll counts the assets in the indexed folders, subfolders included"), FoundLine.WaitUntilSeen());
		TestTrue(TEXT("IndexAll queues only the folder asset that is not indexed yet"), QueuedLine.WaitUntilSeen());
		if (!Env.WaitUntilIdle(TEXT("the queued asset is indexed"), [](const FSemanticSearchIndexStats& Stats) { return Stats.VectorCount == 2; }))
		{
			return false;
		}
		TestEqual(TEXT("Only the unindexed folder asset is captioned"), Provider->CaptionRequestCount.load(), 1);
		TestTrue(TEXT("Nothing else is added"), Env.GetFixture().Flush() && FHybridSearchIndex::Get().GetCachedIndexStats().VectorCount == 2);
		TestTrue(TEXT("The queued asset is searchable"), Env.SearchFinds(TEXT("Alpha"), {1.0f, 0.0f}, Unindexed));
		return true;
#endif
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
