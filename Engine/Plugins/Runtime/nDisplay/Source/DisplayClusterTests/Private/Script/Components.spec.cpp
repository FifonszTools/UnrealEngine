// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AssetRegistry/AssetRegistryModule.h"
#include "Blueprints/DisplayClusterBlueprint.h"
#include "Components/DisplayClusterLabelComponent.h"
#include "Components/DisplayClusterScreenComponent.h"
#include "Components/DisplayClusterStageGeometryComponent.h"
#include "Components/DisplayClusterSyncTickComponent.h"
#include "Components/SceneComponent.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_ICVFX.h"
#include "DisplayClusterConfigurationTypes_Viewport.h"
#include "DisplayClusterConfiguratorEditorSubsystem.h"
#include "DisplayClusterConfiguratorScriptTypes.h"
#include "DisplayClusterRootActor.h"
#include "DisplayClusterScriptTestUtils.h"
#include "DisplayClusterTestUtils.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::DisplayCluster::Script::ComponentsTests
{
	/** The screen the Content Browser's factory adds to every new asset */
	const TCHAR* const DefaultScreenName = TEXT("nDisplayScreen");

	FString Join(const TArray<FString>& Names)
	{
		return FString::Join(Names, TEXT(","));
	}

	UDisplayClusterConfigurationViewport* FindViewport(const UDisplayClusterConfigurationData* Config, const TCHAR* NodeId, const TCHAR* ViewportId)
	{
		const UDisplayClusterConfigurationClusterNode* Node = (Config && Config->Cluster) ? Config->Cluster->Nodes.FindRef(NodeId).Get() : nullptr;
		return Node ? Node->Viewports.FindRef(ViewportId).Get() : nullptr;
	}

	UDisplayClusterConfigurationClusterNode* FindNode(const UDisplayClusterConfigurationData* Config, const TCHAR* NodeId)
	{
		return (Config && Config->Cluster) ? Config->Cluster->Nodes.FindRef(NodeId).Get() : nullptr;
	}

	/** The mesh_component of a viewport's policy, or "<none>". */
	FString GetMeshComponent(const UDisplayClusterConfigurationViewport* Viewport)
	{
		const FString* Value = Viewport ? Viewport->ProjectionPolicy.Parameters.Find(TEXT("mesh_component")) : nullptr;
		return Value ? *Value : FString(TEXT("<none>"));
	}

	/** The component names of the cluster-wide hide list, or "<no config>". */
	FString GetHideList(const UDisplayClusterConfigurationData* Config)
	{
		return Config ? Join(Config->StageSettings.HideList.RootActorComponentNames) : FString(TEXT("<no config>"));
	}

	/** Cleans up an asset the Asset Registry lists, so the Content Browser doesn't keep showing it */
	void CleanUpRegisteredAsset(UObject* Asset)
	{
		FAssetRegistryModule::AssetDeleted(Asset);
		Asset->ClearFlags(RF_Public | RF_Standalone);
		DisplayClusterTestUtils::CleanUpAssetAndPackage(Asset);
	}
}

BEGIN_DEFINE_SPEC(FComponentsScriptSpec, "DisplayCluster.Script.Components", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

	UDisplayClusterConfiguratorEditorSubsystem* Subsystem = nullptr;
	UDisplayClusterBlueprint* Blueprint = nullptr;
	UDisplayClusterBlueprint* ChildBlueprint = nullptr;
	UBlueprint* ComponentBlueprint = nullptr;
	UWorld* World = nullptr;
	ADisplayClusterRootActor* Stage = nullptr;

	/** True when CreateConfigAsset created Blueprint, so the Asset Registry lists it */
	bool bBlueprintInAssetRegistry = false;

	/** Creates the asset (nodes Node_0.., viewports VP_0..). Returns false (with an error) on failure. */
	bool CreateAsset(int32 NumNodes, int32 ViewportsPerNode);

	/** Compiles the asset and creates ChildBlueprint, a child asset of it. Returns false (with an error) on failure. */
	bool CreateChildAsset();

	/** Creates and compiles ComponentBlueprint, a Blueprint scene component class. Returns false (with an error) on failure. */
	bool CreateComponentBlueprint();

	/** Places a stage of the asset in a new world and clears the undo history. Call after the asset is set up. */
	bool PlaceStage();

	/** Adds a screen through AddComponent (setup). Returns false (with an error) if it wasn't added. */
	bool AddTestScreen(const TCHAR* ScreenName, const TCHAR* ParentComponentName = TEXT(""));

	UDisplayClusterConfigurationData* GetAssetConfig() const;
	UDisplayClusterConfigurationData* GetStageConfig() const;
	USCS_Node* FindComponentNode(const TCHAR* Name) const;
	UActorComponent* FindStageComponent(const TCHAR* Name) const;

	/** The name of the root actor class's native root component. */
	FString GetNativeRootName() const;

	/** The asset's SCS component names, sorted, to check that a failed call changed nothing. */
	FString DescribeComponents() const;

	/** Calls Function through ProcessEvent and checks it raises an error containing ExpectedText, records no transaction and leaves the components unchanged. */
	void ExpectRaise(FName Function, TFunction<void(DisplayClusterScriptTestUtils::FScriptCallParams&)> SetParams, const FString& ExpectedText);

END_DEFINE_SPEC(FComponentsScriptSpec)

bool FComponentsScriptSpec::CreateAsset(int32 NumNodes, int32 ViewportsPerNode)
{
	Subsystem = GEditor ? GEditor->GetEditorSubsystem<UDisplayClusterConfiguratorEditorSubsystem>() : nullptr;
	Blueprint = DisplayClusterScriptTestUtils::CreateTestConfigAsset(NumNodes, ViewportsPerNode);
	if (Subsystem == nullptr || GetAssetConfig() == nullptr || Blueprint->SimpleConstructionScript == nullptr)
	{
		AddError(TEXT("Couldn't create the test asset or get the Configurator subsystem"));
		return false;
	}

	return true;
}

bool FComponentsScriptSpec::CreateChildAsset()
{
	FKismetEditorUtilities::CompileBlueprint(Blueprint);
	const FString ChildPackageName = FString::Printf(TEXT("/Temp/ComponentsScriptSpec/ChildConfig_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	UPackage* ChildPackage = CreatePackage(*ChildPackageName);
	ChildBlueprint = Cast<UDisplayClusterBlueprint>(FKismetEditorUtilities::CreateBlueprint(Blueprint->GeneratedClass, ChildPackage,
		FPackageName::GetShortFName(ChildPackageName), BPTYPE_Normal));
	if (ChildBlueprint == nullptr)
	{
		AddError(TEXT("Couldn't create a child nDisplay Blueprint of the test asset"));
		return false;
	}

	// CleanUpAssetAndPackage expects both rooted, as CreateTestConfigAsset leaves them
	ChildBlueprint->AddToRoot();
	ChildPackage->AddToRoot();
	FAssetRegistryModule::AssetCreated(ChildBlueprint);
	return true;
}

bool FComponentsScriptSpec::CreateComponentBlueprint()
{
	const FString PackageName = FString::Printf(TEXT("/Temp/ComponentsScriptSpec/BP_Component_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
	UPackage* Package = CreatePackage(*PackageName);
	ComponentBlueprint = FKismetEditorUtilities::CreateBlueprint(USceneComponent::StaticClass(), Package, FPackageName::GetShortFName(PackageName), BPTYPE_Normal);
	if (ComponentBlueprint == nullptr)
	{
		AddError(TEXT("Couldn't create a Blueprint scene component class"));
		return false;
	}

	// CleanUpAssetAndPackage expects both rooted
	ComponentBlueprint->AddToRoot();
	Package->AddToRoot();
	FAssetRegistryModule::AssetCreated(ComponentBlueprint);

	// The compile gives the class its BlueprintSpawnableComponent metadata
	FKismetEditorUtilities::CompileBlueprint(ComponentBlueprint);
	if (ComponentBlueprint->GeneratedClass == nullptr || ComponentBlueprint->SkeletonGeneratedClass == nullptr)
	{
		AddError(TEXT("The Blueprint scene component class didn't compile"));
		return false;
	}

	return true;
}

bool FComponentsScriptSpec::PlaceStage()
{
	World = DisplayClusterTestUtils::CreateWorld();
	Stage = DisplayClusterScriptTestUtils::PlaceTestStage(World, Blueprint);
	if (Stage == nullptr || GetStageConfig() == nullptr)
	{
		AddError(TEXT("Couldn't place a stage of the test asset"));
		return false;
	}

	// The setup isn't part of any test's undo history
	DisplayClusterScriptTestUtils::ResetTransactions();
	return true;
}

bool FComponentsScriptSpec::AddTestScreen(const TCHAR* ScreenName, const TCHAR* ParentComponentName)
{
	const UActorComponent* Template = Subsystem->AddComponent(Blueprint, UDisplayClusterScreenComponent::StaticClass(), ScreenName, ParentComponentName);
	if (Template == nullptr || FindComponentNode(ScreenName) == nullptr)
	{
		AddError(FString::Printf(TEXT("Couldn't add the screen %s"), ScreenName));
		return false;
	}

	return true;
}

UDisplayClusterConfigurationData* FComponentsScriptSpec::GetAssetConfig() const
{
	return Blueprint ? Blueprint->GetOrLoadConfig() : nullptr;
}

UDisplayClusterConfigurationData* FComponentsScriptSpec::GetStageConfig() const
{
	return Stage ? Stage->GetConfigData() : nullptr;
}

USCS_Node* FComponentsScriptSpec::FindComponentNode(const TCHAR* Name) const
{
	return (Blueprint && Blueprint->SimpleConstructionScript) ? Blueprint->SimpleConstructionScript->FindSCSNode(Name) : nullptr;
}

UActorComponent* FComponentsScriptSpec::FindStageComponent(const TCHAR* Name) const
{
	if (Stage == nullptr)
	{
		return nullptr;
	}

	TInlineComponentArray<UActorComponent*> Components(Stage);
	for (UActorComponent* Component : Components)
	{
		if (Component != nullptr && Component->GetFName() == Name)
		{
			return Component;
		}
	}

	return nullptr;
}

FString FComponentsScriptSpec::GetNativeRootName() const
{
	const AActor* DefaultActor = (Blueprint && Blueprint->GeneratedClass) ? Cast<AActor>(Blueprint->GeneratedClass->GetDefaultObject()) : nullptr;
	const USceneComponent* RootComponent = DefaultActor ? DefaultActor->GetRootComponent() : nullptr;
	return RootComponent ? RootComponent->GetName() : FString();
}

FString FComponentsScriptSpec::DescribeComponents() const
{
	TArray<FString> Names;
	if (Blueprint && Blueprint->SimpleConstructionScript)
	{
		for (const USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
		{
			if (Node != nullptr)
			{
				Names.Add(Node->GetVariableName().ToString());
			}
		}
	}

	Names.Sort();
	return UE::DisplayCluster::Script::ComponentsTests::Join(Names);
}

void FComponentsScriptSpec::ExpectRaise(FName Function, TFunction<void(DisplayClusterScriptTestUtils::FScriptCallParams&)> SetParams, const FString& ExpectedText)
{
	DisplayClusterScriptTestUtils::FScriptCallParams Params(Subsystem, Function);
	if (Params.GetFunction() == nullptr)
	{
		AddError(FString::Printf(TEXT("%s is not a UFunction of the Configurator subsystem"), *Function.ToString()));
		return;
	}

	if (SetParams)
	{
		SetParams(Params);
	}

	const FString ComponentsBefore = DescribeComponents();
	const int32 NumTransactionsBefore = DisplayClusterScriptTestUtils::GetNumUndoableTransactions();

	FString Error;
	const bool bRaised = DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error);

	TestTrue(FString::Printf(TEXT("%s raised"), *Function.ToString()), bRaised);
	TestTrue(FString::Printf(TEXT("%s's error '%s' contains '%s'"), *Function.ToString(), *Error, *ExpectedText), Error.Contains(ExpectedText));
	TestEqual(FString::Printf(TEXT("%s recorded no transaction"), *Function.ToString()), DisplayClusterScriptTestUtils::GetNumUndoableTransactions(), NumTransactionsBefore);
	TestEqual(FString::Printf(TEXT("%s left the components unchanged"), *Function.ToString()), DescribeComponents(), ComponentsBefore);
}

void FComponentsScriptSpec::Define()
{
	using namespace UE::DisplayCluster::Script::ComponentsTests;
	using DisplayClusterScriptTestUtils::FScriptCallParams;

	AfterEach([this]()
	{
		DisplayClusterScriptTestUtils::ResetTransactions();

		if (ChildBlueprint)
		{
			CleanUpRegisteredAsset(ChildBlueprint);
			ChildBlueprint = nullptr;
		}

		if (Blueprint)
		{
			if (bBlueprintInAssetRegistry)
			{
				CleanUpRegisteredAsset(Blueprint);
			}
			else
			{
				DisplayClusterTestUtils::CleanUpAssetAndPackage(Blueprint);
			}
			Blueprint = nullptr;
		}
		bBlueprintInAssetRegistry = false;

		if (World)
		{
			DisplayClusterTestUtils::CleanUpWorld(World);
			World = nullptr;
		}

		// Last: the asset and the stage may use its class
		if (ComponentBlueprint)
		{
			CleanUpRegisteredAsset(ComponentBlueprint);
			ComponentBlueprint = nullptr;
		}

		Stage = nullptr;
		Subsystem = nullptr;
	});

	Describe("AddComponent", [this]()
	{
		It("adds a scene component to the asset and the stage, as one undoable change", [this]()
		{
			if (!CreateAsset(1, 1) || !PlaceStage())
			{
				return;
			}

			UActorComponent* Template = nullptr;
			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, &Template]()
				{
					Template = Subsystem->AddComponent(Blueprint, UDisplayClusterScreenComponent::StaticClass(), TEXT("Screen_L"));
				},
				[this]()
				{
					TestNull(TEXT("Undo removed the screen from the asset"), FindComponentNode(TEXT("Screen_L")));
					TestNull(TEXT("Undo removed the screen from the stage"), FindStageComponent(TEXT("Screen_L")));
				},
				[this, &Template]()
				{
					USCS_Node* Node = FindComponentNode(TEXT("Screen_L"));
					if (Node == nullptr)
					{
						AddError(TEXT("The asset has no component Screen_L"));
						return;
					}

					TestTrue(TEXT("It returned the node's template"), Template != nullptr && Template == Node->ComponentTemplate);
					TestNotNull(TEXT("The template is a screen"), Cast<UDisplayClusterScreenComponent>(Node->ComponentTemplate));
					TestNull(TEXT("It has no parent node: it is attached to the root"), Blueprint->SimpleConstructionScript->FindParentNode(Node));
					TestTrue(TEXT("Its parent is the native root"), Node->bIsParentComponentNative && Node->ParentComponentOrVariableName.ToString() == GetNativeRootName());
					TestNotNull(TEXT("The stage has the screen"), Cast<UDisplayClusterScreenComponent>(FindStageComponent(TEXT("Screen_L"))));
					TestTrue(TEXT("The transaction records the stage"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(Stage));
				});
		});

		It("adds a component without a transform at the top level, as one undoable change", [this]()
		{
			if (!CreateAsset(1, 1) || !PlaceStage())
			{
				return;
			}

			UActorComponent* Template = nullptr;
			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, &Template]()
				{
					Template = Subsystem->AddComponent(Blueprint, UDisplayClusterSyncTickComponent::StaticClass(), TEXT("SyncTick_A"));
				},
				[this]()
				{
					TestNull(TEXT("Undo removed the component from the asset"), FindComponentNode(TEXT("SyncTick_A")));
					TestNull(TEXT("Undo removed the component from the stage"), FindStageComponent(TEXT("SyncTick_A")));
				},
				[this, &Template]()
				{
					USCS_Node* Node = FindComponentNode(TEXT("SyncTick_A"));
					if (Node == nullptr)
					{
						AddError(TEXT("The asset has no component SyncTick_A"));
						return;
					}

					TestTrue(TEXT("It returned the node's template"), Template != nullptr && Template == Node->ComponentTemplate);
					TestTrue(TEXT("It is a top-level node"), Blueprint->SimpleConstructionScript->GetRootNodes().Contains(Node));
					TestNotNull(TEXT("The stage has it"), Cast<UDisplayClusterSyncTickComponent>(FindStageComponent(TEXT("SyncTick_A"))));
					TestTrue(TEXT("The transaction records the stage"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(Stage));
				});
		});

		It("attaches a scene component to a native component by name", [this]()
		{
			if (!CreateAsset(0, 0))
			{
				return;
			}

			const FString NativeRootName = GetNativeRootName();
			Subsystem->AddComponent(Blueprint, UDisplayClusterScreenComponent::StaticClass(), TEXT("Screen_L"), NativeRootName);

			const USCS_Node* Node = FindComponentNode(TEXT("Screen_L"));
			TestTrue(TEXT("Its parent is the native root"), Node != nullptr && Node->bIsParentComponentNative && Node->ParentComponentOrVariableName.ToString() == NativeRootName);
		});

		It("attaches a scene component to a component inherited from a parent asset", [this]()
		{
			if (!CreateAsset(0, 0) || !AddTestScreen(TEXT("Screen_L")) || !CreateChildAsset())
			{
				return;
			}

			Subsystem->AddComponent(ChildBlueprint, UDisplayClusterScreenComponent::StaticClass(), TEXT("Screen_Child"), TEXT("Screen_L"));

			const USCS_Node* Node = ChildBlueprint->SimpleConstructionScript ? ChildBlueprint->SimpleConstructionScript->FindSCSNode(TEXT("Screen_Child")) : nullptr;
			if (Node == nullptr)
			{
				AddError(TEXT("The child asset has no component Screen_Child"));
				return;
			}

			TestNull(TEXT("The parent asset doesn't get it"), FindComponentNode(TEXT("Screen_Child")));
			TestFalse(TEXT("Its parent isn't native"), Node->bIsParentComponentNative);
			TestEqual(TEXT("Its parent is Screen_L"), Node->ParentComponentOrVariableName, FName(TEXT("Screen_L")));
			TestEqual(TEXT("Its parent's owner is the parent asset's class"), Node->ParentComponentOwnerClassName, Blueprint->GeneratedClass->GetFName());
		});

		It("adds a component of a Blueprint class", [this]()
		{
			if (!CreateAsset(0, 0) || !CreateComponentBlueprint())
			{
				return;
			}

			const UActorComponent* Template = Subsystem->AddComponent(Blueprint, ComponentBlueprint->GeneratedClass.Get(), TEXT("Custom_A"));

			const USCS_Node* Node = FindComponentNode(TEXT("Custom_A"));
			TestTrue(TEXT("It returned the node's template"), Node != nullptr && Template != nullptr && Template == Node->ComponentTemplate);
			TestTrue(TEXT("The template is of the Blueprint class"), Template != nullptr && Template->IsA(ComponentBlueprint->GeneratedClass));
			TestTrue(TEXT("Its parent is the native root"), Node != nullptr && Node->bIsParentComponentNative);
		});

		It("attaches a scene component to a named component", [this]()
		{
			if (!CreateAsset(0, 0))
			{
				return;
			}

			Subsystem->AddComponent(Blueprint, UDisplayClusterScreenComponent::StaticClass(), TEXT("Screen_Child"), DefaultScreenName);

			USCS_Node* ParentNode = FindComponentNode(DefaultScreenName);
			USCS_Node* Node = FindComponentNode(TEXT("Screen_Child"));
			TestTrue(TEXT("The screen is a child of nDisplayScreen"), ParentNode != nullptr && Node != nullptr && ParentNode->GetChildNodes().Contains(Node));
		});

		It("raises for a class Blueprints can't add, an invalid or used name, or a bad parent", [this]()
		{
			if (!CreateAsset(0, 0) || !CreateComponentBlueprint())
			{
				return;
			}

			// A component without a transform, to name as a parent
			if (Subsystem->AddComponent(Blueprint, UDisplayClusterSyncTickComponent::StaticClass(), TEXT("SyncTick_A")) == nullptr)
			{
				AddError(TEXT("Couldn't add the component SyncTick_A"));
				return;
			}

			auto ExpectAddRaise = [this](UClass* ComponentClass, const FString& ComponentName, const FString& ParentName, const FString& ExpectedText)
			{
				ExpectRaise(TEXT("AddComponent"), [this, ComponentClass, ComponentName, ParentName](FScriptCallParams& Params)
				{
					Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), Blueprint);
					Params.Set<UClass*>(TEXT("ComponentClass"), ComponentClass);
					Params.Set<FString>(TEXT("ComponentName"), ComponentName);
					Params.Set<FString>(TEXT("ParentComponentName"), ParentName);
				}, ExpectedText);
			};

			UClass* ScreenClass = UDisplayClusterScreenComponent::StaticClass();
			ExpectAddRaise(nullptr, TEXT("Comp_New"), TEXT(""), TEXT("ComponentClass is null"));
			ExpectAddRaise(UActorComponent::StaticClass(), TEXT("Comp_New"), TEXT(""), TEXT("is abstract"));
			ExpectAddRaise(UDisplayClusterStageGeometryComponent::StaticClass(), TEXT("Comp_New"), TEXT(""), TEXT("isn't a BlueprintSpawnableComponent"));
			ExpectAddRaise(UDisplayClusterLabelComponent::StaticClass(), TEXT("Comp_New"), TEXT(""), TEXT("is transient"));
			ExpectAddRaise(ComponentBlueprint->SkeletonGeneratedClass, TEXT("Comp_New"), TEXT(""), TEXT("skeleton class"));
			ExpectAddRaise(ScreenClass, TEXT(""), TEXT(""), TEXT("the component name is empty"));
			ExpectAddRaise(ScreenClass, TEXT("Bad Name"), TEXT(""), TEXT("is not a valid component name"));
			ExpectAddRaise(ScreenClass, DefaultScreenName, TEXT(""), TEXT("Name is already in use"));
			ExpectAddRaise(ScreenClass, GetNativeRootName(), TEXT(""), TEXT("Name is already in use"));
			ExpectAddRaise(ScreenClass, TEXT("Screen_New"), TEXT("Nope"), TEXT("has no component 'Nope'"));
			ExpectAddRaise(ScreenClass, TEXT("Screen_New"), TEXT("SyncTick_A"), TEXT("can't be a parent"));
			ExpectAddRaise(UDisplayClusterSyncTickComponent::StaticClass(), TEXT("SyncTick_B"), DefaultScreenName, TEXT("has no transform"));
		});
	});

	Describe("RenameComponent", [this]()
	{
		It("renames the component and the asset's and stage's references to it, as one undoable change", [this]()
		{
			if (!CreateAsset(1, 1) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			// Asset references: a policy parameter, an output remapping mesh and the cluster-wide hide list
			UDisplayClusterConfigurationData* AssetConfig = GetAssetConfig();
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(AssetConfig, TEXT("Node_0"), TEXT("VP_0"));
			UDisplayClusterConfigurationClusterNode* AssetNode = FindNode(AssetConfig, TEXT("Node_0"));
			if (AssetViewport == nullptr || AssetNode == nullptr)
			{
				AddError(TEXT("The asset has no Node_0 or VP_0"));
				return;
			}

			AssetViewport->ProjectionPolicy.Parameters.Add(TEXT("mesh_component"), TEXT("Screen_L"));
			AssetNode->OutputRemap.MeshComponentName = TEXT("Screen_L");
			AssetConfig->StageSettings.HideList.RootActorComponentNames.Add(TEXT("Screen_L"));

			if (!PlaceStage())
			{
				return;
			}

			// A stage-only reference
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (StageViewport == nullptr)
			{
				AddError(TEXT("The stage has no VP_0"));
				return;
			}
			StageViewport->DisplayDeviceName = TEXT("Screen_L");

			TArray<FString> ChangedPaths;
			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, &ChangedPaths]()
				{
					ChangedPaths = Subsystem->RenameComponent(Blueprint, TEXT("Screen_L"), TEXT("Screen_R"));
				},
				[this, AssetViewport, AssetNode]()
				{
					TestNotNull(TEXT("Undo restored the old name"), FindComponentNode(TEXT("Screen_L")));
					TestNull(TEXT("Undo removed the new name"), FindComponentNode(TEXT("Screen_R")));
					TestEqual(TEXT("Undo restored the policy parameter"), GetMeshComponent(AssetViewport), FString(TEXT("Screen_L")));
					TestEqual(TEXT("Undo restored the output remapping mesh"), AssetNode->OutputRemap.MeshComponentName, FString(TEXT("Screen_L")));
					TestEqual(TEXT("Undo restored the hide list"), GetHideList(GetAssetConfig()), FString(TEXT("Screen_L")));
					TestEqual(TEXT("Undo restored the stage's policy parameter"), GetMeshComponent(FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"))), FString(TEXT("Screen_L")));
					TestNotNull(TEXT("Undo restored the stage's component"), FindStageComponent(TEXT("Screen_L")));
				},
				[this, AssetViewport, AssetNode, StageViewport, &ChangedPaths]()
				{
					TestNull(TEXT("The old name is gone"), FindComponentNode(TEXT("Screen_L")));
					TestNotNull(TEXT("The component has the new name"), FindComponentNode(TEXT("Screen_R")));
					TestEqual(TEXT("The policy parameter"), GetMeshComponent(AssetViewport), FString(TEXT("Screen_R")));
					TestEqual(TEXT("The output remapping mesh"), AssetNode->OutputRemap.MeshComponentName, FString(TEXT("Screen_R")));
					TestEqual(TEXT("The hide list"), GetHideList(GetAssetConfig()), FString(TEXT("Screen_R")));
					TestEqual(TEXT("The changed paths"), Join(ChangedPaths),
						FString(TEXT("Cluster.Nodes.Node_0.OutputRemap.MeshComponentName,Cluster.Nodes.Node_0.Viewports.VP_0.ProjectionPolicy.Parameters.mesh_component")));

					TestEqual(TEXT("The stage's policy parameter"), GetMeshComponent(FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"))), FString(TEXT("Screen_R")));
					TestEqual(TEXT("The stage's hide list"), GetHideList(GetStageConfig()), FString(TEXT("Screen_R")));
					TestEqual(TEXT("The stage's own display device reference"), StageViewport->DisplayDeviceName, FString(TEXT("Screen_R")));
					TestNotNull(TEXT("The stage's component has the new name"), FindStageComponent(TEXT("Screen_R")));
				});
		});

		It("does nothing for the current name", [this]()
		{
			if (!CreateAsset(0, 0) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			const int32 NumTransactions = DisplayClusterScriptTestUtils::GetNumUndoableTransactions();
			TestTrue(TEXT("Nothing changed"), Subsystem->RenameComponent(Blueprint, TEXT("Screen_L"), TEXT("Screen_L")).IsEmpty());
			TestEqual(TEXT("No transaction"), DisplayClusterScriptTestUtils::GetNumUndoableTransactions(), NumTransactions);
		});

		It("raises for a native, missing or inherited component, or an invalid or used new name", [this]()
		{
			if (!CreateAsset(0, 0) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			auto ExpectRenameRaise = [this](const FString& ComponentName, const FString& NewName, const FString& ExpectedText)
			{
				ExpectRaise(TEXT("RenameComponent"), [this, ComponentName, NewName](FScriptCallParams& Params)
				{
					Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), Blueprint);
					Params.Set<FString>(TEXT("ComponentName"), ComponentName);
					Params.Set<FString>(TEXT("NewName"), NewName);
				}, ExpectedText);
			};

			ExpectRenameRaise(GetNativeRootName(), TEXT("Renamed"), TEXT("native component"));
			ExpectRenameRaise(TEXT("Nope"), TEXT("Renamed"), TEXT("has no component 'Nope'"));
			ExpectRenameRaise(TEXT("Screen_L"), TEXT("Bad Name"), TEXT("is not a valid component name"));
			ExpectRenameRaise(TEXT("Screen_L"), DefaultScreenName, TEXT("Name is already in use"));

			// A child asset inherits Screen_L
			if (!CreateChildAsset())
			{
				return;
			}

			ExpectRaise(TEXT("RenameComponent"), [this](FScriptCallParams& Params)
			{
				Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), ChildBlueprint);
				Params.Set<FString>(TEXT("ComponentName"), TEXT("Screen_L"));
				Params.Set<FString>(TEXT("NewName"), TEXT("Renamed"));
			}, TEXT("inherited from a parent Blueprint"));
		});
	});

	Describe("RemoveComponent", [this]()
	{
		It("raises while a config value of the asset or a stage names the component", [this]()
		{
			if (!CreateAsset(1, 1) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr)
			{
				AddError(TEXT("The asset has no VP_0"));
				return;
			}
			AssetViewport->ProjectionPolicy.Parameters.Add(TEXT("mesh_component"), TEXT("Screen_L"));

			if (!PlaceStage())
			{
				return;
			}

			auto ExpectRemoveRaise = [this](const FString& ExpectedText)
			{
				ExpectRaise(TEXT("RemoveComponent"), [this](FScriptCallParams& Params)
				{
					Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), Blueprint);
					Params.Set<FString>(TEXT("ComponentName"), TEXT("Screen_L"));
				}, ExpectedText);
			};

			ExpectRemoveRaise(TEXT("Cluster.Nodes.Node_0.Viewports.VP_0.ProjectionPolicy.Parameters.mesh_component"));

			// Only the stage's override names it now
			AssetViewport->ProjectionPolicy.Parameters.Remove(TEXT("mesh_component"));
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (StageViewport == nullptr)
			{
				AddError(TEXT("The stage has no VP_0"));
				return;
			}
			StageViewport->DisplayDeviceName = TEXT("Screen_L");

			ExpectRemoveRaise(TEXT("Cluster.Nodes.Node_0.Viewports.VP_0.DisplayDeviceName on stage"));
		});

		It("removes the component, promotes its children and drops it from hide lists, as one undoable change", [this]()
		{
			if (!CreateAsset(1, 1) || !AddTestScreen(TEXT("Screen_L")) || !AddTestScreen(TEXT("Screen_Child"), TEXT("Screen_L")))
			{
				return;
			}

			GetAssetConfig()->StageSettings.HideList.RootActorComponentNames.Add(TEXT("Screen_L"));

			if (!PlaceStage())
			{
				return;
			}

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this]()
				{
					Subsystem->RemoveComponent(Blueprint, TEXT("Screen_L"));
				},
				[this]()
				{
					USCS_Node* Node = FindComponentNode(TEXT("Screen_L"));
					USCS_Node* ChildNode = FindComponentNode(TEXT("Screen_Child"));
					TestTrue(TEXT("Undo restored the component and its child"), Node != nullptr && ChildNode != nullptr && Node->GetChildNodes().Contains(ChildNode));
					TestEqual(TEXT("Undo restored the hide list"), GetHideList(GetAssetConfig()), FString(TEXT("Screen_L")));
					TestNotNull(TEXT("Undo restored the stage's component"), FindStageComponent(TEXT("Screen_L")));
				},
				[this]()
				{
					USCS_Node* ChildNode = FindComponentNode(TEXT("Screen_Child"));
					TestNull(TEXT("The component is gone"), FindComponentNode(TEXT("Screen_L")));
					TestTrue(TEXT("The child moved to the root"), ChildNode != nullptr && Blueprint->SimpleConstructionScript->FindParentNode(ChildNode) == nullptr);
					TestEqual(TEXT("The asset's hide list"), GetHideList(GetAssetConfig()), FString());
					TestEqual(TEXT("The stage's hide list"), GetHideList(GetStageConfig()), FString());
					TestNull(TEXT("The stage's component is gone"), FindStageComponent(TEXT("Screen_L")));
					TestNotNull(TEXT("The stage keeps the child"), FindStageComponent(TEXT("Screen_Child")));
				});
		});

		It("frees the name for AddComponent before a compile", [this]()
		{
			if (!CreateAsset(0, 0) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			Subsystem->RemoveComponent(Blueprint, TEXT("Screen_L"));
			TestNull(TEXT("The component is gone"), FindComponentNode(TEXT("Screen_L")));

			AddTestScreen(TEXT("Screen_L"));
		});

		It("raises for a native or missing component", [this]()
		{
			if (!CreateAsset(0, 0))
			{
				return;
			}

			const FString NativeRootName = GetNativeRootName();
			ExpectRaise(TEXT("RemoveComponent"), [this, NativeRootName](FScriptCallParams& Params)
			{
				Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), Blueprint);
				Params.Set<FString>(TEXT("ComponentName"), NativeRootName);
			}, TEXT("native component"));

			ExpectRaise(TEXT("RemoveComponent"), [this](FScriptCallParams& Params)
			{
				Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), Blueprint);
				Params.Set<FString>(TEXT("ComponentName"), TEXT("Nope"));
			}, TEXT("has no component 'Nope'"));
		});
	});

	Describe("GetComponentNames", [this]()
	{
		It("lists native components first, then the asset's, filtered by class", [this]()
		{
			if (!CreateAsset(0, 0) || !AddTestScreen(TEXT("Screen_L")))
			{
				return;
			}

			const TArray<FString> Names = Subsystem->GetComponentNames(Blueprint, nullptr);
			const int32 NativeIndex = Names.IndexOfByKey(GetNativeRootName());
			const int32 ScreenIndex = Names.IndexOfByKey(FString(DefaultScreenName));
			TestTrue(TEXT("The native root component comes before the asset's components"), NativeIndex != INDEX_NONE && ScreenIndex != INDEX_NONE && NativeIndex < ScreenIndex);

			TestEqual(TEXT("Screens"), Join(Subsystem->GetComponentNames(Blueprint, UDisplayClusterScreenComponent::StaticClass())),
				FString::Printf(TEXT("%s,Screen_L"), DefaultScreenName));
		});
	});

	Describe("Building a config from scratch", [this]()
	{
		It("gives a valid two-node, two-screen Mesh config that a stage builds after a compile", [this]()
		{
			Subsystem = GEditor ? GEditor->GetEditorSubsystem<UDisplayClusterConfiguratorEditorSubsystem>() : nullptr;
			if (Subsystem == nullptr)
			{
				AddError(TEXT("The Configurator editor subsystem doesn't exist"));
				return;
			}

			// CreateConfigAsset refuses read-only roots such as /Temp
			const FString PackageName = FString::Printf(TEXT("/Game/DisplayClusterScriptTests/ComponentsScriptSpec/NDC_Step3_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
			Blueprint = Subsystem->CreateConfigAsset(PackageName);
			if (Blueprint == nullptr)
			{
				AddError(TEXT("CreateConfigAsset returned None"));
				return;
			}
			bBlueprintInAssetRegistry = true;

			// CleanUpAssetAndPackage expects both rooted, as CreateTestConfigAsset leaves them
			Blueprint->AddToRoot();
			Blueprint->GetPackage()->AddToRoot();

			TestNotNull(TEXT("node_left"), Subsystem->AddClusterNode(Blueprint, TEXT("node_left"), TEXT("127.0.0.1")));
			TestNotNull(TEXT("node_right"), Subsystem->AddClusterNode(Blueprint, TEXT("node_right"), TEXT("127.0.0.1")));
			Subsystem->SetPrimaryNode(Blueprint, TEXT("node_left"));

			// The location and size are set on the template directly: no stage is placed yet
			auto AddSizedScreen = [this](const TCHAR* ScreenName, const FVector& Location)
			{
				UDisplayClusterScreenComponent* Screen = Cast<UDisplayClusterScreenComponent>(
					Subsystem->AddComponent(Blueprint, UDisplayClusterScreenComponent::StaticClass(), ScreenName));
				if (Screen != nullptr)
				{
					Screen->SetRelativeLocation(Location);
					Screen->SetScreenSize(FVector2D(300.0, 200.0));
				}
			};
			AddSizedScreen(TEXT("screen_left"), FVector(0.0, -150.0, 0.0));
			AddSizedScreen(TEXT("screen_right"), FVector(0.0, 150.0, 0.0));
			TestEqual(TEXT("Screens"), Join(Subsystem->GetComponentNames(Blueprint, UDisplayClusterScreenComponent::StaticClass())), FString(TEXT("screen_left,screen_right")));

			TestNotNull(TEXT("vp_left"), Subsystem->AddViewport(Blueprint, TEXT("node_left"), TEXT("vp_left")));
			TestNotNull(TEXT("vp_right"), Subsystem->AddViewport(Blueprint, TEXT("node_right"), TEXT("vp_right")));
			// No stage is placed yet, so a direct write is enough
			auto SetMeshPolicy = [this](const TCHAR* ViewportId, const TCHAR* ScreenName)
			{
				if (UDisplayClusterConfigurationViewport* Viewport = Subsystem->FindViewport(Blueprint, ViewportId))
				{
					Viewport->Modify();
					Viewport->ProjectionPolicy.Type = TEXT("Mesh");
					Viewport->ProjectionPolicy.Parameters = { { TEXT("mesh_component"), ScreenName } };
				}
			};
			SetMeshPolicy(TEXT("vp_left"), TEXT("screen_left"));
			SetMeshPolicy(TEXT("vp_right"), TEXT("screen_right"));

			TestEqual(TEXT("Primary node"), Subsystem->GetPrimaryNodeId(Blueprint), FString(TEXT("node_left")));
			TestEqual(TEXT("Viewports"), Join(Subsystem->GetViewportIds(Blueprint)), FString(TEXT("vp_left,vp_right")));

			FKismetEditorUtilities::CompileBlueprint(Blueprint);
			TestTrue(TEXT("The asset compiles"), Blueprint->Status == BS_UpToDate || Blueprint->Status == BS_UpToDateWithWarnings);

			for (const FDisplayClusterConfigValidationMessage& Message : Subsystem->ValidateConfig(Blueprint))
			{
				if (Message.Severity == EDisplayClusterConfigValidationSeverity::Error)
				{
					AddError(FString::Printf(TEXT("Validation error: %s"), *Message.Message));
				}
				else
				{
					AddInfo(FString::Printf(TEXT("Validation message: %s"), *Message.Message));
				}
			}

			World = DisplayClusterTestUtils::CreateWorld();
			Stage = DisplayClusterScriptTestUtils::PlaceTestStage(World, Blueprint);
			TestNotNull(TEXT("A stage has screen_left"), FindStageComponent(TEXT("screen_left")));
			TestNotNull(TEXT("A stage has screen_right"), FindStageComponent(TEXT("screen_right")));

			const FString Exported = Subsystem->ExportConfigToString(Blueprint);
			TestTrue(TEXT("The export names screen_left"), Exported.Contains(TEXT("\"screen_left\"")));
			TestTrue(TEXT("The export names screen_right"), Exported.Contains(TEXT("\"screen_right\"")));
			TestTrue(TEXT("The export has the mesh policy parameter"), Exported.Contains(TEXT("\"mesh_component\"")));
		});
	});

	Describe("Python", [this]()
	{
		It("add_component takes a native or Blueprint class and returns the template", [this]()
		{
			if (!CreateAsset(0, 0) || !CreateComponentBlueprint())
			{
				return;
			}

			const FString AddComponentCall = FString::Printf(
				TEXT("__import__('unreal').get_editor_subsystem(__import__('unreal').DisplayClusterConfiguratorEditorSubsystem).add_component(")
				TEXT("__import__('unreal').find_object(None, '%s'), "), *Blueprint->GetPathName());

			// Each call and the repr of the returned object's class name
			const TPair<FString, FString> Calls[] = {
				{ AddComponentCall + TEXT("__import__('unreal').DisplayClusterScreenComponent, 'PyScreen').get_class().get_name()"),
					TEXT("'DisplayClusterScreenComponent'") },
				{ AddComponentCall + FString::Printf(TEXT("__import__('unreal').load_class(None, '%s'), 'PyCustom').get_class().get_name()"), *ComponentBlueprint->GeneratedClass->GetPathName()),
					FString::Printf(TEXT("'%s'"), *ComponentBlueprint->GeneratedClass->GetName()) } };

			for (const TPair<FString, FString>& Call : Calls)
			{
				FString Result;
				bool bPythonAvailable = false;
				const bool bSucceeded = DisplayClusterScriptTestUtils::EvaluatePython(Call.Key, Result, bPythonAvailable);
				if (!bPythonAvailable)
				{
					AddWarning(TEXT("Python isn't available; skipped the Python calls"));
					return;
				}

				if (TestTrue(TEXT("The Python call ran"), bSucceeded))
				{
					TestEqual(TEXT("It returned a template of the class passed"), Result, Call.Value);
				}
			}

			TestNotNull(TEXT("The asset has PyScreen"), FindComponentNode(TEXT("PyScreen")));
			TestNotNull(TEXT("The asset has PyCustom"), FindComponentNode(TEXT("PyCustom")));
		});
	});
}

#endif
