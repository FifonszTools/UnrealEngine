// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetProcessorManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryState.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetSearchCache.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "Dom/JsonObject.h"
#include "EditorFramework/AssetImportData.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HybridSearchIndex.h"
#include "IAssetTools.h"
#include "IO/IoHash.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IAssetProcessor.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Logging/LogVerbosity.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/NamePermissionList.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "ShippedSearchIndex.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "TextIndex/BM25Index.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "VectorIndex/PQVectorIndex.h"

#include <initializer_list>

namespace UE::SemanticSearch::Private::Tests
{
	/** A cache file path under the project's intermediate folder that no other test uses. */
	static FString ModuleApiMakeCachePath()
	{
		return FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / (FGuid::NewGuid().ToString() + TEXT(".cache"));
	}

	/** A package root that no project, plugin or other test owns. */
	static FString ModuleApiMakeUniqueRoot()
	{
		return FString::Printf(TEXT("/SemanticSearchModuleApi_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	}

	/** Deletes a test cache file, if any was written. */
	static void ModuleApiDeleteCacheFile(const FString& Path)
	{
		IFileManager::Get().Delete(*Path, /*RequireExists=*/false, /*EvenReadOnly=*/false, /*Quiet=*/true);
	}

	static bool ModuleApiResultsContain(const TOptional<TArray<FHybridSearchResult>>& Results, int64 ID)
	{
		return Results.IsSet() && Results->ContainsByPredicate([ID](const FHybridSearchResult& Result)
		{
			return Result.ID == ID;
		});
	}

	/** Writes a cache file of the given dimension that holds one record per asset, each with a vector on the first axis. */
	static bool ModuleApiStageProjectCache(const FString& Path, int32 Dimension, TConstArrayView<FAssetData> Assets)
	{
		FAssetSearchCachePolicy Policy;
		Policy.Dimension = Dimension;
		Policy.VectorBytes = Dimension * static_cast<int32>(sizeof(float));
		FAssetSearchCache Cache;
		Cache.Create(Path, Policy);

		TArray<float> Vector;
		Vector.SetNumZeroed(Dimension);
		Vector[0] = 1.0f;
		bool bPut = true;
		for (const FAssetData& Asset : Assets)
		{
			FAssetSearchCacheRecord Record;
			Record.ID = GetAssetIndexID(Asset);
			Record.AssetPath = Asset.GetObjectPathString();
			Record.Vector.Append(reinterpret_cast<const uint8*>(Vector.GetData()), Vector.Num() * static_cast<int32>(sizeof(float)));
			Record.Text = FBM25Index::BuildDocument(Record.AssetPath, TEXT("module api cube"), {});
			bPut = Cache.Put(Record) && bPut;
		}
		return bPut && Cache.Save(Path);
	}

	/** The IDs of the records in the cache file at Path, or none if it can't be opened. */
	static TSet<int64> ModuleApiReadCacheIDs(const FString& Path)
	{
		TSet<int64> IDs;
		FAssetSearchCache Cache;
		FAssetSearchCachePolicy Policy;
		if (Cache.Open(Path, Policy))
		{
			Cache.Enumerate([&IDs](const FAssetSearchCacheMetadata& Record)
			{
				IDs.Add(Record.ID);
				return true;
			});
		}
		return IDs;
	}

	/** A registered engine asset outside /Engine/BasicShapes, or an invalid FAssetData. */
	static FAssetData ModuleApiGetEngineMeshSphere()
	{
		return IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/EngineMeshes/Sphere.Sphere")), true);
	}

	/**
	 * Returns true when one of the assets is not registered, after adding an error, or in the cooked editor, whose
	 * registry may not hold the engine fixture assets, an info entry that skips the test.
	 */
	static bool ModuleApiSkipIfUnregistered(FAutomationTestBase& Test, std::initializer_list<FAssetData> Assets)
	{
		for (const FAssetData& Asset : Assets)
		{
			if (!Asset.IsValid())
			{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
				Test.AddInfo(TEXT("Skipped: the cooked editor's asset registry does not hold the engine fixture assets."));
#else
				Test.AddError(TEXT("The engine fixture assets are not registered."));
#endif
				return true;
			}
		}
		return false;
	}

#if !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
	/** Builds caption requests for synthetic UAssetImportData registry entries at once, without loading or rendering anything. */
	class FModuleApiIndexTypeTestProcessor : public IAssetProcessor
	{
	public:
		constexpr virtual FStringView GetProcessSubBucketName() const override
		{
			return TEXTVIEW("ModuleApiIndexTypeTest");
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
			FCaptionRequest Request;
			Request.AssetPath = InAsset->GetObjectPathString();
			Request.AssetType = InAsset->AssetClassPath.ToString();
			Request.Metadata = GetMetadata(InAsset);
			OnRequestComplete(true, MoveTemp(Request), FString(), EAssetIndexFailureReason::None);
		}
	};

	/** Counts FHybridSearchIndex::OnIndexChanged broadcasts for the scope. Game thread only. */
	class FModuleApiIndexChangedCounter : public FNoncopyable
	{
	public:
		FModuleApiIndexChangedCounter()
		{
			Handle = FHybridSearchIndex::Get().OnIndexChanged().AddLambda([this](bool bSuccess)
			{
				++(bSuccess ? SuccessCount : FailureCount);
			});
		}

		~FModuleApiIndexChangedCounter()
		{
			FHybridSearchIndex::Get().OnIndexChanged().Remove(Handle);
		}

		int32 SuccessCount = 0;
		int32 FailureCount = 0;

	private:
		FDelegateHandle Handle;
	};

	/**
	 * What an index type switch or retrain test needs, undone before the fixture enables the feature again:
	 * - starts from a disabled feature, on an empty Flat fixture index of dimension 2;
	 * - redirects the codebook folder, and quantizes like MakeTestPQCodebook (PQSubvectorSize 2, PQNBits 4);
	 * - indexes only InRoot, by default a unique /Game folder, holding AssetCount registered synthetic assets with
	 *   PackageFlags, which a re-index builds on a DDC miss through FModuleApiIndexTypeTestProcessor and an
	 *   FTestEmbeddingProvider whose embedding is {1, 0}.
	 * The destructor disables the feature before putting the provider back, so a cancel neither saves nor keeps results.
	 * Game thread only.
	 */
	class FModuleApiIndexTypeEnv : public FNoncopyable
	{
	public:
		FModuleApiIndexTypeEnv(FAutomationTestBase& InTest, int32 AssetCount, FString InRoot = FString(), uint32 PackageFlags = PKG_None)
			: Test(InTest)
			, Root(InRoot.IsEmpty() ? TEXT("/Game/SemanticSearchModuleApiIndexType_") + FGuid::NewGuid().ToString() : MoveTemp(InRoot))
			, FeatureOff(TEXT("SemanticSearch.Enabled"), TEXT("0"))
			, Fixture(InTest, 2)
			, IndexedPathsGuard(GetMutableDefault<USemanticSearchSettings>()->IndexedPaths, MakeIndexedPaths(Root))
			, SubvectorSizeGuard(GetMutableDefault<USemanticSearchSettings>()->PQSubvectorSize, 2)
			, NBitsGuard(GetMutableDefault<USemanticSearchSettings>()->PQNBits, 4)
			, Provider(MakeShared<FTestEmbeddingProvider>(2, GetTypeHash(FGuid::NewGuid())))
		{
			if (!Fixture.IsReady())
			{
				return;
			}
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			FAssetData Probe;
			Probe.AssetClassPath = UAssetImportData::StaticClass()->GetClassPathName();
			if (Manager.GetProcessorForAsset(Probe).IsValid())
			{
				Test.AddError(TEXT("The test processor class already has a registered processor, which the test would replace."));
				return;
			}
			ProviderScope.Emplace(Provider);
			Manager.RegisterAssetProcessor<FModuleApiIndexTypeTestProcessor>();
			bProcessorRegistered = true;

			FAssetRegistryState RegistryState;
			for (int32 AssetIndex = 0; AssetIndex < AssetCount; ++AssetIndex)
			{
				const FString Name = FString::Printf(TEXT("Asset%d"), AssetIndex);
				FAssetData Asset;
				Asset.PackagePath = FName(*Root);
				Asset.PackageName = FName(*(Root / Name));
				Asset.AssetName = FName(*Name);
				Asset.AssetClassPath = UAssetImportData::StaticClass()->GetClassPathName();
				Asset.PackageFlags = PackageFlags;
				RegistryState.AddAssetData(new FAssetData(Asset));
				const FString PackageString = Asset.PackageName.ToString();
				RegistryState.CreateOrGetAssetPackageData(Asset.PackageName)->SetPackageSavedHash(
					FIoHash::HashBuffer(*PackageString, PackageString.Len() * sizeof(TCHAR)));
				Assets.Add(MoveTemp(Asset));
			}
			IAssetRegistry& Registry = IAssetRegistry::GetChecked();
			Registry.AppendState(RegistryState);
			bool bRegistered = true;
			for (const FAssetData& Asset : Assets)
			{
				bRegistered = bRegistered && Registry.GetAssetByObjectPath(Asset.GetSoftObjectPath(), true).IsValid();
			}
			bReady = Test.TestTrue(TEXT("The synthetic assets are registered"), bRegistered)
				&& Test.TestTrue(TEXT("The module is initialized on the fixture index"), ISemanticSearchModule::Get().IsInitialized());
		}

		~FModuleApiIndexTypeEnv()
		{
			if (IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled")))
			{
				Enabled->Set(TEXT("0"), ECVF_SetByConsole);
				IConsoleManager::Get().CallAllConsoleVariableSinks();
			}
			ProviderScope.Reset();
			FAssetProcessorManager& Manager = FAssetProcessorManager::Get();
			Manager.WaitForCancellation();
			if (bProcessorRegistered)
			{
				Manager.UnregisterAssetProcessor<FModuleApiIndexTypeTestProcessor>();
			}
			IAssetRegistry& Registry = IAssetRegistry::GetChecked();
			for (const FAssetData& Asset : Assets)
			{
				Registry.PackageDeleted(CreatePackage(*Asset.PackageName.ToString()));
			}
			if (!Assets.IsEmpty())
			{
				Registry.RemovePath(Root);
			}
		}

		bool IsReady() const
		{
			return bReady;
		}

		const FScopedSemanticSearchIndexFixture& GetFixture() const
		{
			return Fixture;
		}

		const FScopedCodebookDirectoryForTesting& GetCodebookDirectory() const
		{
			return CodebookDirectory;
		}

		const TArray<FAssetData>& GetAssets() const
		{
			return Assets;
		}

		const FTestEmbeddingProvider& GetProvider() const
		{
			return *Provider;
		}

		/** Adds every asset to the index with the embedding {AssetIndex, 1} and waits until they are resident. */
		bool AddAssets() const
		{
			for (int32 AssetIndex = 0; AssetIndex < Assets.Num(); ++AssetIndex)
			{
				Fixture.Add(Assets[AssetIndex], {static_cast<float>(AssetIndex), 1.0f}, TEXT("module api index type"));
			}
			return Test.TestTrue(TEXT("The added assets become resident"), Fixture.WaitForVectorCount(Assets.Num()));
		}

		/** Makes the 2-dimensional MakeTestPQCodebook index the live index and waits until the stats report it. */
		bool UseTestPQIndex(FIoHash& OutCodebookHash) const
		{
			TUniquePtr<FPQVectorIndex> PQIndex = FPQVectorIndex::DeserializeCodebook(MakeTestPQCodebook(), 2);
			if (!Test.TestTrue(TEXT("The test codebook loads"), PQIndex.IsValid()))
			{
				return false;
			}
			const FIoHash CodebookHash = PQIndex->GetCodebookHash();
			OutCodebookHash = CodebookHash;
			Fixture.GetIndex().SetVectorIndex(TSharedPtr<IVectorIndex>(PQIndex.Release()));
			return Test.TestTrue(TEXT("The live index uses the test codebook"), PumpGameThreadUntil([CodebookHash]()
			{
				const FHybridSearchIndex& Index = FHybridSearchIndex::Get();
				const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
				return Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained && !Stats.bIsLoading
					&& Index.GetCachedCodebookHash() == CodebookHash;
			}));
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

	private:
		static TArray<FDirectoryPath> MakeIndexedPaths(const FString& InRoot)
		{
			FDirectoryPath Indexed;
			Indexed.Path = InRoot;
			return {Indexed};
		}

		FAutomationTestBase& Test;
		FString Root;
		FScopedConsoleVariable FeatureOff;
		FScopedSemanticSearchIndexFixture Fixture;
		FScopedCodebookDirectoryForTesting CodebookDirectory;
		TGuardValue<TArray<FDirectoryPath>> IndexedPathsGuard;
		TGuardValue<int32> SubvectorSizeGuard;
		TGuardValue<int32> NBitsGuard;
		TSharedRef<FTestEmbeddingProvider> Provider;
		TOptional<FScopedModuleEmbeddingProvider> ProviderScope;
		TArray<FAssetData> Assets;
		bool bProcessorRegistered = false;
		bool bReady = false;
	};

	/** The hash of the PQ codebook file GetCodebookPath points to, or a zero hash if it is missing or rejected. */
	static FIoHash ModuleApiReadCodebookHash()
	{
		TArray<uint8> Data;
		if (!FFileHelper::LoadFileToArray(Data, *FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ)))
		{
			return FIoHash();
		}
		const TUniquePtr<FPQVectorIndex> Codebook = FPQVectorIndex::DeserializeCodebook(Data, 2);
		return Codebook ? Codebook->GetCodebookHash() : FIoHash();
	}
#endif // !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiNullProviderTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.NullIsIgnored",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiNullProviderTest::RunTest(const FString& Parameters)
	{
		FSemanticSearchModule& Module = FSemanticSearchModule::Get();
		const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
		ON_SCOPE_EXIT
		{
			if (Module.GetRegisteredEmbeddingProvider() != Original)
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			}
		};

		AddExpectedMessagePlain(TEXT("RegisterEmbeddingProvider: ignoring null provider"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RegisterEmbeddingProvider(TUniquePtr<IEmbeddingProvider>(), /*bRebuildIndex=*/false);
		TestTrue(TEXT("Registering a null provider keeps the previous provider"), Module.GetRegisteredEmbeddingProvider() == Original);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiNonPositiveDimensionTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.NonPositiveDimensionIsRejected",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiNonPositiveDimensionTest::RunTest(const FString& Parameters)
	{
		FSemanticSearchModule& Module = FSemanticSearchModule::Get();
		const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
		ON_SCOPE_EXIT
		{
			if (Module.GetRegisteredEmbeddingProvider() != Original)
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			}
		};

		AddExpectedMessagePlain(TEXT("RegisterEmbeddingProvider: new provider reports dimension 0"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RegisterEmbeddingProvider(MakeUnique<FTestEmbeddingProvider>(0), /*bRebuildIndex=*/false);
		TestTrue(TEXT("A provider with dimension 0 is rejected and the previous provider stays registered"), Module.GetRegisteredEmbeddingProvider() == Original);

		AddExpectedMessagePlain(TEXT("RegisterEmbeddingProvider: new provider reports dimension -1"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RegisterEmbeddingProvider(MakeUnique<FTestEmbeddingProvider>(-1), /*bRebuildIndex=*/false);
		TestTrue(TEXT("A provider with a negative dimension is rejected and the previous provider stays registered"), Module.GetRegisteredEmbeddingProvider() == Original);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiReplaceProviderTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.ReplacesWhileEnabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiReplaceProviderTest::RunTest(const FString& Parameters)
	{
		const FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		FSemanticSearchModule& Module = FSemanticSearchModule::Get();
		const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
		ON_SCOPE_EXIT
		{
			if (Module.GetRegisteredEmbeddingProvider() != Original)
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			}
		};

		// The providers match the fixture's dimension, so no target policy rebuilds the index.
		TUniquePtr<IEmbeddingProvider> First = MakeUnique<FTestEmbeddingProvider>(Fixture.GetDimension());
		const IEmbeddingProvider* const FirstRaw = First.Get();
		Module.RegisterEmbeddingProvider(MoveTemp(First), /*bRebuildIndex=*/false);
		TestTrue(TEXT("GetEmbeddingProvider returns the newly registered provider while enabled"), Module.GetEmbeddingProvider().Get() == FirstRaw);

		TUniquePtr<IEmbeddingProvider> Second = MakeUnique<FTestEmbeddingProvider>(Fixture.GetDimension());
		const IEmbeddingProvider* const SecondRaw = Second.Get();
		Module.RegisterEmbeddingProvider(MoveTemp(Second), /*bRebuildIndex=*/false);
		TestTrue(TEXT("Registering again replaces the previous provider"), Module.GetEmbeddingProvider().Get() == SecondRaw);
		TestEqual(TEXT("Replacing the provider without a rebuild keeps the index dimension"), Module.GetIndexStats().Dimension, Fixture.GetDimension());
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiDisabledProviderTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.RetainedWhileDisabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiDisabledProviderTest::RunTest(const FString& Parameters)
	{
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		// Re-enabling at the end of the scope must not start auto-indexing.
		TGuardValue<bool> AutoIndexGuard(Settings->bAutoIndexCachedOnStartup, false);
		FScopedConsoleVariable Enabled(TEXT("SemanticSearch.Enabled"), TEXT("0"));
		if (!TestTrue(TEXT("The feature CVar is registered"), Enabled.IsValid()))
		{
			return false;
		}

		FSemanticSearchModule& Module = FSemanticSearchModule::Get();
		const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
		// Declared after the CVar so the original provider is back before the feature is enabled again.
		ON_SCOPE_EXIT
		{
			if (Module.GetRegisteredEmbeddingProvider() != Original)
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			}
		};

		TUniquePtr<IEmbeddingProvider> Provider = MakeUnique<FTestEmbeddingProvider>(3);
		const IEmbeddingProvider* const ProviderRaw = Provider.Get();
		Module.RegisterEmbeddingProvider(MoveTemp(Provider), /*bRebuildIndex=*/false);
		TestFalse(TEXT("GetEmbeddingProvider returns nothing while the feature is disabled"), Module.GetEmbeddingProvider().IsValid());
		TestTrue(TEXT("A provider registered while disabled is retained"), Module.GetRegisteredEmbeddingProvider().Get() == ProviderRaw);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiProviderAfterReenableTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.UsedOnceReenabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiProviderAfterReenableTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: enabling applies its shipped index to the test index."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			FSemanticSearchModule& Module = FSemanticSearchModule::Get();
			const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
			ON_SCOPE_EXIT
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			};
			FScopedConsoleVariable Enabled(TEXT("SemanticSearch.Enabled"), TEXT("0"));
			if (!TestTrue(TEXT("The feature CVar is registered"), Enabled.IsValid()))
			{
				return false;
			}

			TUniquePtr<IEmbeddingProvider> Provider = MakeUnique<FTestEmbeddingProvider>(Fixture.GetDimension());
			const IEmbeddingProvider* const ProviderRaw = Provider.Get();
			Module.RegisterEmbeddingProvider(MoveTemp(Provider), /*bRebuildIndex=*/false);
			TestFalse(TEXT("The module is not initialized while disabled"), Module.IsInitialized());

			Enabled.Set(TEXT("1"));
			TestTrue(TEXT("GetEmbeddingProvider returns the provider registered while disabled"), Module.GetEmbeddingProvider().Get() == ProviderRaw);
			TestTrue(TEXT("Enabling initializes the module"), Module.IsInitialized());
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiRebuildForProviderTest,
		"System.SemanticSearch.ModuleApi.RegisterEmbeddingProvider.RebuildsForNewDimension",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiRebuildForProviderTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its rebuild uses the shipped codebook and applies the shipped index."));
		return true;
#else
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			FSemanticSearchModule& Module = FSemanticSearchModule::Get();
			const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
			ON_SCOPE_EXIT
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			};
			Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("module api cube"));
			if (!TestTrue(TEXT("The fixture vector becomes resident"), Fixture.WaitForVectorCount(1)))
			{
				return false;
			}

			const int32 NewDimension = Fixture.GetDimension() + 1;
			TUniquePtr<IEmbeddingProvider> Provider = MakeUnique<FTestEmbeddingProvider>(NewDimension);
			const IEmbeddingProvider* const ProviderRaw = Provider.Get();
			Module.RegisterEmbeddingProvider(MoveTemp(Provider), /*bRebuildIndex=*/true);
			// The new vector index is installed by the consumer.
			if (!TestTrue(TEXT("The rebuilt index is installed"), Fixture.Flush()))
			{
				return false;
			}

			const FSemanticSearchIndexStats Stats = Module.GetIndexStats();
			TestTrue(TEXT("GetEmbeddingProvider returns the new provider"), Module.GetEmbeddingProvider().Get() == ProviderRaw);
			TestTrue(TEXT("The module stays initialized"), Module.IsInitialized());
			TestEqual(TEXT("The index is rebuilt at the new provider's dimension"), Stats.Dimension, NewDimension);
			TestTrue(TEXT("The rebuilt index is Flat"), Stats.IndexType == ESemanticSearchIndexType::Flat);
			TestEqual(TEXT("The rebuild drops the vectors of the previous provider"), Stats.VectorCount, 0);
			TArray<float> Query;
			Query.SetNumZeroed(NewDimension);
			Query[0] = 1.0f;
			TestFalse(TEXT("The dropped record is no longer searchable"),
				ModuleApiResultsContain(Fixture.Search(TEXT("module api cube"), Query, 1), GetAssetIndexID(Cube)));
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiDelayedInitializationTest,
		"System.SemanticSearch.ModuleApi.DelayedInitialization",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiDelayedInitializationTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: enabling applies its shipped index to the uninitialized index."));
		return true;
#else
		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			FSemanticSearchModule& Module = FSemanticSearchModule::Get();
			const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
			ON_SCOPE_EXIT
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			};
			// Pinned on, so only the missing initialization can reject the prune.
			FScopedConsoleVariable ReferencedContent(TEXT("SemanticSearch.ReferencedContent"), TEXT("1"));
			FScopedConsoleVariable Enabled(TEXT("SemanticSearch.Enabled"), TEXT("0"));
			FScopedConsoleVariable DelayInitialization(TEXT("SemanticSearch.DelayInitialization"), TEXT("1"));
			if (!TestTrue(TEXT("The CVars are registered"), ReferencedContent.IsValid() && Enabled.IsValid() && DelayInitialization.IsValid()))
			{
				return false;
			}
			const TArray<FString> Roots = {ModuleApiMakeUniqueRoot()};
			// Initialize remounts every kept project cache, so it must be gone before the fixture enables the user's index.
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};

			Enabled.Set(TEXT("1"));
			TestTrue(TEXT("The feature is enabled"), ISemanticSearchModule::IsEnabled());
			TestFalse(TEXT("Enabling with DelayInitialization leaves the module uninitialized"), Module.IsInitialized());

			Module.MountProjectCache(CachePath, Roots);
			TestFalse(TEXT("PruneReferencedContent is not queued before Initialize"), Module.PruneReferencedContent(CachePath, Roots));

			const int32 NewDimension = Fixture.GetDimension() + 1;
			TUniquePtr<IEmbeddingProvider> Provider = MakeUnique<FTestEmbeddingProvider>(NewDimension);
			const IEmbeddingProvider* const ProviderRaw = Provider.Get();
			Module.RegisterEmbeddingProvider(MoveTemp(Provider), /*bRebuildIndex=*/false);
			TestFalse(TEXT("Registering a provider does not initialize the module"), Module.IsInitialized());

			Module.Initialize();
			TestTrue(TEXT("Initialize initializes the module"), Module.IsInitialized());
			TestTrue(TEXT("GetEmbeddingProvider returns the provider registered before Initialize"), Module.GetEmbeddingProvider().Get() == ProviderRaw);
			if (!TestTrue(TEXT("The index commands complete"), Fixture.Flush()))
			{
				return false;
			}
			TestEqual(TEXT("Initialize sizes the index for the provider registered before it"), Module.GetIndexStats().Dimension, NewDimension);
			TestTrue(TEXT("PruneReferencedContent is queued for the cache mounted before Initialize"), Module.PruneReferencedContent(CachePath, Roots));
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiEnabledChangedTest,
		"System.SemanticSearch.ModuleApi.OnEnabledChanged",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiEnabledChangedTest::RunTest(const FString& Parameters)
	{
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		// Enabling for the first time in a session may start auto-indexing; keep it off for the transitions below.
		TGuardValue<bool> AutoIndexGuard(Settings->bAutoIndexCachedOnStartup, false);
		const bool bOriginallyEnabled = ISemanticSearchModule::IsEnabled();
		const TCHAR* const OriginalValue = bOriginallyEnabled ? TEXT("1") : TEXT("0");
		const TCHAR* const ToggledValue = bOriginallyEnabled ? TEXT("0") : TEXT("1");
		FScopedConsoleVariable Enabled(TEXT("SemanticSearch.Enabled"), OriginalValue);
		if (!TestTrue(TEXT("The feature CVar is registered"), Enabled.IsValid()))
		{
			return false;
		}

		TArray<bool> BroadcastStates;
		bool bAllOnGameThread = true;
		const FDelegateHandle Handle = ISemanticSearchModule::OnEnabledChanged().AddLambda([&BroadcastStates, &bAllOnGameThread]()
		{
			BroadcastStates.Add(ISemanticSearchModule::IsEnabled());
			bAllOnGameThread &= IsInGameThread();
		});
		ON_SCOPE_EXIT
		{
			ISemanticSearchModule::OnEnabledChanged().Remove(Handle);
		};

		Enabled.Set(OriginalValue);
		TestEqual(TEXT("Setting the current value does not broadcast"), BroadcastStates.Num(), 0);

		Enabled.Set(ToggledValue);
		TestEqual(TEXT("A live transition broadcasts once"), BroadcastStates.Num(), 1);
		Enabled.Set(ToggledValue);
		TestEqual(TEXT("Setting the same value again does not broadcast"), BroadcastStates.Num(), 1);
		Enabled.Set(OriginalValue);
		if (TestEqual(TEXT("The transition back broadcasts once"), BroadcastStates.Num(), 2))
		{
			TestEqual(TEXT("The first broadcast sees the new feature state"), BroadcastStates[0], !bOriginallyEnabled);
			TestEqual(TEXT("The second broadcast sees the restored feature state"), BroadcastStates[1], bOriginallyEnabled);
		}
		TestTrue(TEXT("Every broadcast runs on the game thread"), bAllOnGameThread);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiRateLimitMessageTest,
		"System.SemanticSearch.ModuleApi.RateLimitMessage",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiRateLimitMessageTest::RunTest(const FString& Parameters)
	{
		const double OriginalRemaining = ISemanticSearchModule::GetRateLimitRemainingSeconds();
		AddExpectedMessagePlain(TEXT("rate limiting requests for"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
		ON_SCOPE_EXIT
		{
			FSemanticSearchModule::ResetRateLimitForTesting();
			// The announcements queued by NoteRateLimited run while no limit is recorded, so they broadcast nothing.
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			if (OriginalRemaining > 0.0)
			{
				FSemanticSearchModule::NoteRateLimited(OriginalRemaining);
			}
		};

		FSemanticSearchModule::ResetRateLimitForTesting();
		TestEqual(TEXT("No time remains once the rate limit is lifted"), ISemanticSearchModule::GetRateLimitRemainingSeconds(), 0.0);
		const FString LiftedMessage = ISemanticSearchModule::GetRateLimitMessage();
		TestTrue(TEXT("The message explains the rate limit"), LiftedMessage.Contains(TEXT("rate limiting")));
		TestTrue(TEXT("The message asks to wait at least 1 s"), LiftedMessage.Contains(TEXT("Try again in 1 s.")));

		FSemanticSearchModule::NoteRateLimited(2.5);
		const double Remaining = ISemanticSearchModule::GetRateLimitRemainingSeconds();
		TestTrue(TEXT("The remaining time follows the Retry-After"), Remaining > 2.0 && Remaining <= 2.5);
		TestTrue(TEXT("The message rounds the remaining time up to whole seconds"), ISemanticSearchModule::GetRateLimitMessage().Contains(TEXT("Try again in 3 s.")));

		FSemanticSearchModule::ResetRateLimitForTesting();
		FSemanticSearchModule::NoteRateLimited(0.1);
		const double ShortRemaining = ISemanticSearchModule::GetRateLimitRemainingSeconds();
		TestTrue(TEXT("A short Retry-After still limits for up to 1 s"), ShortRemaining > 0.5 && ShortRemaining <= 1.0);
		TestTrue(TEXT("A short rate limit asks to wait 1 s"), ISemanticSearchModule::GetRateLimitMessage().Contains(TEXT("Try again in 1 s.")));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiAssetVisibleTest,
		"System.SemanticSearch.ModuleApi.IsAssetVisible",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiAssetVisibleTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		// The module follows permission changes while the feature is enabled.
		const FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		TestEqual(TEXT("IsAssetVisible matches the current visibility filter"),
			ISemanticSearchModule::IsAssetVisible(Cube), ISemanticSearchModule::GetAssetVisibilityFilter()->IsVisible(Cube));
#if !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		TestTrue(TEXT("An engine asset is visible without permission rules"), ISemanticSearchModule::IsAssetVisible(Cube));
#endif
		if (IsRunningCommandlet())
		{
			AddInfo(TEXT("Commandlets have no editor user to restrict, so permission changes are not checked."));
			return true;
		}

		const FName Owner(TEXT("SemanticSearchModuleApiVisibilityTest"));
		const TSharedRef<FPathPermissionList> Folders = IAssetTools::Get().GetFolderPermissionList();
		ON_SCOPE_EXIT
		{
			Folders->UnregisterOwner(Owner);
		};
		Folders->AddDenyListItem(Owner, TEXT("/Engine/BasicShapes"));
		TestFalse(TEXT("IsAssetVisible hides an asset in a denied folder"), ISemanticSearchModule::IsAssetVisible(Cube));
		TestFalse(TEXT("The visibility filter hides an asset in a denied folder"), ISemanticSearchModule::GetAssetVisibilityFilter()->IsVisible(Cube));

		Folders->UnregisterOwner(Owner);
		TestEqual(TEXT("IsAssetVisible matches the visibility filter once the folder is allowed again"),
			ISemanticSearchModule::IsAssetVisible(Cube), ISemanticSearchModule::GetAssetVisibilityFilter()->IsVisible(Cube));
#if !SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		TestTrue(TEXT("The asset is visible again once the folder is allowed again"), ISemanticSearchModule::IsAssetVisible(Cube));
#endif
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiReferencedContentTest,
		"System.SemanticSearch.ModuleApi.ReferencedContent.IgnoredWhileOff",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiReferencedContentTest::RunTest(const FString& Parameters)
	{
		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			FScopedConsoleVariable ReferencedContent(TEXT("SemanticSearch.ReferencedContent"), TEXT("0"));
			if (!TestTrue(TEXT("The referenced content CVar is registered"), ReferencedContent.IsValid()))
			{
				return false;
			}

			const FString Root = ModuleApiMakeUniqueRoot();
			const TArray<FString> Roots = {Root};
			TMap<FString, FString> RootVersions;
			RootVersions.Add(Root, TEXT("1"));
			// Unmounting also forgets the root versions the mount registered.
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};

			Module.MountReferencedContent(CachePath, RootVersions);
			TestFalse(TEXT("PruneReferencedContent is not queued while referenced content is off"), Module.PruneReferencedContent(CachePath, Roots));

			ReferencedContent.Set(TEXT("1"));
			TestFalse(TEXT("MountReferencedContent attaches nothing while referenced content is off"), Module.PruneReferencedContent(CachePath, Roots));

			Module.MountReferencedContent(CachePath, RootVersions);
			TestTrue(TEXT("PruneReferencedContent is queued for a mounted referenced content cache"), Module.PruneReferencedContent(CachePath, Roots));
			TestFalse(TEXT("PruneReferencedContent is not queued for a cache that is not mounted"), Module.PruneReferencedContent(ModuleApiMakeCachePath(), Roots));

			TestTrue(TEXT("The queued mount and prune complete"), Fixture.Flush());
			TestTrue(TEXT("The scan of the referenced roots completes"), PumpGameThreadUntil([&Module]()
			{
				return !Module.GetIndexStats().bIsIndexing;
			}));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiDisabledRejectionTest,
		"System.SemanticSearch.ModuleApi.RejectedWhileDisabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiDisabledRejectionTest::RunTest(const FString& Parameters)
	{
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		// Re-enabling at the end of the scope must not start auto-indexing.
		TGuardValue<bool> AutoIndexGuard(Settings->bAutoIndexCachedOnStartup, false);
		FScopedConsoleVariable Enabled(TEXT("SemanticSearch.Enabled"), TEXT("0"));
		if (!TestTrue(TEXT("The feature CVar is registered"), Enabled.IsValid()))
		{
			return false;
		}
		TestFalse(TEXT("The feature is disabled"), ISemanticSearchModule::IsEnabled());

		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		const FString CachePath = ModuleApiMakeCachePath();
		const TArray<FString> Roots = {ModuleApiMakeUniqueRoot()};
		// Declared after the CVar so the definition is gone before the feature is enabled again.
		ON_SCOPE_EXIT
		{
			Module.UnmountProjectCache(CachePath);
		};
		// Definitions are kept while disabled, so only the feature state can reject the prune.
		Module.MountProjectCache(CachePath, Roots);
		TestFalse(TEXT("PruneReferencedContent is not queued while the feature is disabled"), Module.PruneReferencedContent(CachePath, Roots));

		const ESemanticSearchIndexType OriginalType = Settings->IndexType;
		const ESemanticSearchIndexType OtherType = OriginalType == ESemanticSearchIndexType::Flat ? ESemanticSearchIndexType::PQ : ESemanticSearchIndexType::Flat;
		AddExpectedMessagePlain(TEXT("SwitchIndexType rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.SwitchIndexType(OtherType);
		TestTrue(TEXT("A rejected SwitchIndexType keeps the configured index type"), Settings->IndexType == OriginalType);

		AddExpectedMessagePlain(TEXT("RetrainIndex rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RetrainIndex();
		TestTrue(TEXT("A rejected RetrainIndex keeps the configured index type"), Settings->IndexType == OriginalType);
		TestFalse(TEXT("Rejected operations start no indexing"), Module.IsIndexingInProgress());
		TestFalse(TEXT("Rejected operations leave no pending indexing"), Module.GetIndexStats().bIsIndexing);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiFlatRetrainTest,
		"System.SemanticSearch.ModuleApi.FlatIndexTypeOperationsAreNoOps",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiFlatRetrainTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type and rejects retraining."));
		return true;
#else
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}
		const FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}

		ISemanticSearchModule& Module = ISemanticSearchModule::Get();
		const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
		const ESemanticSearchIndexType ConfiguredType = Settings->IndexType;
		Fixture.Add(Cube, {1.0f, 0.0f}, TEXT("module api cube"));
		if (!TestTrue(TEXT("The fixture vector becomes resident"), Fixture.WaitForVectorCount(1)))
		{
			return false;
		}

		AddExpectedMessagePlain(TEXT("RetrainIndex: Current index is Flat, nothing to retrain"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RetrainIndex();
		Module.SwitchIndexType(ESemanticSearchIndexType::Flat);
		TestTrue(TEXT("The index commands complete"), Fixture.Flush());

		const FSemanticSearchIndexStats Stats = Module.GetIndexStats();
		TestTrue(TEXT("The index stays Flat"), Stats.IndexType == ESemanticSearchIndexType::Flat);
		TestEqual(TEXT("RetrainIndex and switching to the current type keep the resident vectors"), Stats.VectorCount, 1);
		TestTrue(TEXT("A Flat index needs no training and always reports itself ready"), Stats.bIsTrained);
		TestFalse(TEXT("A Flat index does not support quantization"), Stats.bSupportsQuantization);
		TestFalse(TEXT("No indexing starts"), Stats.bIsIndexing);
		TestTrue(TEXT("The configured index type is unchanged"), Settings->IndexType == ConfiguredType);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiIndexTypeLockTest,
		"System.SemanticSearch.ModuleApi.IndexTypeNotLocked",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiIndexTypeLockTest::RunTest(const FString& Parameters)
	{
		const FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		TestTrue(TEXT("The cooked editor's shipped-codebook policy locks the index type"), ISemanticSearchModule::Get().GetIndexStats().bIsIndexTypeLocked);
#else
		TestFalse(TEXT("Targets without a shipped codebook leave the index type to the user"), ISemanticSearchModule::Get().GetIndexStats().bIsIndexTypeLocked);
#endif
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiShippedCodebookPolicyTest,
		"System.SemanticSearch.ModuleApi.ShippedCodebookPolicyLocksIndexType",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiShippedCodebookPolicyTest::RunTest(const FString& Parameters)
	{
		const FScopedSemanticSearchIndexFixture Fixture(*this);
		if (!Fixture.IsReady())
		{
			return false;
		}
		FSemanticSearchModule& Module = FSemanticSearchModule::Get();
		const TSharedPtr<IEmbeddingProvider> Original = Module.GetRegisteredEmbeddingProvider();
		ON_SCOPE_EXIT
		{
			if (Module.GetRegisteredEmbeddingProvider() != Original)
			{
				Module.RestoreEmbeddingProviderForTesting(Original);
			}
		};
		// Declared after the provider restore, so the restore's CancelIndexing no longer applies a shipped index.
		FSemanticSearchModule::ForceShippedCodebookPolicyForTesting(true);
		ON_SCOPE_EXIT
		{
			FSemanticSearchModule::ForceShippedCodebookPolicyForTesting(false);
		};

		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
		const ESemanticSearchIndexType PreferredType = Settings->IndexType;
		const FSemanticSearchIndexStats Before = Module.GetIndexStats();
		const FIoHash CodebookHashBefore = Index.GetCachedCodebookHash();
		TestTrue(TEXT("The shipped-codebook policy locks the index type"), Before.bIsIndexTypeLocked);

		AddExpectedMessagePlain(TEXT("SwitchIndexType: disabled by the shipped-codebook policy"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		AddExpectedMessagePlain(TEXT("RetrainIndex: disabled by the shipped-codebook policy"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.SetIndexingPending();
		Module.SwitchIndexType(ESemanticSearchIndexType::PQ);
		TestFalse(TEXT("A rejected switch clears the pending flag"), Module.GetIndexStats().bIsIndexing);
		Module.SetIndexingPending();
		Module.RetrainIndex();
		TestFalse(TEXT("A rejected retrain clears the pending flag"), Module.GetIndexStats().bIsIndexing);
		if (!TestTrue(TEXT("The index commands complete"), Fixture.Flush()))
		{
			return false;
		}
		const FSemanticSearchIndexStats After = Module.GetIndexStats();
		TestTrue(TEXT("The policy keeps the index type"), After.IndexType == Before.IndexType);
		TestTrue(TEXT("The policy keeps the index type preference"), Settings->IndexType == PreferredType);
		TestTrue(TEXT("The policy keeps the codebook"), Index.GetCachedCodebookHash() == CodebookHashBefore);
		TestEqual(TEXT("The policy keeps the resident vectors"), After.VectorCount, Before.VectorCount);

		if (FPaths::FileExists(GetShippedIndexPath()))
		{
			AddInfo(TEXT("Skipped the provider rebuild: this project ships an index, which the rebuild would load."));
			return true;
		}
		const int32 NewDimension = Fixture.GetDimension() + 1;
		AddExpectedMessagePlain(TEXT("Shipped PQ codebook missing or incompatible"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		Module.RegisterEmbeddingProvider(MakeUnique<FTestEmbeddingProvider>(NewDimension), /*bRebuildIndex=*/false);
		if (!TestTrue(TEXT("The rebuilt index is installed"), Fixture.Flush()))
		{
			return false;
		}
		const FSemanticSearchIndexStats Rebuilt = Module.GetIndexStats();
		TestEqual(TEXT("A provider with a new dimension rebuilds the index at that dimension"), Rebuilt.Dimension, NewDimension);
		TestTrue(TEXT("Without a usable shipped codebook the rebuild falls back to Flat"), Rebuilt.IndexType == ESemanticSearchIndexType::Flat);
		TestEqual(TEXT("The rebuilt index is empty"), Rebuilt.VectorCount, 0);
		TestTrue(TEXT("The policy rebuild keeps the index type preference"), Settings->IndexType == PreferredType);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiProjectCacheTest,
		"System.SemanticSearch.ModuleApi.ProjectCacheMountAndUnmount",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiProjectCacheTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		if (!TestTrue(TEXT("The fixture asset is registered"), Cube.IsValid()))
		{
			return false;
		}

		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			// The cooked editor's visibility rules hide the engine fixture asset, and the index keeps only visible assets resident.
			Fixture.ShowAllAssets();
			if (!TestTrue(TEXT("The project cache is staged"), ModuleApiStageProjectCache(CachePath, Fixture.GetDimension(), {Cube})))
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			const TArray<FString> Roots = {TEXT("/Engine/BasicShapes")};
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};

			const int64 CubeID = GetAssetIndexID(Cube);
			TArray<float> Query;
			Query.SetNumZeroed(Fixture.GetDimension());
			Query[0] = 1.0f;

			Module.MountProjectCache(CachePath, Roots);
			TestTrue(TEXT("Mounting a project cache makes its staged record resident"), Fixture.WaitForVectorCount(1));
			TestTrue(TEXT("The staged record is searchable once its project cache is mounted"),
				ModuleApiResultsContain(Fixture.Search(FString(), Query, 1), CubeID));

			Module.UnmountProjectCache(CachePath);
			TestTrue(TEXT("Unmounting the project cache evicts its record"), Fixture.WaitForVectorCount(0));
			TestFalse(TEXT("The record is no longer searchable once its project cache is unmounted"),
				ModuleApiResultsContain(Fixture.Search(FString(), Query, 1), CubeID));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiProjectCacheRemountTest,
		"System.SemanticSearch.ModuleApi.ProjectCacheRemountWithNewRoot",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiProjectCacheRemountTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = ModuleApiGetEngineMeshSphere();
		if (ModuleApiSkipIfUnregistered(*this, {Cube, Sphere}))
		{
			return true;
		}

		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			// The cooked editor's visibility rules hide the engine fixture assets, and the index keeps only visible assets resident.
			Fixture.ShowAllAssets();
			if (!TestTrue(TEXT("The project cache is staged"), ModuleApiStageProjectCache(CachePath, Fixture.GetDimension(), {Cube, Sphere})))
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};
			const TArray<float> Query = {1.0f, 0.0f};

			Module.MountProjectCache(CachePath, {TEXT("/Engine/BasicShapes")});
			TestTrue(TEXT("The record under the mounted root becomes resident"), Fixture.WaitForVectorCount(1));
			const TOptional<TArray<FHybridSearchResult>> FirstResults = Fixture.Search(FString(), Query, 2);
			TestTrue(TEXT("The record under the mounted root is searchable"), ModuleApiResultsContain(FirstResults, GetAssetIndexID(Cube)));
			TestFalse(TEXT("The record under a root the cache does not own stays out of the index"),
				ModuleApiResultsContain(FirstResults, GetAssetIndexID(Sphere)));

			Module.MountProjectCache(CachePath, {TEXT("/Engine/BasicShapes"), TEXT("/Engine/EngineMeshes")});
			TestTrue(TEXT("Remounting with a new root makes its record resident"), Fixture.WaitForVectorCount(2));
			const TOptional<TArray<FHybridSearchResult>> SecondResults = Fixture.Search(FString(), Query, 2);
			TestTrue(TEXT("The record under the new root is searchable"), ModuleApiResultsContain(SecondResults, GetAssetIndexID(Sphere)));
			TestTrue(TEXT("The record under the first root stays searchable"), ModuleApiResultsContain(SecondResults, GetAssetIndexID(Cube)));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiProjectCacheOverlapTest,
		"System.SemanticSearch.ModuleApi.ProjectCacheOverlapRejectedWhileEnabled",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiProjectCacheOverlapTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = ModuleApiGetEngineMeshSphere();
		if (ModuleApiSkipIfUnregistered(*this, {Cube, Sphere}))
		{
			return true;
		}

		const FString CachePath = ModuleApiMakeCachePath();
		const FString OverlappingPath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the files.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
			ModuleApiDeleteCacheFile(OverlappingPath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			// The cooked editor's visibility rules hide the engine fixture assets, and the index keeps only visible assets resident.
			Fixture.ShowAllAssets();
			if (!TestTrue(TEXT("The project caches are staged"), ModuleApiStageProjectCache(CachePath, Fixture.GetDimension(), {Cube})
				&& ModuleApiStageProjectCache(OverlappingPath, Fixture.GetDimension(), {Sphere})))
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(OverlappingPath);
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};
			Module.MountProjectCache(CachePath, {TEXT("/Engine/BasicShapes")});
			if (!TestTrue(TEXT("The first project cache's record becomes resident"), Fixture.WaitForVectorCount(1)))
			{
				return false;
			}

			// A root that contains a mounted root, then a root inside one.
			AddExpectedMessage(TEXT("Project cache ownership overlaps at /Engine$"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			Module.MountProjectCache(OverlappingPath, {TEXT("/Engine")});
			const FString InnerRoot = TEXT("/Engine/BasicShapes/SemanticSearchModuleApiOverlap");
			AddExpectedMessagePlain(TEXT("Project cache ownership overlaps at ") + InnerRoot, ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			Module.MountProjectCache(OverlappingPath, {InnerRoot, TEXT("/Engine/EngineMeshes")});
			if (!TestTrue(TEXT("The index commands complete"), Fixture.Flush()))
			{
				return false;
			}

			TestEqual(TEXT("A rejected project cache makes no record resident"), FHybridSearchIndex::Get().GetCachedIndexStats().VectorCount, 1);
			const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(FString(), {1.0f, 0.0f}, 2);
			TestFalse(TEXT("The rejected project cache's record is not searchable"), ModuleApiResultsContain(Results, GetAssetIndexID(Sphere)));
			TestTrue(TEXT("The first project cache's record stays searchable"), ModuleApiResultsContain(Results, GetAssetIndexID(Cube)));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiProjectCacheUnmountSavesTest,
		"System.SemanticSearch.ModuleApi.ProjectCacheUnmountSavesRecords",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiProjectCacheUnmountSavesTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Cone = GetBasicShapeAsset(TEXT("Cone"));
		if (ModuleApiSkipIfUnregistered(*this, {Cube, Cone}))
		{
			return true;
		}

		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			// The cooked editor's visibility rules hide the engine fixture assets, and the index keeps only visible assets resident.
			Fixture.ShowAllAssets();
			if (!TestTrue(TEXT("The project cache is staged"), ModuleApiStageProjectCache(CachePath, Fixture.GetDimension(), {Cube})))
			{
				return false;
			}
			// Separate staging from the later rewrite even when the file API reports whole seconds.
			const FDateTime StagedTime(2001, 1, 1);
			IFileManager& FileManager = IFileManager::Get();
			FileManager.SetTimeStamp(*CachePath, StagedTime);
			if (!TestTrue(TEXT("The staged project cache has the baseline timestamp"), FileManager.GetTimeStamp(*CachePath) == StagedTime))
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};
			Module.MountProjectCache(CachePath, {TEXT("/Engine/BasicShapes")});
			if (!TestTrue(TEXT("The staged record becomes resident"), Fixture.WaitForVectorCount(1)))
			{
				return false;
			}
			Fixture.Add(Cone, {0.0f, 1.0f}, TEXT("module api cone"));
			if (!TestTrue(TEXT("The record added under the mounted root becomes resident"), Fixture.WaitForVectorCount(2)))
			{
				return false;
			}

			Module.UnmountProjectCache(CachePath);
			TestTrue(TEXT("Unmounting evicts both records"), Fixture.WaitForVectorCount(0));
			// Wait for the replacement before opening the cache, whose reader can restore a backup mid-save.
			if (!TestTrue(TEXT("Unmounting writes the project cache file"), PumpGameThreadUntil([&CachePath, &FileManager, StagedTime]()
			{
				return FileManager.GetTimeStamp(*CachePath) > StagedTime;
			}, 5.0)))
			{
				return false;
			}

			const TSet<int64> SavedIDs = ModuleApiReadCacheIDs(CachePath);
			TestTrue(TEXT("The project cache file keeps the staged record"), SavedIDs.Contains(GetAssetIndexID(Cube)));
			TestTrue(TEXT("The project cache file holds the record added while it was mounted"), SavedIDs.Contains(GetAssetIndexID(Cone)));
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiPruneReferencedContentTest,
		"System.SemanticSearch.ModuleApi.ReferencedContent.PruneRemovesRecordsOutsideRoots",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiPruneReferencedContentTest::RunTest(const FString& Parameters)
	{
		const FAssetData Cube = GetBasicShapeAsset(TEXT("Cube"));
		const FAssetData Sphere = ModuleApiGetEngineMeshSphere();
		if (ModuleApiSkipIfUnregistered(*this, {Cube, Sphere}))
		{
			return true;
		}

		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		{
			const FScopedSemanticSearchIndexFixture Fixture(*this);
			if (!Fixture.IsReady())
			{
				return false;
			}
			FScopedConsoleVariable ReferencedContent(TEXT("SemanticSearch.ReferencedContent"), TEXT("1"));
			if (!TestTrue(TEXT("The referenced content CVar is registered"), ReferencedContent.IsValid()))
			{
				return false;
			}
			// The cooked editor's visibility rules hide the engine fixture assets, and the index keeps only visible assets resident.
			Fixture.ShowAllAssets();
			if (!TestTrue(TEXT("The project cache is staged"), ModuleApiStageProjectCache(CachePath, Fixture.GetDimension(), {Cube, Sphere})))
			{
				return false;
			}

			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Fixture.Flush();
			};
			Module.MountProjectCache(CachePath, {TEXT("/Engine/BasicShapes"), TEXT("/Engine/EngineMeshes")});
			if (!TestTrue(TEXT("Both staged records become resident"), Fixture.WaitForVectorCount(2)))
			{
				return false;
			}

			TestTrue(TEXT("PruneReferencedContent is queued for the mounted cache"), Module.PruneReferencedContent(CachePath, {TEXT("/Engine/BasicShapes")}));
			TestTrue(TEXT("Pruning evicts the record outside the installed roots"), Fixture.WaitForVectorCount(1));
			const TOptional<TArray<FHybridSearchResult>> Results = Fixture.Search(FString(), {1.0f, 0.0f}, 2);
			TestTrue(TEXT("The record under an installed root stays searchable"), ModuleApiResultsContain(Results, GetAssetIndexID(Cube)));
			TestFalse(TEXT("The pruned record is no longer searchable"), ModuleApiResultsContain(Results, GetAssetIndexID(Sphere)));
		}

		const TSet<int64> SavedIDs = ModuleApiReadCacheIDs(CachePath);
		TestTrue(TEXT("The saved project cache keeps the record under an installed root"), SavedIDs.Contains(GetAssetIndexID(Cube)));
		TestFalse(TEXT("The saved project cache drops the pruned record"), SavedIDs.Contains(GetAssetIndexID(Sphere)));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiSwitchToFlatTest,
		"System.SemanticSearch.ModuleApi.SwitchIndexType.ToFlatReindexes",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiSwitchToFlatTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FModuleApiIndexTypeEnv Env(*this, 2);
			FIoHash CodebookHash;
			if (!Env.IsReady() || !Env.UseTestPQIndex(CodebookHash) || !Env.AddAssets())
			{
				return false;
			}
			USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
			// The fixture pins Flat, which would hide whether the switch sets the preference.
			TGuardValue<ESemanticSearchIndexType> IndexTypeGuard(Settings->IndexType, ESemanticSearchIndexType::PQ);
			const int32 EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();

			const FModuleApiIndexChangedCounter Broadcasts;
			ISemanticSearchModule::Get().SwitchIndexType(ESemanticSearchIndexType::Flat);
			const int32 AssetCount = Env.GetAssets().Num();
			Env.WaitUntilIdle(TEXT("the Flat index is re-indexed"), [AssetCount](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.IndexType == ESemanticSearchIndexType::Flat && Stats.VectorCount == AssetCount;
			});

			const FSemanticSearchIndexStats Stats = ISemanticSearchModule::Get().GetIndexStats();
			TestTrue(TEXT("The live index is Flat"), Stats.IndexType == ESemanticSearchIndexType::Flat && !Stats.bSupportsQuantization);
			TestEqual(TEXT("Every asset is resident again"), Stats.VectorCount, AssetCount);
			TestTrue(TEXT("The re-index embeds the assets again"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests >= AssetCount);
			TestTrue(TEXT("The switch sets the Flat preference"), Settings->IndexType == ESemanticSearchIndexType::Flat);
			TestTrue(TEXT("The switch broadcasts a successful index change"), Broadcasts.SuccessCount > 0);
			TestEqual(TEXT("The switch broadcasts no failed index change"), Broadcasts.FailureCount, 0);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiSwitchToPQWithCodebookTest,
		"System.SemanticSearch.ModuleApi.SwitchIndexType.ToPQWithCodebookReindexes",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiSwitchToPQWithCodebookTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FModuleApiIndexTypeEnv Env(*this, 2);
			if (!Env.IsReady() || !Env.AddAssets())
			{
				return false;
			}
			const TArray<uint8> Codebook = MakeTestPQCodebook();
			const TUniquePtr<FPQVectorIndex> Reference = FPQVectorIndex::DeserializeCodebook(Codebook, 2);
			if (!TestTrue(TEXT("The test codebook loads"), Reference.IsValid())
				|| !TestTrue(TEXT("The test codebook is written to the codebook folder"), Env.GetCodebookDirectory().WritePQCodebook(Codebook)))
			{
				return false;
			}
			const FIoHash CodebookHash = Reference->GetCodebookHash();
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			const int32 EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();

			const FModuleApiIndexChangedCounter Broadcasts;
			ISemanticSearchModule::Get().SwitchIndexType(ESemanticSearchIndexType::PQ);
			const int32 AssetCount = Env.GetAssets().Num();
			Env.WaitUntilIdle(TEXT("the PQ index is re-indexed"), [AssetCount, CodebookHash](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.VectorCount == AssetCount
					&& FHybridSearchIndex::Get().GetCachedCodebookHash() == CodebookHash;
			});

			const FSemanticSearchIndexStats Stats = ISemanticSearchModule::Get().GetIndexStats();
			TestTrue(TEXT("The live index is a trained PQ index"), Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained);
			TestTrue(TEXT("The live index uses the existing codebook"), FHybridSearchIndex::Get().GetCachedCodebookHash() == CodebookHash);
			TestEqual(TEXT("Every asset is resident again"), Stats.VectorCount, AssetCount);
			TestTrue(TEXT("The re-index embeds the assets again"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests >= AssetCount);
			TestTrue(TEXT("The switch sets the PQ preference"), Settings->IndexType == ESemanticSearchIndexType::PQ);
			TestTrue(TEXT("The switch broadcasts a successful index change"), Broadcasts.SuccessCount > 0);
			TestEqual(TEXT("The switch broadcasts no failed index change"), Broadcasts.FailureCount, 0);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiSwitchToPQTrainsTest,
		"System.SemanticSearch.ModuleApi.SwitchIndexType.ToPQTrainsAndReindexes",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiSwitchToPQTrainsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			// Training needs at least one vector per centroid, 16 with PQNBits 4.
			const FModuleApiIndexTypeEnv Env(*this, 16);
			if (!Env.IsReady() || !Env.AddAssets())
			{
				return false;
			}
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			const int32 EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();

			const FModuleApiIndexChangedCounter Broadcasts;
			ISemanticSearchModule::Get().SwitchIndexType(ESemanticSearchIndexType::PQ);
			const int32 AssetCount = Env.GetAssets().Num();
			Env.WaitUntilIdle(TEXT("the trained PQ index is re-indexed"), [AssetCount](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained && Stats.VectorCount == AssetCount;
			});

			const FSemanticSearchIndexStats Stats = ISemanticSearchModule::Get().GetIndexStats();
			const FIoHash SavedHash = ModuleApiReadCodebookHash();
			TestTrue(TEXT("The live index is a trained PQ index"), Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained);
			TestTrue(TEXT("Training saves the codebook to the codebook folder"), !SavedHash.IsZero());
			TestTrue(TEXT("The live index uses the saved codebook"), FHybridSearchIndex::Get().GetCachedCodebookHash() == SavedHash);
			TestEqual(TEXT("Every asset is resident again"), Stats.VectorCount, AssetCount);
			TestTrue(TEXT("The re-index embeds the assets again"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests >= AssetCount);
			TestTrue(TEXT("The switch sets the PQ preference"), Settings->IndexType == ESemanticSearchIndexType::PQ);
			TestTrue(TEXT("The switch broadcasts a successful index change"), Broadcasts.SuccessCount > 0);
			TestEqual(TEXT("The switch broadcasts no failed index change"), Broadcasts.FailureCount, 0);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiRetrainTest,
		"System.SemanticSearch.ModuleApi.RetrainIndex.NewCodebookAndVectorsBack",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiRetrainTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type and rejects retraining."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FModuleApiIndexTypeEnv Env(*this, 16);
			FIoHash OriginalHash;
			if (!Env.IsReady() || !Env.UseTestPQIndex(OriginalHash) || !Env.AddAssets())
			{
				return false;
			}
			USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
			// The resident codes decode to the test codebook's centroids, which one subquantizer could learn back exactly.
			TGuardValue<int32> SubvectorSizeGuard(Settings->PQSubvectorSize, 1);
			const int32 EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();

			const FModuleApiIndexChangedCounter Broadcasts;
			ISemanticSearchModule::Get().RetrainIndex();
			const int32 AssetCount = Env.GetAssets().Num();
			Env.WaitUntilIdle(TEXT("the retrained index is re-indexed"), [AssetCount, OriginalHash](const FSemanticSearchIndexStats& Stats)
			{
				const FIoHash Hash = FHybridSearchIndex::Get().GetCachedCodebookHash();
				return Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained && Stats.VectorCount == AssetCount
					&& !Hash.IsZero() && Hash != OriginalHash;
			});

			const FSemanticSearchIndexStats Stats = ISemanticSearchModule::Get().GetIndexStats();
			const FIoHash RetrainedHash = FHybridSearchIndex::Get().GetCachedCodebookHash();
			TestTrue(TEXT("The live index is a trained PQ index"), Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained);
			TestTrue(TEXT("Retraining produces a new codebook"), !RetrainedHash.IsZero() && RetrainedHash != OriginalHash);
			TestTrue(TEXT("Retraining saves the new codebook to the codebook folder"), ModuleApiReadCodebookHash() == RetrainedHash);
			TestEqual(TEXT("Every asset is resident again"), Stats.VectorCount, AssetCount);
			TestTrue(TEXT("The re-index embeds the assets again"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests >= AssetCount);
			TestTrue(TEXT("Retraining keeps the PQ preference"), Settings->IndexType == ESemanticSearchIndexType::PQ);
			TestTrue(TEXT("Retraining broadcasts a successful index change"), Broadcasts.SuccessCount > 0);
			TestEqual(TEXT("Retraining broadcasts no failed index change"), Broadcasts.FailureCount, 0);
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiSwitchToPQWithoutVectorsTest,
		"System.SemanticSearch.ModuleApi.SwitchIndexType.ToPQWithoutVectorsFails",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiSwitchToPQWithoutVectorsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FModuleApiIndexTypeEnv Env(*this, 0);
			if (!Env.IsReady() || !TestTrue(TEXT("The index commands complete"), Env.GetFixture().Flush()))
			{
				return false;
			}
			// Loading notifications queued for the game thread would count as broadcasts of the switch.
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			const ESemanticSearchIndexType PreferredType = Settings->IndexType;

			const FModuleApiIndexChangedCounter Broadcasts;
			AddExpectedMessagePlain(TEXT("SwitchToQuantizedIndex: No vectors available for training"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
			// Looking for a codebook in the empty codebook folder may log a read failure; tolerate it without requiring it.
			AddExpectedMessagePlain(TEXT("Failed to read file"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
			Module.SwitchIndexType(ESemanticSearchIndexType::PQ);
			TestEqual(TEXT("A switch with nothing to train on broadcasts one failed index change"), Broadcasts.FailureCount, 1);
			TestEqual(TEXT("A switch with nothing to train on broadcasts no successful index change"), Broadcasts.SuccessCount, 0);
			TestTrue(TEXT("The live index stays Flat"), Module.GetIndexStats().IndexType == ESemanticSearchIndexType::Flat);
			TestTrue(TEXT("The failed switch keeps the index type preference"), Settings->IndexType == PreferredType);
			TestFalse(TEXT("The failed switch starts no indexing"), Module.GetIndexStats().bIsIndexing);

			Module.SwitchIndexType(ESemanticSearchIndexType::PQ);
			TestEqual(TEXT("A failed switch does not block a later switch"), Broadcasts.FailureCount, 2);
			if (!TestTrue(TEXT("The index commands complete"), Env.GetFixture().Flush()))
			{
				return false;
			}
			TestTrue(TEXT("The live index is still Flat"), Module.GetIndexStats().IndexType == ESemanticSearchIndexType::Flat);
			TestFalse(TEXT("No codebook is saved"), FPaths::FileExists(FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ)));
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiRetrainWithoutVectorsTest,
		"System.SemanticSearch.ModuleApi.RetrainIndex.WithoutVectorsFails",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiRetrainWithoutVectorsTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its target policy owns the index type and rejects retraining."));
		return true;
#else
		const FSettingsFilesSnapshot SettingsFiles;
		{
			const FModuleApiIndexTypeEnv Env(*this, 0);
			FIoHash CodebookHash;
			if (!Env.IsReady() || !Env.UseTestPQIndex(CodebookHash) || !TestTrue(TEXT("The index commands complete"), Env.GetFixture().Flush()))
			{
				return false;
			}
			// Loading notifications queued for the game thread would count as broadcasts of the retrain.
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			const USemanticSearchSettings* Settings = USemanticSearchSettings::Get();
			const ESemanticSearchIndexType PreferredType = Settings->IndexType;

			const FModuleApiIndexChangedCounter Broadcasts;
			AddExpectedMessagePlain(TEXT("SwitchToQuantizedIndex: No vectors available for training"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Module.RetrainIndex();
			TestEqual(TEXT("A retrain with nothing to train on broadcasts one failed index change"), Broadcasts.FailureCount, 1);
			TestEqual(TEXT("A retrain with nothing to train on broadcasts no successful index change"), Broadcasts.SuccessCount, 0);
			if (!TestTrue(TEXT("The index commands complete"), Env.GetFixture().Flush()))
			{
				return false;
			}
			const FSemanticSearchIndexStats Stats = Module.GetIndexStats();
			TestTrue(TEXT("The live index stays a trained PQ index"), Stats.IndexType == ESemanticSearchIndexType::PQ && Stats.bIsTrained);
			TestTrue(TEXT("The failed retrain keeps the codebook"), FHybridSearchIndex::Get().GetCachedCodebookHash() == CodebookHash);
			TestTrue(TEXT("The failed retrain keeps the index type preference"), Settings->IndexType == PreferredType);
			TestFalse(TEXT("The failed retrain starts no indexing"), Stats.bIsIndexing);
			TestFalse(TEXT("No codebook is saved"), FPaths::FileExists(FHybridSearchIndex::GetCodebookPath(ESemanticSearchIndexType::PQ)));
		}
		SettingsFiles.TestUnchanged(*this);
		return true;
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchModuleApiIndexReferencedContentTest,
		"System.SemanticSearch.ModuleApi.ReferencedContent.IndexesMountedRoots",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FSemanticSearchModuleApiIndexReferencedContentTest::RunTest(const FString& Parameters)
	{
#if SEMANTICSEARCH_USE_SHIPPED_CODEBOOK
		AddInfo(TEXT("Skipped in the cooked editor: its shipped index and visibility rules own the synthetic test roots."));
		return true;
#else
		const FString CachePath = ModuleApiMakeCachePath();
		// Deleted after the fixture, whose teardown waits for the index to release the file.
		ON_SCOPE_EXIT
		{
			ModuleApiDeleteCacheFile(CachePath);
		};
		// Referenced content versions are looked up by the first path segment, and the scan skips unmounted packages.
		const FString Root = ModuleApiMakeUniqueRoot();
		const FString MountRoot = Root + TEXT("/");
		const FString ContentPath = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / FGuid::NewGuid().ToString() + TEXT("/");
		FPackageName::RegisterMountPoint(MountRoot, ContentPath);
		ON_SCOPE_EXIT
		{
			FPackageName::UnRegisterMountPoint(MountRoot, ContentPath);
			// Mounting creates the empty content folder.
			IFileManager::Get().DeleteDirectory(*ContentPath, /*RequireExists=*/false, /*Tree=*/true);
		};
		{
			const FModuleApiIndexTypeEnv Env(*this, 2, Root, PKG_Cooked);
			if (!Env.IsReady())
			{
				return false;
			}
			FScopedConsoleVariable ReferencedContent(TEXT("SemanticSearch.ReferencedContent"), TEXT("1"));
			if (!TestTrue(TEXT("The referenced content CVar is registered"), ReferencedContent.IsValid())
				|| !TestTrue(TEXT("The synthetic referenced assets are visible"), ISemanticSearchModule::IsAssetVisible(Env.GetAssets()[0])))
			{
				return false;
			}
			ISemanticSearchModule& Module = ISemanticSearchModule::Get();
			ON_SCOPE_EXIT
			{
				Module.UnmountProjectCache(CachePath);
				Env.GetFixture().Flush();
			};
			const int32 AssetCount = Env.GetAssets().Num();
			const auto AreAllResident = [AssetCount](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == AssetCount;
			};
			const auto AreAllSearchable = [&Env]()
			{
				const TOptional<TArray<FHybridSearchResult>> Results = Env.GetFixture().Search(FString(), {1.0f, 0.0f}, Env.GetAssets().Num());
				bool bAllFound = true;
				for (const FAssetData& Asset : Env.GetAssets())
				{
					bAllFound = ModuleApiResultsContain(Results, GetAssetIndexID(Asset)) && bAllFound;
				}
				return bAllFound;
			};
			TMap<FString, FString> RootVersions;
			RootVersions.Add(Root, TEXT("1"));

			int32 EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();
			Module.MountReferencedContent(CachePath, RootVersions);
			Env.WaitUntilIdle(TEXT("the referenced assets are indexed"), AreAllResident);
			TestEqual(TEXT("Mounting referenced content embeds each visible supported asset under its roots once"),
				Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests, AssetCount);
			TestTrue(TEXT("The referenced assets are searchable"), AreAllSearchable());

			EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();
			Module.MountReferencedContent(CachePath, RootVersions);
			Env.WaitUntilIdle(TEXT("the unchanged referenced roots are scanned"), AreAllResident);
			TestEqual(TEXT("Mounting the same root version again indexes nothing"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests, 0);

			RootVersions[Root] = TEXT("2");
			EmbeddingRequests = Env.GetProvider().EmbeddingRequestCount.load();
			Module.MountReferencedContent(CachePath, RootVersions);
			Env.WaitUntilIdle(TEXT("the referenced assets of the new root version are indexed"), [&Env, EmbeddingRequests, AssetCount](const FSemanticSearchIndexStats& Stats)
			{
				return Stats.VectorCount == AssetCount && Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests >= AssetCount;
			});
			TestEqual(TEXT("A new root version re-indexes each asset under the root"), Env.GetProvider().EmbeddingRequestCount.load() - EmbeddingRequests, AssetCount);
			TestTrue(TEXT("The re-indexed referenced assets are searchable"), AreAllSearchable());
		}
		return true;
#endif
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
