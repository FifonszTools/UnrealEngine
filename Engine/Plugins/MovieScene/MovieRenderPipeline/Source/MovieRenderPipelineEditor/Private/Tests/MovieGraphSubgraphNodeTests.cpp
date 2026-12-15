// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "MovieGraphEditorTestUtilities.h"

#include "Async/Async.h"
#include "AutoRTFM.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "Graph/MovieGraphConfig.h"
#include "Graph/Nodes/MovieGraphInputNode.h"
#include "Graph/Nodes/MovieGraphOutputNode.h"
#include "Graph/Nodes/MovieGraphSelectNode.h"
#include "Graph/Nodes/MovieGraphSubgraphNode.h"
#include "Graph/Nodes/MovieGraphVariableNode.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Internationalization/Text.h"
#include "Misc/AutomationTest.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/Linker.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"

namespace UE::MovieGraph::Private::Tests::Subgraph
{
namespace
{
constexpr EAutomationTestFlags SubgraphTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter;

/**
 * A graph asset in a package that can be saved to disk. The package has a mount point of its own, which is removed along with the saved file
 * when this is destroyed.
 */
class FSavableGraph
{
public:
	explicit FSavableGraph(const TCHAR* InAssetName)
	{
		// The package stays loaded after the test, so the mount root (and so the package name) is new each run
		const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		MountRoot = FString::Printf(TEXT("/MovieGraphSubgraphNodeTests_%s/"), *RunId);
		MountContentDir = FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("MovieGraphSubgraphNodeTests"), RunId) + TEXT("/");
		FPackageName::RegisterMountPoint(MountRoot, MountContentDir);

		const FString PackageName = MountRoot + InAssetName;
		Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		Package.Reset(CreatePackage(*PackageName));
		Graph.Reset(NewObject<UMovieGraphConfig>(Package.Get(), InAssetName, RF_Public | RF_Standalone | RF_Transactional));
	}

	~FSavableGraph()
	{
		ResetLoaders(Package.Get());
		ForEachObjectWithPackage(Package.Get(), [](UObject* Object)
		{
			Object->ClearFlags(RF_Standalone);
			return true;
		});

		IFileManager::Get().Delete(*Filename);
		IFileManager::Get().DeleteDirectory(*MountContentDir, false, true);
		FPackageName::UnRegisterMountPoint(MountRoot, MountContentDir);
	}

	UE_NONCOPYABLE(FSavableGraph)

	/** Saves the package the way a user's save does. Returns whether the package was saved. */
	bool Save() const
	{
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		return UPackage::SavePackage(Package.Get(), Graph.Get(), *Filename, SaveArgs);
	}

	UMovieGraphConfig* GetGraph() const
	{
		return Graph.Get();
	}

	/** The root that the graph's package is mounted under, with a slash at each end. */
	const FString& GetMountRoot() const
	{
		return MountRoot;
	}

private:
	FString MountRoot;
	FString MountContentDir;
	FString Filename;
	TStrongObjectPtr<UPackage> Package;
	TStrongObjectPtr<UMovieGraphConfig> Graph;
};
}

/** A worker-created node binds at PostLoad if loading, or on the next game thread tick if fresh. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphSubgraphRegistrationThreadTest, "VirtualProduction.MovieGraph.Subgraph.RegistersForSavesOnGameThread", SubgraphTestFlags);
bool FMovieGraphSubgraphRegistrationThreadTest::RunTest(const FString& Parameters)
{
	if (!FPlatformProcess::SupportsMultithreading())
	{
		return true;
	}

	UMovieGraphSubgraphNode* SubgraphNode = nullptr;
	UMovieGraphSubgraphNode* LoadingNode = nullptr;
	bool bConstructedOffGameThread = false;
	Async(EAsyncExecution::Thread, [&SubgraphNode, &LoadingNode, &bConstructedOffGameThread]()
	{
		bConstructedOffGameThread = !IsInGameThread();
		SubgraphNode = NewObject<UMovieGraphSubgraphNode>(GetTransientPackage());
		// Exercise the loading path on a worker even when the editor's async loading thread is disabled.
		LoadingNode = NewObject<UMovieGraphSubgraphNode>(GetTransientPackage(), NAME_None, RF_NeedPostLoad);
	}).Wait();

	if (!TestNotNull(TEXT("The subgraph node is constructed"), SubgraphNode))
	{
		return false;
	}

	// An object that is made on another thread is kept from garbage collection until its Async flag is cleared
	ON_SCOPE_EXIT
	{
		SubgraphNode->AtomicallyClearInternalFlags(EInternalObjectFlags::Async);
		LoadingNode->AtomicallyClearInternalFlags(EInternalObjectFlags::Async);
	};

	TestTrue(TEXT("The subgraph node is constructed on another thread"), bConstructedOffGameThread);
	TestFalse(TEXT("The other thread doesn't register the node for package saves"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(SubgraphNode));

	TestFalse(TEXT("A loading node waits for PostLoad"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(LoadingNode));
	LoadingNode->ConditionalPostLoad();
	TestTrue(TEXT("PostLoad binds immediately"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(LoadingNode));

	FTSTicker::GetCoreTicker().Tick(0.0f);
	TestTrue(TEXT("The node is registered for package saves on the game thread's next tick"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(SubgraphNode));

	return true;
}

/**
 * 1) Point a subgraph node at a graph asset that doesn't exist, then save a graph asset that the node doesn't use
 * 2) Verify the save doesn't try to load the subgraph node's graph asset
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphSubgraphSaveDoesNotLoadTest, "VirtualProduction.MovieGraph.Subgraph.SaveDoesNotLoadSubgraphAsset", SubgraphTestFlags);
bool FMovieGraphSubgraphSaveDoesNotLoadTest::RunTest(const FString& Parameters)
{
	// Saving to the test's own mount point logs warnings. Errors are not suppressed, so that an error fails the test.
	SetupTest(this, /* bSuppressLogWarnings= */ true, /* bSuppressLogErrors= */ false);

	const FSavableGraph UnrelatedGraph(TEXT("UnrelatedGraph"));
	UMovieGraphConfig* ParentGraph = CreateNewMovieGraphConfig("SubgraphSaveDoesNotLoadTest_Parent");
	UMovieGraphSubgraphNode* SubgraphNode = ParentGraph ? ParentGraph->ConstructRuntimeNode<UMovieGraphSubgraphNode>() : nullptr;
	if (!UnrelatedGraph.GetGraph() || !SubgraphNode)
	{
		AddError(TEXT("Unable to create the graphs and the subgraph node."));
		return false;
	}

	// The asset doesn't exist, so nothing is loaded, but each attempt to load it is counted. Its name is new each run, so that the count
	// doesn't depend on attempts that were made before.
	const FString MissingAssetName = FString::Printf(TEXT("SubgraphNodeTestMissing_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const FString MissingAssetPath = FString::Printf(TEXT("%s%s.%s"), *UnrelatedGraph.GetMountRoot(), *MissingAssetName, *MissingAssetName);
	int32 NumLoadAttempts = 0;
	const FDelegateHandle LoadHandle = FCoreDelegates::OnSyncLoadPackage.AddLambda([&NumLoadAttempts, &MissingAssetName] AUTORTFM_ENABLE (const FString& InPackageName)
	{
		if (InPackageName.Contains(MissingAssetName))
		{
			++NumLoadAttempts;
		}
	});
	ON_SCOPE_EXIT
	{
		FCoreDelegates::OnSyncLoadPackage.Remove(LoadHandle);
	};

	// Setting the asset updates the node's pins, which does try to load the asset
	SubgraphNode->SetSubGraphAsset(TSoftObjectPtr<UMovieGraphConfig>(FSoftObjectPath(MissingAssetPath)));
	const int32 NumLoadAttemptsBeforeSave = NumLoadAttempts;
	TestTrue(TEXT("Attempts to load the subgraph node's graph asset are counted"), NumLoadAttemptsBeforeSave > 0);

	if (!TestTrue(TEXT("The unrelated graph asset is saved"), UnrelatedGraph.Save()))
	{
		return false;
	}
	TestEqual(TEXT("Saving another asset doesn't try to load the subgraph node's graph asset"), NumLoadAttempts, NumLoadAttemptsBeforeSave);

	return true;
}

/**
 * 1) Point a subgraph node at a graph asset, add an input to that graph, then save the graph asset
 * 2) Verify the subgraph node gets a pin for the new input when the graph asset is saved, and not before
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphSubgraphSaveRefreshesPinsTest, "VirtualProduction.MovieGraph.Subgraph.SavingSubgraphAssetRefreshesPins", SubgraphTestFlags);
bool FMovieGraphSubgraphSaveRefreshesPinsTest::RunTest(const FString& Parameters)
{
	// Saving to the test's own mount point logs warnings. Errors are not suppressed, so that an error fails the test.
	SetupTest(this, /* bSuppressLogWarnings= */ true, /* bSuppressLogErrors= */ false);

	const FSavableGraph Subgraph(TEXT("SubgraphAsset"));
	UMovieGraphConfig* ParentGraph = CreateNewMovieGraphConfig("SubgraphSaveRefreshesPinsTest_Parent");
	UMovieGraphSubgraphNode* SubgraphNode = ParentGraph ? ParentGraph->ConstructRuntimeNode<UMovieGraphSubgraphNode>() : nullptr;
	if (!Subgraph.GetGraph() || !SubgraphNode)
	{
		AddError(TEXT("Unable to create the graphs and the subgraph node."));
		return false;
	}

	SubgraphNode->SetSubGraphAsset(TSoftObjectPtr<UMovieGraphConfig>(Subgraph.GetGraph()));

	const UMovieGraphInput* NewInput = Subgraph.GetGraph()->AddInput(FText::FromString(TEXT("NewInput")));
	if (!TestNotNull(TEXT("An input is added to the subgraph"), NewInput))
	{
		return false;
	}

	const FName NewInputPinName(NewInput->GetMemberName());
	TestNull(TEXT("The subgraph node has no pin for the new input before the save"), SubgraphNode->GetInputPin(NewInputPinName));

	if (!TestTrue(TEXT("The subgraph asset is saved"), Subgraph.Save()))
	{
		return false;
	}
	TestNotNull(TEXT("The subgraph node has a pin for the new input after the save"), SubgraphNode->GetInputPin(NewInputPinName));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphLoadedNodeTest, "VirtualProduction.MovieGraph.Subgraph.LoadedNodeInitialization", SubgraphTestFlags);
bool FMovieGraphLoadedNodeTest::RunTest(const FString& Parameters)
{
	SetupTest(this, /* bSuppressLogWarnings= */ true, /* bSuppressLogErrors= */ false);

	const FSavableGraph Source(TEXT("NodeInitialization"));
	UMovieGraphSubgraphNode* Subgraph = Source.GetGraph()->ConstructRuntimeNode<UMovieGraphSubgraphNode>();
	UMovieGraphSelectNode* Select = Source.GetGraph()->ConstructRuntimeNode<UMovieGraphSelectNode>();
	TestTrue(TEXT("A fresh node binds immediately"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(Subgraph));
	Select->SetDataType(EMovieGraphValueType::Int32);
	Select->SetOptions({ TEXT("17"), TEXT("42") });
	Select->SetSelectedOption(TEXT("42"));

	// Simulate a graph saved before the old deferred type initialization ran.
	UMovieGraphVariable* ShotName = Source.GetGraph()->GetVariableByName(TEXT("shot_name"));
	if (!TestNotNull(TEXT("The source graph has a shot name"), ShotName))
	{
		return false;
	}
	ShotName->SetValueType(EMovieGraphValueType::Double);
	UMovieGraphVariableNode* ShotNode = Source.GetGraph()->ConstructRuntimeNode<UMovieGraphVariableNode>();
	ShotNode->SetVariable(ShotName);
	const FName ShotPinName(ShotName->GetMemberName());
	const UMovieGraphPin* SourcePin = ShotNode->GetOutputPin(ShotPinName);
	if (!TestNotNull(TEXT("The source variable has a pin"), SourcePin))
	{
		return false;
	}
	TestEqual(TEXT("The saved pin has the old type"), SourcePin->Properties.Type, EMovieGraphValueType::Double);

	if (!TestTrue(TEXT("The graph is saved"), Source.Save()))
	{
		return false;
	}

	// Load a distinct package so the loader must construct the nodes.
	const FString PackageName = Source.GetGraph()->GetPackage()->GetName();
	const FString CopyName = PackageName + TEXT("_Copy");
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	const FString CopyFilename = FPackageName::LongPackageNameToFilename(CopyName, FPackageName::GetAssetPackageExtension());
	if (!TestTrue(TEXT("The package is copied"), IFileManager::Get().Copy(*CopyFilename, *Filename) == COPY_OK))
	{
		return false;
	}

	FlushAsyncLoading(LoadPackageAsync(CopyName));
	UPackage* Copy = FindPackage(nullptr, *CopyName);
	ON_SCOPE_EXIT
	{
		if (Copy)
		{
			ResetLoaders(Copy);
			ForEachObjectWithPackage(Copy, [](UObject* Object)
			{
				Object->ClearFlags(RF_Standalone);
				return true;
			});
		}
		IFileManager::Get().Delete(*CopyFilename);
	};

	UMovieGraphConfig* Loaded = Copy ? FindObject<UMovieGraphConfig>(Copy, TEXT("NodeInitialization")) : nullptr;
	if (!TestNotNull(TEXT("The graph is loaded"), Loaded))
	{
		return false;
	}

	UMovieGraphSubgraphNode* LoadedSubgraph = FindObject<UMovieGraphSubgraphNode>(Loaded, *Subgraph->GetName());
	UMovieGraphSelectNode* LoadedSelect = FindObject<UMovieGraphSelectNode>(Loaded, *Select->GetName());
	if (!TestNotNull(TEXT("The subgraph node is loaded"), LoadedSubgraph) || !TestNotNull(TEXT("The select node is loaded"), LoadedSelect))
	{
		return false;
	}

	const UMovieGraphVariable* LoadedShotName = Loaded->GetVariableByName(TEXT("shot_name"));
	if (TestNotNull(TEXT("The shot name is loaded"), LoadedShotName))
	{
		TestEqual(TEXT("The fixed global type is restored"), LoadedShotName->GetValueType(), EMovieGraphValueType::String);
	}
	const UMovieGraphVariableNode* LoadedShotNode = FindObject<UMovieGraphVariableNode>(Loaded, *ShotNode->GetName());
	const UMovieGraphPin* LoadedPin = LoadedShotNode ? LoadedShotNode->GetOutputPin(ShotPinName) : nullptr;
	if (TestNotNull(TEXT("The variable pin is loaded"), LoadedPin))
	{
		TestEqual(TEXT("The saved pin matches the repaired global type"), LoadedPin->Properties.Type, EMovieGraphValueType::String);
	}
	TestTrue(TEXT("The loaded input node is bound"), Loaded->OnGraphInputAddedDelegate.IsBoundToObject(Loaded->GetInputNode()));
	TestTrue(TEXT("The loaded output node is bound"), Loaded->OnGraphOutputAddedDelegate.IsBoundToObject(Loaded->GetOutputNode()));
	TestTrue(TEXT("The loaded node binds before the next tick"), UPackage::PackageSavedWithContextEvent.IsBoundToObject(LoadedSubgraph));
	TestEqual(TEXT("The serialized selection survives loading"), LoadedSelect->GetSelectedOption(), FString(TEXT("42")));
	return true;
}

/**
 * 1) Point a subgraph node at a graph asset, add an input to that graph, then save the graph asset while the node is flagged as still loading
 * 2) Verify that save doesn't refresh the node, and a save after the flag is cleared does
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphSubgraphSaveSkipsLoadingNodeTest, "VirtualProduction.MovieGraph.Subgraph.SaveSkipsNodeThatIsStillLoading", SubgraphTestFlags);
bool FMovieGraphSubgraphSaveSkipsLoadingNodeTest::RunTest(const FString& Parameters)
{
	// Saving to the test's own mount point logs warnings. Errors are not suppressed, so that an error fails the test.
	SetupTest(this, /* bSuppressLogWarnings= */ true, /* bSuppressLogErrors= */ false);

	const FSavableGraph Subgraph(TEXT("SubgraphAsset"));
	UMovieGraphConfig* ParentGraph = CreateNewMovieGraphConfig("SubgraphSaveSkipsLoadingNodeTest_Parent");
	UMovieGraphSubgraphNode* SubgraphNode = ParentGraph ? ParentGraph->ConstructRuntimeNode<UMovieGraphSubgraphNode>() : nullptr;
	if (!Subgraph.GetGraph() || !SubgraphNode)
	{
		AddError(TEXT("Unable to create the graphs and the subgraph node."));
		return false;
	}

	SubgraphNode->SetSubGraphAsset(TSoftObjectPtr<UMovieGraphConfig>(Subgraph.GetGraph()));

	const UMovieGraphInput* NewInput = Subgraph.GetGraph()->AddInput(FText::FromString(TEXT("NewInput")));
	if (!TestNotNull(TEXT("An input is added to the subgraph"), NewInput))
	{
		return false;
	}

	const FName NewInputPinName(NewInput->GetMemberName());

	// The loader keeps this flag on a node until the node has finished loading
	SubgraphNode->SetFlags(RF_NeedPostLoad);
	const bool bSavedWhileLoading = Subgraph.Save();
	SubgraphNode->ClearFlags(RF_NeedPostLoad);

	if (!TestTrue(TEXT("The subgraph asset is saved while the node is still loading"), bSavedWhileLoading))
	{
		return false;
	}
	TestNull(TEXT("A save doesn't refresh a node that is still loading"), SubgraphNode->GetInputPin(NewInputPinName));

	if (!TestTrue(TEXT("The subgraph asset is saved again"), Subgraph.Save()))
	{
		return false;
	}
	TestNotNull(TEXT("A save refreshes the node once it has finished loading"), SubgraphNode->GetInputPin(NewInputPinName));

	return true;
}
}

#endif // WITH_DEV_AUTOMATION_TESTS
