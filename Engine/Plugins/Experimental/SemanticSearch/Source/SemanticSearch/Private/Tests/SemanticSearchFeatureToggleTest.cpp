// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ISemanticSearchModule.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetProcessorManager.h"
#include "AssetSearchCache.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "TextIndex/BM25Index.h"
#include "UObject/SoftObjectPath.h"
#include "VectorIndex/FlatVectorIndex.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "IContentBrowserSingleton.h"
#include "Misc/NamePermissionList.h"
#include "Misc/CoreDelegates.h"
#include "UObject/Package.h"
#include "SemanticSearchModule.h"
#include "HybridSearchIndex.h"
#include "EmbeddingProviders/SemanticHttpUtils.h"
#include "HttpModule.h"
#include "HttpRequestAdapter.h"
#include "Interfaces/IHttpRequest.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "CoreTypes.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformProcess.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "Async/Async.h"
#include "Misc/ScopeExit.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Templates/Function.h"
#include "Dom/JsonObject.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "Logging/LogVerbosity.h"
#include <atomic>
#include "UObject/UObjectGlobals.h"

namespace UE::SemanticSearch::Private
{

class FFeatureToggleHttpRequest : public FHttpRequestAdapterBase
{
public:
	FFeatureToggleHttpRequest()
		: FHttpRequestAdapterBase(FHttpModule::Get().CreateRequest())
	{
	}

	virtual bool ProcessRequest() override
	{
		++StartCount;
		if (OnStarted)
		{
			OnStarted();
		}
		return true;
	}

	virtual void CancelRequest() override
	{
		++CancelCount;
		if (bCompleteOnCancel)
		{
			Complete();
		}
	}

	void Complete()
	{
		OnProcessRequestComplete().ExecuteIfBound(AsShared(), nullptr, false);
	}

	bool bCompleteOnCancel = true;
	int32 StartCount = 0;
	int32 CancelCount = 0;
	TFunction<void()> OnStarted;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchFeatureToggleTest,
	"System.SemanticSearch.FeatureToggle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchFeatureToggleTest::RunTest(const FString& Parameters)
{
	IConsoleManager& ConsoleManager = IConsoleManager::Get();
	IConsoleVariable* Enabled = ConsoleManager.FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
	if (!TestNotNull(TEXT("Feature CVar is registered"), Enabled))
	{
		return false;
	}

	ISemanticSearchModule& Module = ISemanticSearchModule::Get();
	const int32 OriginalValue = Enabled->GetInt();
	const EConsoleVariableFlags OriginalFlags = Enabled->GetFlags();
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const bool bOriginalAutoIndex = Settings->bAutoIndexCachedOnStartup;
	Settings->bAutoIndexCachedOnStartup = false;
	ON_SCOPE_EXIT
	{
		Enabled->Set(OriginalValue, ECVF_SetByConsole);
		Enabled->SetFlags(OriginalFlags);
		ConsoleManager.CallAllConsoleVariableSinks();
		Settings->bAutoIndexCachedOnStartup = bOriginalAutoIndex;
	};

	Enabled->Set(1, ECVF_SetByConsole);
	ConsoleManager.CallAllConsoleVariableSinks();
	Module.Initialize();
	const TSharedPtr<IEmbeddingProvider> Provider = Module.GetEmbeddingProvider();
	const uint32 EnabledRevision = FSemanticSearchModule::GetEnabledStateRevision();
	TestTrue(TEXT("Feature initializes when enabled"), Module.IsInitialized());
	TestNotNull(TEXT("Enabled provider exists"), Provider.Get());

	auto TestCommandRegistrations = [this, &ConsoleManager](bool bExpectedRegistered)
	{
		const TCHAR* CommandNames[] = {
			TEXT("SemanticSearch.IndexStats"),
			TEXT("SemanticSearch.IndexAll"),
			TEXT("SemanticSearch.TestSearch"),
			TEXT("SemanticSearch.TestCaption"),
			TEXT("SemanticSearch.TestEmbedding"),
			TEXT("SemanticSearch.ShowAssetCaption"),
			TEXT("SemanticSearch.CaptureVisuals.CaptureSelectedAssets"),
		};
		for (const TCHAR* CommandName : CommandNames)
		{
			TestEqual(FString::Printf(TEXT("%s registration follows feature state"), CommandName),
				ConsoleManager.FindConsoleObject(CommandName) != nullptr, bExpectedRegistered);
		}
	};

	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	auto TestAssetSubscriptions = [this, &Module, &AssetRegistry](bool bExpectedBound)
	{
		TestEqual(TEXT("Package-save subscription follows feature state"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(&Module), bExpectedBound);
		TestEqual(TEXT("Asset-rename subscription follows feature state"), AssetRegistry.OnAssetRenamed().IsBoundToObject(&Module), bExpectedBound);
		TestEqual(TEXT("Asset-remove subscription follows feature state"), AssetRegistry.OnAssetRemoved().IsBoundToObject(&Module), bExpectedBound);
		TestEqual(TEXT("Files-loaded subscription follows feature state"), AssetRegistry.OnFilesLoaded().IsBoundToObject(&Module), bExpectedBound);
		TestFalse(TEXT("Index persistence does not subscribe to pre-exit"), FCoreDelegates::OnEnginePreExit.IsBoundToObject(&Module));
	};
	TestAssetSubscriptions(true);
	TestCommandRegistrations(true);
	Module.Initialize();
	TestTrue(TEXT("Repeated initialization retains the provider"), Module.GetEmbeddingProvider() == Provider);
	TestAssetSubscriptions(true);
	TestCommandRegistrations(true);

	const TSharedRef<FThrottledRequestQueue> RequestQueue = MakeShared<FThrottledRequestQueue>();
	RequestQueue->MaxConcurrent = 1;
	const TSharedRef<FFeatureToggleHttpRequest> ActiveHttp = MakeShared<FFeatureToggleHttpRequest>();
	const TSharedRef<FFeatureToggleHttpRequest> QueuedHttp = MakeShared<FFeatureToggleHttpRequest>();
	int32 HttpCompletionCount = 0;
	FString HttpError;
	auto CompleteHttp = [&HttpCompletionCount, &HttpError](FEmbeddingResponse&& Response)
	{
		++HttpCompletionCount;
		HttpError = MoveTemp(Response.ErrorMessage);
	};
	auto ParseBody = [](const TSharedRef<FJsonObject>& Json, FEmbeddingResponse& Response)
	{
	};
	DispatchHttpJsonRequest<FEmbeddingResponse>(ActiveHttp, RequestQueue, nullptr, CopyTemp(CompleteHttp), CopyTemp(ParseBody));
	DispatchHttpJsonRequest<FEmbeddingResponse>(QueuedHttp, RequestQueue, nullptr, CopyTemp(CompleteHttp), CopyTemp(ParseBody));
	TestEqual(TEXT("One request starts while the other waits"), ActiveHttp->StartCount + QueuedHttp->StartCount, 1);

	const TSharedRef<FThrottledRequestQueue> DelayedQueue = MakeShared<FThrottledRequestQueue>();
	const TSharedRef<FFeatureToggleHttpRequest> DelayedHttp = MakeShared<FFeatureToggleHttpRequest>();
	DelayedHttp->bCompleteOnCancel = false;
	DispatchHttpJsonRequest<FEmbeddingResponse>(DelayedHttp, DelayedQueue, nullptr, CopyTemp(CompleteHttp), CopyTemp(ParseBody));

	const TSharedRef<FThrottledRequestQueue> DdcQueue = MakeShared<FThrottledRequestQueue>();
	DdcQueue->MaxConcurrent = 0;
	const TSharedRef<FFeatureToggleHttpRequest> DdcHttp = MakeShared<FFeatureToggleHttpRequest>();
	const TSharedRef<DerivedData::FRequestOwner> DdcOwner = MakeShared<DerivedData::FRequestOwner>(DerivedData::EPriority::Normal);
	const TSharedRef<std::atomic<int32>> DdcCompletionCount = MakeShared<std::atomic<int32>>(0);
	DispatchHttpJsonRequest<FEmbeddingResponse>(DdcHttp, DdcQueue, &DdcOwner.Get(),
		[DdcCompletionCount](FEmbeddingResponse&& Response)
		{
			DdcCompletionCount->fetch_add(Response.ErrorMessage.Contains(TEXT("disabled")) ? 1 : 100);
		}, CopyTemp(ParseBody));

	Module.SetIndexingPending();
	Enabled->Set(0, ECVF_SetByConsole);
	ConsoleManager.CallAllConsoleVariableSinks();
	TestFalse(TEXT("Feature is disabled"), ISemanticSearchModule::IsEnabled());
	TestAssetSubscriptions(false);
	TestCommandRegistrations(false);
	TestEqual(TEXT("Disabling completes active and queued HTTP requests"), HttpCompletionCount, 2);
	TestEqual(TEXT("Active HTTP request is canceled"), ActiveHttp->CancelCount, 1);
	TestEqual(TEXT("Queued HTTP request never starts"), QueuedHttp->StartCount, 0);
	TestTrue(TEXT("HTTP completion explains feature disable"), HttpError.Contains(TEXT("disabled")));
	RequestQueue->CancelPending();
	TestEqual(TEXT("Clearing canceled queue entries does not complete twice"), HttpCompletionCount, 2);

	if (Provider)
	{
		bool bCaptionRejected = false;
		bool bEmbeddingRejected = false;
		Provider->GenerateCaptionAsync({}, [&bCaptionRejected](FCaptionResponse&& Response)
		{
			bCaptionRejected = Response.ErrorMessage.Contains(TEXT("disabled"));
		}, nullptr);
		Provider->GenerateEmbeddingAsync(TEXT("test"), [&bEmbeddingRejected](FEmbeddingResponse&& Response)
		{
			bEmbeddingRejected = Response.ErrorMessage.Contains(TEXT("disabled"));
		}, nullptr);
		TestTrue(TEXT("Retained provider rejects captions while disabled"), bCaptionRejected);
		TestTrue(TEXT("Retained provider rejects embeddings while disabled"), bEmbeddingRejected);
	}
	TestNull(TEXT("Disabled provider is not exposed"), Module.GetEmbeddingProvider().Get());
	TestFalse(TEXT("Disabled index is not exposed as initialized"), Module.IsInitialized());
	const FSemanticSearchIndexStats UnloadedStats = FHybridSearchIndex::Get().GetCachedIndexStats();
	TestFalse(TEXT("Disabling unloads the underlying index"), UnloadedStats.bIsInitialized);
	TestFalse(TEXT("Disabling clears the loading state"), UnloadedStats.bIsLoading);
	TestEqual(TEXT("Disabling releases resident vectors"), UnloadedStats.VectorCount, 0);
	TestEqual(TEXT("Disabling releases resident text"), UnloadedStats.BM25Count, 0);
	TestEqual(TEXT("Disabling releases vector storage"), UnloadedStats.EstimatedVectorMemoryBytes, int64(0));
	TestEqual(TEXT("Disabling releases text storage"), UnloadedStats.EstimatedBM25MemoryBytes, int64(0));
	TestTrue(TEXT("Disabling invalidates asynchronous work"), EnabledRevision != FSemanticSearchModule::GetEnabledStateRevision());

	{
		const FString Directory = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / FGuid::NewGuid().ToString();
		const FString ProjectPath = Directory / TEXT("Project.cache");
		const FString OtherPath = Directory / TEXT("Other.cache");
		const FString Root = TEXT("/SemanticSearchProject_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		TArray<FString> Roots = {Root};
		Module.MountProjectCache(ProjectPath, Roots);
		Roots.Add(Root + TEXT("_NewPlugin"));
		Module.MountProjectCache(ProjectPath, Roots);
		AddExpectedMessage(TEXT("Project cache ownership overlaps at ") + Roots.Last(), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
		const TArray<FString> NewPluginRoots = {Roots.Last()};
		Module.MountProjectCache(OtherPath, NewPluginRoots);
		Module.UnmountProjectCache(OtherPath);
		Module.UnmountProjectCache(ProjectPath);
	}

	AddExpectedMessage(TEXT("Initialize rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessage(TEXT("IndexAllAssets rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	Module.Initialize();
	Module.SetIndexingPending();
	Module.IndexAllAssets(true);
	TestFalse(TEXT("Disabled operations cannot initialize the feature"), Module.IsInitialized());
	TestFalse(TEXT("Disabled operations cannot start indexing"), Module.IsIndexingInProgress());
	TestFalse(TEXT("Disabling clears pending progress"), Module.GetIndexStats().bIsIndexing);

	struct FCallbackState
	{
		int32 CompletionCount = 0;
	};
	TSharedRef<FCallbackState> State = MakeShared<FCallbackState>();
	AddExpectedMessage(TEXT("SearchAsync rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	Module.SearchAsync(
		FString(),
		{},
		1,
		{},
		TNumericLimits<float>::Max(),
		[this, State](TArray<FHybridSearchResult>&& Results)
		{
			TestTrue(TEXT("Disabled search completes on the game thread"), IsInGameThread());
			TestTrue(TEXT("Disabled search has no results"), Results.IsEmpty());
			++State->CompletionCount;
		});

	FHybridSearchIndex::Get().SearchAsync(FString(), {}, 1, {}, TNumericLimits<float>::Max(),
		[this, State](TArray<FHybridSearchResult>&& Results)
		{
			TestTrue(TEXT("Direct index search is rejected"), Results.IsEmpty());
			++State->CompletionCount;
		});
	AddExpectedMessage(TEXT("Indexing data request rejected: semantic search is disabled"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FAssetIndexingContext DisabledContext = FAssetProcessorManager::Get().CaptureIndexingContext();
	TestFalse(TEXT("Direct indexing data request is rejected"), FAssetProcessorManager::Get().GetIndexingData(FAssetData(), DisabledContext,
		[this](FAssetIndexingResult&& Result, FString&& Error, EAssetIndexFailureReason Reason)
		{
			AddError(TEXT("Rejected indexing requests must return false without scheduling a callback."));
		}));

	const uint32 DisabledRevision = FSemanticSearchModule::GetEnabledStateRevision();
	Enabled->Set(1, ECVF_SetByConsole);
	ConsoleManager.CallAllConsoleVariableSinks();
	TestTrue(TEXT("Live enabling restores the enabled state"), ISemanticSearchModule::IsEnabled());
	TestTrue(TEXT("Live enabling retains the module"), &ISemanticSearchModule::Get() == &Module);
	TestTrue(TEXT("Live enabling retains the configured provider"), Module.GetEmbeddingProvider() == Provider);
	TestTrue(TEXT("Live enabling restores initialization"), Module.IsInitialized());
	TestAssetSubscriptions(true);
	TestCommandRegistrations(true);
	TestFalse(TEXT("Re-enabling does not restore cancelled pending progress"), Module.GetIndexStats().bIsIndexing);
	TestTrue(TEXT("Re-enabling advances the revision"), DisabledRevision != FSemanticSearchModule::GetEnabledStateRevision());

	TestEqual(TEXT("Disabling requests cancellation of delayed HTTP"), DelayedHttp->CancelCount, 1);
	DelayedHttp->Complete();
	TestEqual(TEXT("Delayed HTTP completes once after re-enabling"), HttpCompletionCount, 3);
	TestTrue(TEXT("Re-enabling rejects the old response"), HttpError.Contains(TEXT("disabled")));

	const TSharedRef<FFeatureToggleHttpRequest> RacingHttp = MakeShared<FFeatureToggleHttpRequest>();
	RacingHttp->OnStarted = [Enabled, &ConsoleManager]()
	{
		Enabled->Set(0, ECVF_SetByConsole);
		ConsoleManager.CallAllConsoleVariableSinks();
	};
	DispatchHttpJsonRequest<FEmbeddingResponse>(RacingHttp, RequestQueue, nullptr, CopyTemp(CompleteHttp), CopyTemp(ParseBody));
	TestEqual(TEXT("Disabling during dispatch still cancels HTTP"), RacingHttp->CancelCount, 1);
	TestAssetSubscriptions(false);
	TestCommandRegistrations(false);
	TestEqual(TEXT("Dispatch cancellation completes once"), HttpCompletionCount, 4);
	TestEqual(TEXT("Canceled requests release all slots"), RequestQueue->InFlightCount, 0);
	TestEqual(TEXT("Canceled requests release all tokens"), RequestQueue->InFlightTokens, int64(0));

	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State, DdcOwner, DdcHttp, DdcCompletionCount, StartTime = FPlatformTime::Seconds()]()
	{
		if (State->CompletionCount == 2 && DdcOwner->Poll())
		{
			TestEqual(TEXT("Disabled DDC request completes once with an error"), DdcCompletionCount->load(), 1);
			TestEqual(TEXT("Queued DDC request never reaches HTTP"), DdcHttp->StartCount, 0);
			return true;
		}
		if (FPlatformTime::Seconds() - StartTime > 5.0)
		{
			AddError(TEXT("Disabled search or DDC request did not complete."));
			return true;
		}
		return false;
	}));
	return true;
}


struct FIndexLoadingTestState
{
	int32 OriginalEnabled = 0;
	EConsoleVariableFlags OriginalFlags = ECVF_Default;
	bool bOriginalAutoIndex = false;
	bool bOriginalHybrid = false;
	bool bReadyNotification = false;
	TSharedPtr<FPathPermissionList> PrivatePermissions;
	int32 MetadataResultCount = INDEX_NONE;
	std::atomic<bool> bSearchDeferred{false};
	std::atomic<bool> bConsumerWaitTimedOut{false};
	std::atomic<int32> ShutdownCompletions{0};
	std::atomic<bool> bShutdownResultsValid{true};
	int32 Phase = 0;
	double StartTime = FPlatformTime::Seconds();
	FString Path;
	FAssetData Asset;
	FAssetData SecondAsset;
	int64 HiddenID = 0;
	int64 StaleID = 0;
	FDelegateHandle ChangedHandle;

	~FIndexLoadingTestState()
	{
		if (PrivatePermissions)
		{
			PrivatePermissions->UnregisterOwner(FName("SemanticSearchIndexLoadingTest"));
		}
		FHybridSearchIndex::Get().OnIndexChanged().Remove(ChangedHandle);
		IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
		Enabled->Set(0, ECVF_SetByConsole);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		FHybridSearchIndex::Get().Unload();
		// Loading another cache waits for the retired save before fixture cleanup.
		FHybridSearchIndex::Get().LoadFromFile(FString());
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		Settings->bAutoIndexCachedOnStartup = bOriginalAutoIndex;
		Settings->bEnableHybridSearch = bOriginalHybrid;
		Enabled->Set(OriginalEnabled, ECVF_SetByConsole);
		Enabled->SetFlags(OriginalFlags);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		IFileManager::Get().Delete(*Path);
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchIndexLoadingTest,
	"System.SemanticSearch.Index.LoadingLifecycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchIndexLoadingTest::RunTest(const FString& Parameters)
{
	const FAssetData Asset = IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")), true);
	if (!TestTrue(TEXT("Loading fixture asset is registered"), Asset.IsValid()))
	{
		return false;
	}
	// The index never makes a hidden asset resident, and UEFN's visibility rules hide /Engine.
	if (!ISemanticSearchModule::IsAssetVisible(Asset))
	{
		AddInfo(TEXT("Skipped: the editor's visibility rules hide the /Engine/BasicShapes fixture assets."));
		return true;
	}
	TSharedRef<FIndexLoadingTestState> State = MakeShareable(new FIndexLoadingTestState(),
		[](FIndexLoadingTestState* Released)
		{
			if (IsInGameThread())
			{
				delete Released;
			}
			else
			{
				AsyncTask(ENamedThreads::GameThread, [Released]() { delete Released; });
			}
		});
	IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
	State->OriginalEnabled = Enabled->GetInt();
	State->OriginalFlags = Enabled->GetFlags();
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	State->bOriginalAutoIndex = Settings->bAutoIndexCachedOnStartup;
	State->bOriginalHybrid = Settings->bEnableHybridSearch;
	Settings->bAutoIndexCachedOnStartup = false;
	Settings->bEnableHybridSearch = true;
	Enabled->Set(1, ECVF_SetByConsole);
	IConsoleManager::Get().CallAllConsoleVariableSinks();
	ISemanticSearchModule::Get().Initialize();
	State->Asset = Asset;
	State->SecondAsset = IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cone.Cone")), true);
	if (!TestTrue(TEXT("Second loading fixture asset is registered"), State->SecondAsset.IsValid()))
	{
		return false;
	}
	State->PrivatePermissions = IContentBrowserSingleton::Get().GetShowPrivateContentPermissionList();
	State->PrivatePermissions->AddDenyListItem(FName("SemanticSearchIndexLoadingTest"), Asset.PackageName);
	State->PrivatePermissions->AddDenyListItem(FName("SemanticSearchIndexLoadingTest"), State->SecondAsset.PackageName);
	State->Path = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / (FGuid::NewGuid().ToString() + TEXT(".cache"));
	FAssetSearchCachePolicy Policy;
	Policy.Dimension = 2;
	Policy.VectorBytes = 2 * sizeof(float);
	{
		FAssetSearchCache Cache;
		Cache.Create(State->Path, Policy);
		FAssetSearchCacheRecord Record;
		Record.ID = GetAssetIndexID(Asset);
		Record.AssetPath = Asset.GetObjectPathString();
		const float Vector[] = {1.0f, 0.0f};
		Record.Vector.Append(reinterpret_cast<const uint8*>(Vector), sizeof(Vector));
		Record.Text = FBM25Index::BuildDocument(Record.AssetPath, TEXT("test cube"), {});
		TestTrue(TEXT("Stage visible fixture"), Cache.Put(Record));
		Record.ID = GetAssetIndexID(State->SecondAsset);
		Record.AssetPath = State->SecondAsset.GetObjectPathString();
		TestTrue(TEXT("Stage second visible fixture"), Cache.Put(Record));
		Record.AssetPath = TEXT("/Game/SemanticSearchMissingFixture.Hidden");
		Record.ID = State->HiddenID = GetAssetIndexID(Record.AssetPath);
		TestTrue(TEXT("Stage hidden fixture"), Cache.Put(Record));
		const FAssetData StaleAsset = IAssetRegistry::GetChecked().GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Sphere.Sphere")), true);
		if (!TestTrue(TEXT("Stale fixture asset is registered"), StaleAsset.IsValid()))
		{
			return false;
		}
		Record.AssetPath = StaleAsset.GetObjectPathString();
		Record.ID = State->StaleID = GetAssetIndexID(StaleAsset);
		const uint8 OldPackage[] = {1, 2, 3, 4};
		Record.PackageHash = FIoHash::HashBuffer(OldPackage, sizeof(OldPackage));
		const TOptional<FAssetPackageData> PackageData = IAssetRegistry::GetChecked().GetAssetPackageDataCopy(StaleAsset.PackageName);
		if (!TestTrue(TEXT("Stale fixture has a different saved hash"), PackageData && PackageData->GetPackageSavedHash() != Record.PackageHash))
		{
			return false;
		}
		TestTrue(TEXT("Stage an outdated cached payload"), Cache.Put(Record));
		if (!TestTrue(TEXT("Save loading fixture"), Cache.Save(State->Path)))
		{
			return false;
		}
	}
	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	if (!Index.Unload())
	{
		AddError(TEXT("Could not unload the previous index."));
		return false;
	}
	FFlatVectorIndex Expected(2);
	if (!TestTrue(TEXT("Open fixture"), Index.LoadFromFile(State->Path, &Expected)))
	{
		return false;
	}
	TestTrue(TEXT("Opening reports loading before any worker starts"), Index.GetCachedIndexStats().bIsLoading);
	State->ChangedHandle = Index.OnIndexChanged().AddLambda([WeakState = TWeakPtr<FIndexLoadingTestState>(State)](bool bSuccess)
	{
		if (TSharedPtr<FIndexLoadingTestState> PinnedState = WeakState.Pin())
		{
			PinnedState->bReadyNotification |= bSuccess && !FHybridSearchIndex::Get().GetCachedIndexStats().bIsLoading;
		}
	});
	Index.StartCommandQueue();
	Index.SetAssetVisibilityFilter(ISemanticSearchModule::GetAssetVisibilityFilter());
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
		if (FPlatformTime::Seconds() - State->StartTime > 30.0)
		{
			AddError(TEXT("Index loading lifecycle timed out."));
			return true;
		}
		if (State->Phase == 0)
		{
			if (Stats.bIsLoading || !State->bReadyNotification)
			{
				return false;
			}
			TestEqual(TEXT("Only registered assets with current cached data become resident"), Stats.VectorCount, 2);
			TestEqual(TEXT("Text is ready with the vectors"), Stats.BM25Count, 2);
			TestTrue(TEXT("Loaded index owns vector memory"), Stats.EstimatedVectorMemoryBytes > 0);
			State->Phase = 1;
			// Quantize completes on the consumer, after this batch has processed metadata updates.
			Index.QuantizeAsync({}, [State](TArray<uint8>&&, bool)
			{
				FAssetData Restricted[] = {State->Asset, State->SecondAsset};
				for (FAssetData& RestrictedAsset : Restricted)
				{
					RestrictedAsset.PackageFlags |= PKG_NotExternallyReferenceable;
				}
				FHybridSearchIndex& Index = FHybridSearchIndex::Get();
				Index.UpdateAssetMetadata(Restricted);
				Index.SearchAsync(TEXT("test cube"), {1.0f, 0.0f}, 2, {GetAssetIndexID(State->Asset), GetAssetIndexID(State->SecondAsset)}, TNumericLimits<float>::Max(),
					[State](TArray<FHybridSearchResult>&& Results)
					{
						State->MetadataResultCount = Results.Num();
					});
			});
			return false;
		}
		if (State->Phase == 1)
		{
			if (State->MetadataResultCount == INDEX_NONE)
			{
				return false;
			}
			TestEqual(TEXT("Search waits for the whole metadata restriction batch"), State->MetadataResultCount, 0);
			State->MetadataResultCount = INDEX_NONE;
			State->Phase = 2;
			Index.UpdateAssetMetadata({State->Asset, State->SecondAsset});
			Index.SearchAsync(TEXT("test cube"), {1.0f, 0.0f}, 2, {GetAssetIndexID(State->Asset), GetAssetIndexID(State->SecondAsset)}, TNumericLimits<float>::Max(),
				[State](TArray<FHybridSearchResult>&& Results)
				{
					State->MetadataResultCount = Results.Num();
				});
			return false;
		}
		if (State->Phase == 2)
		{
			if (State->MetadataResultCount == INDEX_NONE)
			{
				return false;
			}
			TestEqual(TEXT("Restoring access reloads both cached assets before search"), State->MetadataResultCount, 2);
			Index.Remove(State->Asset);
			Index.Remove(State->SecondAsset);
			State->Phase = 3;
			return false;
		}
		if (Stats.VectorCount != 0)
		{
			return false;
		}
		if (State->Phase == 3)
		{
			State->Phase = 4;
			Index.QuantizeAsync({}, [State](TArray<uint8>&&, bool)
			{
				FHybridSearchIndex& Index = FHybridSearchIndex::Get();
				// A metadata revision newer than this consumer batch defers the search.
				Index.UpdateAssetMetadata({State->Asset, State->SecondAsset});
				Index.SearchAsync(TEXT("test cube"), {1.0f, 0.0f}, 1, {}, TNumericLimits<float>::Max(),
					[State](TArray<FHybridSearchResult>&& Results)
					{
						if (!IsInGameThread() || !Results.IsEmpty())
						{
							State->bShutdownResultsValid = false;
						}
						++State->ShutdownCompletions;
					});
				Index.QuantizeAsync({}, [State](TArray<uint8>&&, bool)
				{
					State->bSearchDeferred = true;
					const double Deadline = FPlatformTime::Seconds() + 5.0;
					while (ISemanticSearchModule::IsEnabled() && FPlatformTime::Seconds() < Deadline)
					{
						FPlatformProcess::SleepNoStats(0.001f);
					}
					State->bConsumerWaitTimedOut = ISemanticSearchModule::IsEnabled();
				});
			});
			return false;
		}
		if (State->Phase == 4)
		{
			if (!State->bSearchDeferred)
			{
				return false;
			}
			TestEqual(TEXT("Deferred search has not completed before disabling"), State->ShutdownCompletions.load(), 0);
			Index.SearchAsync(TEXT("test cube"), {1.0f, 0.0f}, 1, {}, TNumericLimits<float>::Max(),
				[State](TArray<FHybridSearchResult>&& Results)
				{
					if (!IsInGameThread() || !Results.IsEmpty())
					{
						State->bShutdownResultsValid = false;
					}
					++State->ShutdownCompletions;
				});
			IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"))->Set(0, ECVF_SetByConsole);
			IConsoleManager::Get().CallAllConsoleVariableSinks();
			// The stopped consumer keeps these queries pending until Unload completes them.
			const auto OnCanceledIDs = [State](TSet<int64>&& IDs)
			{
				if (!IsInGameThread() || !IDs.IsEmpty())
				{
					State->bShutdownResultsValid = false;
				}
				++State->ShutdownCompletions;
			};
			Index.ContainsAsync({GetAssetIndexID(State->Asset)}, OnCanceledIDs);
			Index.IsFailedAsync({GetAssetIndexID(State->Asset)}, OnCanceledIDs);
			Index.IsRetryableFailedAsync({GetAssetIndexID(State->Asset)}, OnCanceledIDs);
			Index.ExtractEmbeddingsAsync({GetAssetIndexID(State->Asset)}, [State](TArray<int64>&& IDs, TArray<float>&& Vectors, int32 Dimension)
			{
				if (!IsInGameThread() || !IDs.IsEmpty() || !Vectors.IsEmpty() || Dimension != 0)
				{
					State->bShutdownResultsValid = false;
				}
				++State->ShutdownCompletions;
			});
			Index.QuantizeAsync({}, [State](TArray<uint8>&& Codes, bool bSuccess)
			{
				if (!Codes.IsEmpty() || bSuccess)
				{
					State->bShutdownResultsValid = false;
				}
				++State->ShutdownCompletions;
			});
			Index.Unload();
			State->Phase = 5;
			return false;
		}
		if (State->ShutdownCompletions < 7)
		{
			return false;
		}
		TestFalse(TEXT("The consumer was released by disabling"), State->bConsumerWaitTimedOut.load());
		TestEqual(TEXT("Every queued query and deferred search completes once"), State->ShutdownCompletions.load(), 7);
		TestTrue(TEXT("Shutdown completions run on the game thread with empty results"), State->bShutdownResultsValid.load());
		FAssetSearchCache Saved;
		FAssetSearchCachePolicy SavedPolicy;
		TSet<int64> SavedIDs;
		if (!Saved.Open(State->Path, SavedPolicy) || !Saved.Enumerate([&SavedIDs](const FAssetSearchCacheMetadata& Record)
		{
			SavedIDs.Add(Record.ID);
			return true;
		}) || SavedIDs.Contains(GetAssetIndexID(State->Asset)))
		{
			return false;
		}
		const FSemanticSearchIndexStats Unloaded = Index.GetCachedIndexStats();
		TestFalse(TEXT("CVar disable releases the loaded index"), Unloaded.bIsInitialized);
		TestFalse(TEXT("CVar disable clears loading"), Unloaded.bIsLoading);
		TestEqual(TEXT("CVar disable releases vector storage"), Unloaded.EstimatedVectorMemoryBytes, int64(0));
		TestEqual(TEXT("CVar disable releases text storage"), Unloaded.EstimatedBM25MemoryBytes, int64(0));
		TestTrue(TEXT("Saved cache survives disable"), IFileManager::Get().FileExists(*State->Path));
		TestFalse(TEXT("Disable persists the pending removal"), SavedIDs.Contains(GetAssetIndexID(State->Asset)));
		TestTrue(TEXT("Disable preserves the hidden record"), SavedIDs.Contains(State->HiddenID));
		TestTrue(TEXT("Rejecting stale residency does not delete saved records"), SavedIDs.Contains(State->StaleID));
		return true;
	}));
	return true;
}

struct FResultInvalidationTestState
{
	int32 OriginalEnabled = 0;
	EConsoleVariableFlags OriginalFlags = ECVF_Default;
	bool bOriginalAutoIndex = false;
	bool bOriginalHybrid = false;
	TSharedPtr<FPathPermissionList> PrivatePermissions;
	TOptional<TArray<int64>> ResultIDs;
	int32 Phase = 0;
	double StartTime = FPlatformTime::Seconds();
	FString Path;
	FAssetData Cube;
	FAssetData Cone;
	FAssetData Sphere;

	~FResultInvalidationTestState()
	{
		if (PrivatePermissions)
		{
			PrivatePermissions->UnregisterOwner(FName("SemanticSearchResultInvalidationTest"));
		}
		IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
		Enabled->Set(0, ECVF_SetByConsole);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		FHybridSearchIndex::Get().Unload();
		// Loading another cache waits for the retired save before fixture cleanup.
		FHybridSearchIndex::Get().LoadFromFile(FString());
		USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
		Settings->bAutoIndexCachedOnStartup = bOriginalAutoIndex;
		Settings->bEnableHybridSearch = bOriginalHybrid;
		Enabled->Set(OriginalEnabled, ECVF_SetByConsole);
		Enabled->SetFlags(OriginalFlags);
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		IFileManager::Get().Delete(*Path);
	}

	static void Search(const TSharedRef<FResultInvalidationTestState>& State)
	{
		State->ResultIDs.Reset();
		FHybridSearchIndex::Get().SearchAsync(TEXT("test cube"), {1.0f, 0.0f}, 2, {}, TNumericLimits<float>::Max(),
			[State](TArray<FHybridSearchResult>&& Results)
			{
				TArray<int64> IDs;
				for (const FHybridSearchResult& Result : Results)
				{
					IDs.Add(Result.ID);
				}
				State->ResultIDs = MoveTemp(IDs);
			});
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSemanticSearchResultInvalidationTest,
	"System.SemanticSearch.Index.PerResultInvalidation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchResultInvalidationTest::RunTest(const FString& Parameters)
{
	IAssetRegistry& AssetRegistry = IAssetRegistry::GetChecked();
	TSharedRef<FResultInvalidationTestState> State = MakeShareable(new FResultInvalidationTestState(),
		[](FResultInvalidationTestState* Released)
		{
			if (IsInGameThread())
			{
				delete Released;
			}
			else
			{
				AsyncTask(ENamedThreads::GameThread, [Released]() { delete Released; });
			}
		});
	State->Cube = AssetRegistry.GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube")), true);
	State->Cone = AssetRegistry.GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Cone.Cone")), true);
	State->Sphere = AssetRegistry.GetAssetByObjectPath(FSoftObjectPath(TEXT("/Engine/BasicShapes/Sphere.Sphere")), true);
	if (!TestTrue(TEXT("Fixture assets are registered"), State->Cube.IsValid() && State->Cone.IsValid() && State->Sphere.IsValid()))
	{
		return false;
	}
	// The index never makes a hidden asset resident, and UEFN's visibility rules hide /Engine.
	if (!ISemanticSearchModule::IsAssetVisible(State->Cube) || !ISemanticSearchModule::IsAssetVisible(State->Cone)
		|| !ISemanticSearchModule::IsAssetVisible(State->Sphere))
	{
		AddInfo(TEXT("Skipped: the editor's visibility rules hide the /Engine/BasicShapes fixture assets."));
		return true;
	}
	const TOptional<FAssetPackageData> CubePackage = AssetRegistry.GetAssetPackageDataCopy(State->Cube.PackageName);
	const TOptional<FAssetPackageData> ConePackage = AssetRegistry.GetAssetPackageDataCopy(State->Cone.PackageName);
	if (!TestTrue(TEXT("Fixture packages have saved versions"), CubePackage && ConePackage
		&& !CubePackage->GetPackageSavedHash().IsZero() && !ConePackage->GetPackageSavedHash().IsZero()))
	{
		return false;
	}

	IConsoleVariable* Enabled = IConsoleManager::Get().FindConsoleVariable(TEXT("SemanticSearch.Enabled"));
	State->OriginalEnabled = Enabled->GetInt();
	State->OriginalFlags = Enabled->GetFlags();
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	State->bOriginalAutoIndex = Settings->bAutoIndexCachedOnStartup;
	State->bOriginalHybrid = Settings->bEnableHybridSearch;
	Settings->bAutoIndexCachedOnStartup = false;
	Settings->bEnableHybridSearch = true;
	Enabled->Set(1, ECVF_SetByConsole);
	IConsoleManager::Get().CallAllConsoleVariableSinks();
	ISemanticSearchModule::Get().Initialize();
	// The deny entry hides the cone only once its metadata is marked private, as access metadata updates do.
	State->PrivatePermissions = IContentBrowserSingleton::Get().GetShowPrivateContentPermissionList();
	State->PrivatePermissions->AddDenyListItem(FName("SemanticSearchResultInvalidationTest"), State->Cone.PackageName);
	State->Path = FPaths::ProjectIntermediateDir() / TEXT("SemanticSearchTests") / (FGuid::NewGuid().ToString() + TEXT(".cache"));
	FAssetSearchCachePolicy Policy;
	Policy.Dimension = 2;
	Policy.VectorBytes = 2 * sizeof(float);
	{
		FAssetSearchCache Cache;
		Cache.Create(State->Path, Policy);
		const float Vector[] = {1.0f, 0.0f};
		for (const TPair<const FAssetData*, FIoHash>& Fixture : {TPair<const FAssetData*, FIoHash>(&State->Cube, CubePackage->GetPackageSavedHash()),
			TPair<const FAssetData*, FIoHash>(&State->Cone, ConePackage->GetPackageSavedHash())})
		{
			FAssetSearchCacheRecord Record;
			Record.ID = GetAssetIndexID(*Fixture.Key);
			Record.AssetPath = Fixture.Key->GetObjectPathString();
			Record.PackageHash = Fixture.Value;
			Record.Vector.Append(reinterpret_cast<const uint8*>(Vector), sizeof(Vector));
			Record.Text = FBM25Index::BuildDocument(Record.AssetPath, TEXT("test cube"), {});
			TestTrue(TEXT("Stage a versioned fixture"), Cache.Put(Record));
		}
		if (!TestTrue(TEXT("Save the invalidation fixture"), Cache.Save(State->Path)))
		{
			return false;
		}
	}

	FHybridSearchIndex& Index = FHybridSearchIndex::Get();
	if (!Index.Unload())
	{
		AddError(TEXT("Could not unload the previous index."));
		return false;
	}
	FFlatVectorIndex Expected(2);
	if (!TestTrue(TEXT("Open the invalidation fixture"), Index.LoadFromFile(State->Path, &Expected)))
	{
		return false;
	}
	Index.StartCommandQueue();
	Index.SetAssetVisibilityFilter(ISemanticSearchModule::GetAssetVisibilityFilter());
	ADD_LATENT_AUTOMATION_COMMAND(FFunctionLatentCommand([this, State]()
	{
		FHybridSearchIndex& Index = FHybridSearchIndex::Get();
		if (FPlatformTime::Seconds() - State->StartTime > 30.0)
		{
			AddError(TEXT("Per-result invalidation test timed out."));
			return true;
		}
		if (State->Phase == 0)
		{
			const FSemanticSearchIndexStats Stats = Index.GetCachedIndexStats();
			if (Stats.bIsLoading || Stats.VectorCount != 2)
			{
				return false;
			}
			// Updates submitted after a search used to reject it outright.
			FResultInvalidationTestState::Search(State);
			Index.UpdateAssetMetadata({State->Sphere});
			Index.UpdateSavedAssets({State->Sphere});
			State->Phase = 1;
			return false;
		}
		if (!State->ResultIDs)
		{
			return false;
		}
		const TArray<int64> Results = *State->ResultIDs;
		if (State->Phase == 1)
		{
			TestEqual(TEXT("Unrelated access and saved-version updates keep both results"), Results.Num(), 2);
			// The registry keeps the old hash until it rescans; the save's own hash already supersedes the record.
			FResultInvalidationTestState::Search(State);
			Index.UpdateSavedAssets({State->Cube}, FIoHash::HashBuffer("newer cube", 10));
			State->Phase = 2;
			return false;
		}
		if (State->Phase == 2)
		{
			TestTrue(TEXT("A saved change withholds only its own result"),
				Results.Num() == 1 && Results[0] == GetAssetIndexID(State->Cone));
			// Saving also refreshes loaded tags; that access update must not restore the superseded version.
			Index.UpdateAssetMetadata({State->Cube});
			FResultInvalidationTestState::Search(State);
			State->Phase = 3;
			return false;
		}
		if (State->Phase == 3)
		{
			TestTrue(TEXT("Access updates cannot restore a version replaced by an unrescanned save"),
				Results.Num() == 1 && Results[0] == GetAssetIndexID(State->Cone));
			FAssetData RestrictedCone = State->Cone;
			RestrictedCone.PackageFlags |= PKG_NotExternallyReferenceable;
			FResultInvalidationTestState::Search(State);
			Index.UpdateAssetMetadata({RestrictedCone});
			State->Phase = 4;
			return false;
		}
		TestEqual(TEXT("A revocation applies to a search submitted before it"), Results.Num(), 0);
		return true;
	}));
	return true;
}

}

#endif
