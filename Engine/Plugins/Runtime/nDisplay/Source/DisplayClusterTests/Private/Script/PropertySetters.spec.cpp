// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Blueprints/DisplayClusterBlueprint.h"
#include "Components/DisplayClusterCameraComponent.h"
#include "Components/DisplayClusterICVFXCameraComponent.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfigurationTypes_Viewport.h"
#include "DisplayClusterConfiguratorEditorSubsystem.h"
#include "DisplayClusterRootActor.h"
#include "DisplayClusterScriptTestUtils.h"
#include "DisplayClusterTestUtils.h"
#include "Editor.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::DisplayCluster::Script::PropertySettersTests
{
	const TCHAR* const CameraName = TEXT("ICVFXCamera");

	/** The name of the id parameter of a setter, or null for SetConfigProperty and SetStageConfigProperty. */
	const TCHAR* GetIdParameterName(const TCHAR* FunctionName)
	{
		const FString Name = FString(FunctionName).Replace(TEXT("SetStage"), TEXT("Set"));
		if (Name == TEXT("SetNodeProperty"))
		{
			return TEXT("NodeId");
		}
		if (Name == TEXT("SetViewportProperty"))
		{
			return TEXT("ViewportId");
		}
		if (Name == TEXT("SetHostProperty"))
		{
			return TEXT("Host");
		}
		if (Name == TEXT("SetComponentProperty"))
		{
			return TEXT("ComponentName");
		}
		return nullptr;
	}

	/** What a reader returns when its object is gone, and when the value is absent (no array element or map key). */
	const TCHAR* const MissingObject = TEXT("<missing object>");
	const TCHAR* const NoValue = TEXT("<none>");

	FString ReadViewportGradingTargets(const UDisplayClusterConfigurationData& Config)
	{
		const TArray<FDisplayClusterConfigurationViewport_PerViewportColorGrading>& Grading = Config.StageSettings.PerViewportColorGrading;
		return Grading.Num() > 0 ? FString::Join(Grading[0].ApplyPostProcessToObjects, TEXT(",")) : FString(NoValue);
	}

	FString ReadPrimaryNodeId(const UDisplayClusterConfigurationData& Config)
	{
		return Config.Cluster ? Config.Cluster->PrimaryNode.Id : FString(NoValue);
	}

	FString ReadClusterBufferRatioMult(const UDisplayClusterConfigurationData& Config)
	{
		return FString::SanitizeFloat(Config.RenderFrameSettings.ClusterBufferRatioMult);
	}

	FString ReadFullscreen(const UDisplayClusterConfigurationClusterNode& Node)
	{
		return LexToString(Node.bIsFullscreen);
	}

	FString ReadHost(const UDisplayClusterConfigurationClusterNode& Node)
	{
		return Node.Host;
	}

	FString ReadSetterTestParameter(const UDisplayClusterConfigurationViewport& Viewport)
	{
		const FString* Value = Viewport.ProjectionPolicy.Parameters.Find(TEXT("SetterTest"));
		return Value ? *Value : FString(NoValue);
	}

	FString ReadRenderTargetRatio(const UDisplayClusterConfigurationViewport& Viewport)
	{
		return FString::SanitizeFloat(Viewport.RenderSettings.RenderTargetRatio);
	}

	FString ReadMediaEnabled(const UDisplayClusterConfigurationViewport& Viewport)
	{
		return LexToString(Viewport.RenderSettings.Media.bEnable);
	}

	FString ReadPostprocessStartEnabled(const UDisplayClusterConfigurationViewport& Viewport)
	{
		return LexToString(Viewport.RenderSettings.CustomPostprocess.Start.bIsEnabled);
	}

	FString ReadNumParameterOverrides(const UDisplayClusterConfigurationViewport& Viewport)
	{
		return FString::FromInt(Viewport.RenderSettings.UpscalerSettings.ParameterOverrideGuids.Num());
	}

	FString ReadCameraPostprocessStartEnabled(const UDisplayClusterICVFXCameraComponent& Camera)
	{
		return LexToString(Camera.CameraSettings.RenderSettings.CustomPostprocess.Start.bIsEnabled);
	}

	FString ReadNodeGradingTargets(const UDisplayClusterICVFXCameraComponent& Camera)
	{
		const TArray<FDisplayClusterConfigurationViewport_PerNodeColorGrading>& Grading = Camera.CameraSettings.PerNodeColorGrading;
		return Grading.Num() > 0 ? FString::Join(Grading[0].ApplyPostProcessToObjects, TEXT(",")) : FString(NoValue);
	}

	FString ReadChromakeySizeMult(const UDisplayClusterICVFXCameraComponent& Camera)
	{
		return FString::SanitizeFloat(Camera.CameraSettings.Chromakey.ChromakeyRenderTexture.ChromakeySizeMult);
	}

	FString ReadRenderOrder(const UDisplayClusterICVFXCameraComponent& Camera)
	{
		return FString::FromInt(Camera.CameraSettings.RenderSettings.RenderOrder);
	}
}

BEGIN_DEFINE_SPEC(FPropertySettersScriptSpec, "DisplayCluster.Script.PropertySetters", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

	UDisplayClusterBlueprint* Blueprint = nullptr;
	UWorld* World = nullptr;
	ADisplayClusterRootActor* Stage = nullptr;
	UDisplayClusterConfiguratorEditorSubsystem* Subsystem = nullptr;

	UDisplayClusterConfigurationData* GetAssetConfig() const;
	UDisplayClusterConfigurationData* GetStageConfig() const;
	static UDisplayClusterConfigurationClusterNode* FindNode(UDisplayClusterConfigurationData* Config, const FString& NodeId);
	static UDisplayClusterConfigurationViewport* FindViewport(UDisplayClusterConfigurationData* Config, const FString& NodeId, const FString& ViewportId);

	/** The asset's ICVFX camera template (its SCS node's), and the stage's camera made from it. */
	UDisplayClusterICVFXCameraComponent* GetCameraTemplate() const;
	UDisplayClusterICVFXCameraComponent* GetStageCamera() const;

	/** The host of Node_0 in the asset, or empty. */
	FString GetTestHost() const;

	/** Calls a setter through a script frame and returns the raised error (empty if none). Id is ignored by SetConfigProperty. */
	FString CallSetter(const TCHAR* FunctionName, UDisplayClusterBlueprint* InBlueprint, const FString& Id, const FString& Path, const FString& Value);

	/** CallSetter for a stage setter (SetStageConfigProperty and the like). */
	FString CallStageSetter(const TCHAR* FunctionName, ADisplayClusterRootActor* InStage, const FString& Id, const FString& Path, const FString& Value);

	FString SetConfig(const FString& Path, const FString& Value);
	FString SetNode(const FString& NodeId, const FString& Path, const FString& Value);
	FString SetViewport(const FString& ViewportId, const FString& Path, const FString& Value);
	FString SetHost(const FString& Host, const FString& Path, const FString& Value);
	FString SetComponent(const FString& ComponentName, const FString& Path, const FString& Value);

	FString SetStageConfig(const FString& Path, const FString& Value);
	FString SetStageNode(const FString& NodeId, const FString& Path, const FString& Value);
	FString SetStageViewport(const FString& ViewportId, const FString& Path, const FString& Value);
	FString SetStageComponent(const FString& ComponentName, const FString& Path, const FString& Value);

	/** Reads a value as text, looking its object up again each time (an edit can rebuild a stage component). */
	using FReadValue = TFunction<FString()>;

	/** Readers of the asset's (bStage false) or the stage's config, Node_0, VP_0 or camera; MissingObject when it's gone. */
	FReadValue ReadConfig(bool bStage, TFunction<FString(const UDisplayClusterConfigurationData&)> Read) const;
	FReadValue ReadNode(bool bStage, TFunction<FString(const UDisplayClusterConfigurationClusterNode&)> Read) const;
	FReadValue ReadViewport(bool bStage, TFunction<FString(const UDisplayClusterConfigurationViewport&)> Read) const;
	FReadValue ReadCamera(bool bStage, TFunction<FString(const UDisplayClusterICVFXCameraComponent&)> Read) const;

	/** False, with an error, if either value is MissingObject. */
	bool TestReadable(const FString& AssetValue, const FString& StageValue);

	/** Call (which returns the raised error) sets Expected on the asset in one undo step and the stage follows; undo reverts both. */
	void ExpectAssetSetterSets(TFunction<FString()> Call, FReadValue ReadAsset, FReadValue ReadStage, const FString& Expected);

	/** Call sets Expected on the stage in one undo step and leaves the asset; undo reverts the stage. */
	void ExpectStageSetterSets(TFunction<FString()> Call, FReadValue ReadAsset, FReadValue ReadStage, const FString& Expected);

	/** Call raises ExpectedText and leaves the asset and the stage, before and after undo. */
	void ExpectSetterRefuses(TFunction<FString()> Call, const FString& ExpectedText, FReadValue ReadAsset, FReadValue ReadStage);

END_DEFINE_SPEC(FPropertySettersScriptSpec)

UDisplayClusterConfigurationData* FPropertySettersScriptSpec::GetAssetConfig() const
{
	return Blueprint ? Blueprint->GetOrLoadConfig() : nullptr;
}

UDisplayClusterConfigurationData* FPropertySettersScriptSpec::GetStageConfig() const
{
	return Stage ? Stage->GetConfigData() : nullptr;
}

UDisplayClusterConfigurationClusterNode* FPropertySettersScriptSpec::FindNode(UDisplayClusterConfigurationData* Config, const FString& NodeId)
{
	return (Config && Config->Cluster) ? Config->Cluster->Nodes.FindRef(NodeId).Get() : nullptr;
}

UDisplayClusterConfigurationViewport* FPropertySettersScriptSpec::FindViewport(UDisplayClusterConfigurationData* Config, const FString& NodeId, const FString& ViewportId)
{
	UDisplayClusterConfigurationClusterNode* Node = FindNode(Config, NodeId);
	return Node ? Node->Viewports.FindRef(ViewportId).Get() : nullptr;
}

UDisplayClusterICVFXCameraComponent* FPropertySettersScriptSpec::GetCameraTemplate() const
{
	USimpleConstructionScript* SCS = Blueprint ? Blueprint->SimpleConstructionScript.Get() : nullptr;
	USCS_Node* Node = SCS ? SCS->FindSCSNode(FName(UE::DisplayCluster::Script::PropertySettersTests::CameraName)) : nullptr;
	return Node ? Cast<UDisplayClusterICVFXCameraComponent>(Node->ComponentTemplate) : nullptr;
}

UDisplayClusterICVFXCameraComponent* FPropertySettersScriptSpec::GetStageCamera() const
{
	if (Stage == nullptr)
	{
		return nullptr;
	}

	TArray<UDisplayClusterICVFXCameraComponent*> Cameras;
	Stage->GetComponents(Cameras);
	for (UDisplayClusterICVFXCameraComponent* Camera : Cameras)
	{
		if (Camera != nullptr && Camera->GetName() == UE::DisplayCluster::Script::PropertySettersTests::CameraName)
		{
			return Camera;
		}
	}

	return nullptr;
}

FString FPropertySettersScriptSpec::GetTestHost() const
{
	const UDisplayClusterConfigurationClusterNode* Node = FindNode(GetAssetConfig(), TEXT("Node_0"));
	return Node ? Node->Host : FString();
}

FString FPropertySettersScriptSpec::CallSetter(const TCHAR* FunctionName, UDisplayClusterBlueprint* InBlueprint, const FString& Id, const FString& Path, const FString& Value)
{
	DisplayClusterScriptTestUtils::FScriptCallParams Params(Subsystem, FunctionName);
	Params.Set<UDisplayClusterBlueprint*>(TEXT("Blueprint"), InBlueprint);
	if (const TCHAR* IdName = UE::DisplayCluster::Script::PropertySettersTests::GetIdParameterName(FunctionName))
	{
		Params.Set<FString>(IdName, Id);
	}
	Params.Set<FString>(TEXT("PropertyPath"), Path);
	Params.Set<FString>(TEXT("Value"), Value);

	FString Error;
	DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error);
	return Error;
}

FString FPropertySettersScriptSpec::CallStageSetter(const TCHAR* FunctionName, ADisplayClusterRootActor* InStage, const FString& Id, const FString& Path, const FString& Value)
{
	DisplayClusterScriptTestUtils::FScriptCallParams Params(Subsystem, FunctionName);
	Params.Set<ADisplayClusterRootActor*>(TEXT("RootActor"), InStage);
	if (const TCHAR* IdName = UE::DisplayCluster::Script::PropertySettersTests::GetIdParameterName(FunctionName))
	{
		Params.Set<FString>(IdName, Id);
	}
	Params.Set<FString>(TEXT("PropertyPath"), Path);
	Params.Set<FString>(TEXT("Value"), Value);

	FString Error;
	DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error);
	return Error;
}

FString FPropertySettersScriptSpec::SetConfig(const FString& Path, const FString& Value)
{
	return CallSetter(TEXT("SetConfigProperty"), Blueprint, FString(), Path, Value);
}

FString FPropertySettersScriptSpec::SetNode(const FString& NodeId, const FString& Path, const FString& Value)
{
	return CallSetter(TEXT("SetNodeProperty"), Blueprint, NodeId, Path, Value);
}

FString FPropertySettersScriptSpec::SetViewport(const FString& ViewportId, const FString& Path, const FString& Value)
{
	return CallSetter(TEXT("SetViewportProperty"), Blueprint, ViewportId, Path, Value);
}

FString FPropertySettersScriptSpec::SetHost(const FString& Host, const FString& Path, const FString& Value)
{
	return CallSetter(TEXT("SetHostProperty"), Blueprint, Host, Path, Value);
}

FString FPropertySettersScriptSpec::SetComponent(const FString& ComponentName, const FString& Path, const FString& Value)
{
	return CallSetter(TEXT("SetComponentProperty"), Blueprint, ComponentName, Path, Value);
}

FString FPropertySettersScriptSpec::SetStageConfig(const FString& Path, const FString& Value)
{
	return CallStageSetter(TEXT("SetStageConfigProperty"), Stage, FString(), Path, Value);
}

FString FPropertySettersScriptSpec::SetStageNode(const FString& NodeId, const FString& Path, const FString& Value)
{
	return CallStageSetter(TEXT("SetStageNodeProperty"), Stage, NodeId, Path, Value);
}

FString FPropertySettersScriptSpec::SetStageViewport(const FString& ViewportId, const FString& Path, const FString& Value)
{
	return CallStageSetter(TEXT("SetStageViewportProperty"), Stage, ViewportId, Path, Value);
}

FString FPropertySettersScriptSpec::SetStageComponent(const FString& ComponentName, const FString& Path, const FString& Value)
{
	return CallStageSetter(TEXT("SetStageComponentProperty"), Stage, ComponentName, Path, Value);
}

FPropertySettersScriptSpec::FReadValue FPropertySettersScriptSpec::ReadConfig(bool bStage, TFunction<FString(const UDisplayClusterConfigurationData&)> Read) const
{
	return [this, bStage, Read]()
	{
		const UDisplayClusterConfigurationData* Config = bStage ? GetStageConfig() : GetAssetConfig();
		return Config ? Read(*Config) : FString(UE::DisplayCluster::Script::PropertySettersTests::MissingObject);
	};
}

FPropertySettersScriptSpec::FReadValue FPropertySettersScriptSpec::ReadNode(bool bStage, TFunction<FString(const UDisplayClusterConfigurationClusterNode&)> Read) const
{
	return [this, bStage, Read]()
	{
		const UDisplayClusterConfigurationClusterNode* Node = FindNode(bStage ? GetStageConfig() : GetAssetConfig(), TEXT("Node_0"));
		return Node ? Read(*Node) : FString(UE::DisplayCluster::Script::PropertySettersTests::MissingObject);
	};
}

FPropertySettersScriptSpec::FReadValue FPropertySettersScriptSpec::ReadViewport(bool bStage, TFunction<FString(const UDisplayClusterConfigurationViewport&)> Read) const
{
	return [this, bStage, Read]()
	{
		const UDisplayClusterConfigurationViewport* Viewport = FindViewport(bStage ? GetStageConfig() : GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
		return Viewport ? Read(*Viewport) : FString(UE::DisplayCluster::Script::PropertySettersTests::MissingObject);
	};
}

FPropertySettersScriptSpec::FReadValue FPropertySettersScriptSpec::ReadCamera(bool bStage, TFunction<FString(const UDisplayClusterICVFXCameraComponent&)> Read) const
{
	return [this, bStage, Read]()
	{
		const UDisplayClusterICVFXCameraComponent* Camera = bStage ? GetStageCamera() : GetCameraTemplate();
		return Camera ? Read(*Camera) : FString(UE::DisplayCluster::Script::PropertySettersTests::MissingObject);
	};
}

bool FPropertySettersScriptSpec::TestReadable(const FString& AssetValue, const FString& StageValue)
{
	const TCHAR* const MissingObject = UE::DisplayCluster::Script::PropertySettersTests::MissingObject;
	if (AssetValue == MissingObject || StageValue == MissingObject)
	{
		AddError(TEXT("Missing the asset's or the stage's object"));
		return false;
	}

	return true;
}

void FPropertySettersScriptSpec::ExpectAssetSetterSets(TFunction<FString()> Call, FReadValue ReadAsset, FReadValue ReadStage, const FString& Expected)
{
	const FString OriginalAsset = ReadAsset();
	const FString OriginalStage = ReadStage();
	if (!TestReadable(OriginalAsset, OriginalStage) || !TestNotEqual(TEXT("The new value differs from the asset's"), OriginalAsset, Expected))
	{
		return;
	}

	DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
		[this, &Call]()
		{
			TestEqual(TEXT("No error"), Call(), FString());
		},
		[this, &ReadAsset, &ReadStage, &OriginalAsset, &OriginalStage]()
		{
			TestEqual(TEXT("Undo reverts the asset"), ReadAsset(), OriginalAsset);
			TestEqual(TEXT("Undo reverts the stage"), ReadStage(), OriginalStage);
		},
		[this, &ReadAsset, &ReadStage, &Expected]()
		{
			TestEqual(TEXT("The asset changed"), ReadAsset(), Expected);
			TestEqual(TEXT("The stage followed"), ReadStage(), Expected);
		});
}

void FPropertySettersScriptSpec::ExpectStageSetterSets(TFunction<FString()> Call, FReadValue ReadAsset, FReadValue ReadStage, const FString& Expected)
{
	const FString OriginalAsset = ReadAsset();
	const FString OriginalStage = ReadStage();
	if (!TestReadable(OriginalAsset, OriginalStage) || !TestNotEqual(TEXT("The new value differs from the stage's"), OriginalStage, Expected))
	{
		return;
	}

	DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
		[this, &Call]()
		{
			TestEqual(TEXT("No error"), Call(), FString());
		},
		[this, &ReadAsset, &ReadStage, &OriginalAsset, &OriginalStage]()
		{
			TestEqual(TEXT("Undo reverts the stage"), ReadStage(), OriginalStage);
			TestEqual(TEXT("The asset is unchanged after undo"), ReadAsset(), OriginalAsset);
		},
		[this, &ReadAsset, &ReadStage, &OriginalAsset, &Expected]()
		{
			TestEqual(TEXT("The stage changed"), ReadStage(), Expected);
			TestEqual(TEXT("The asset is unchanged"), ReadAsset(), OriginalAsset);
		});
}

void FPropertySettersScriptSpec::ExpectSetterRefuses(TFunction<FString()> Call, const FString& ExpectedText, FReadValue ReadAsset, FReadValue ReadStage)
{
	const FString OriginalAsset = ReadAsset();
	const FString OriginalStage = ReadStage();
	if (!TestReadable(OriginalAsset, OriginalStage))
	{
		return;
	}

	DisplayClusterScriptTestUtils::ExpectRefused(*this, MoveTemp(Call), ExpectedText,
		[this, &ReadAsset, &ReadStage, &OriginalAsset, &OriginalStage]()
		{
			TestEqual(TEXT("The asset is unchanged"), ReadAsset(), OriginalAsset);
			TestEqual(TEXT("The stage is unchanged"), ReadStage(), OriginalStage);
		});
}

void FPropertySettersScriptSpec::Define()
{
	BeforeEach([this]()
	{
		Subsystem = GEditor ? GEditor->GetEditorSubsystem<UDisplayClusterConfiguratorEditorSubsystem>() : nullptr;
		Blueprint = DisplayClusterScriptTestUtils::CreateTestConfigAsset(2, 1);

		USimpleConstructionScript* SCS = Blueprint ? Blueprint->SimpleConstructionScript.Get() : nullptr;
		USCS_Node* CameraNode = SCS ? SCS->CreateNode(UDisplayClusterICVFXCameraComponent::StaticClass(), FName(UE::DisplayCluster::Script::PropertySettersTests::CameraName)) : nullptr;
		if (Subsystem == nullptr || CameraNode == nullptr)
		{
			AddError(TEXT("Setup failed: no configurator subsystem, test asset or ICVFX camera"));
			return;
		}

		// Test assets have no hosts
		for (int32 NodeIndex = 0; NodeIndex < 2; ++NodeIndex)
		{
			if (UDisplayClusterConfigurationClusterNode* Node = FindNode(GetAssetConfig(), FString::Printf(TEXT("Node_%d"), NodeIndex)))
			{
				Node->Host = FString::Printf(TEXT("10.0.0.%d"), NodeIndex + 1);
			}
		}

		const TArray<USCS_Node*>& RootNodes = SCS->GetRootNodes();
		if (RootNodes.Num() > 0 && RootNodes[0] != nullptr)
		{
			RootNodes[0]->AddChildNode(CameraNode);
		}
		else
		{
			SCS->AddNode(CameraNode);
		}
		FKismetEditorUtilities::CompileBlueprint(Blueprint);

		World = DisplayClusterTestUtils::CreateWorld();
		Stage = DisplayClusterScriptTestUtils::PlaceTestStage(World, Blueprint);
		if (Stage == nullptr || GetStageConfig() == nullptr || GetStageCamera() == nullptr)
		{
			AddError(TEXT("Setup failed: no placed stage, stage config or stage camera"));
			return;
		}

		DisplayClusterScriptTestUtils::ResetTransactions();
	});

	AfterEach([this]()
	{
		DisplayClusterScriptTestUtils::ResetTransactions();

		Stage = nullptr;
		if (Blueprint)
		{
			DisplayClusterTestUtils::CleanUpAssetAndPackage(Blueprint);
			Blueprint = nullptr;
		}

		if (World)
		{
			DisplayClusterTestUtils::CleanUpWorld(World);
			World = nullptr;
		}
	});

	Describe("SetViewportProperty", [this]()
	{
		It("sets a nested field in one undo step, and the stage follows", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr || FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0")) == nullptr)
			{
				AddError(TEXT("Missing asset or stage viewport VP_0"));
				return;
			}

			const float Original = AssetViewport->RenderSettings.BufferRatio;
			const float NewRatio = Original == 0.5f ? 0.25f : 0.5f;
			Blueprint->GetOutermost()->SetDirtyFlag(false);

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, NewRatio]()
				{
					TestEqual(TEXT("No error"), SetViewport(TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), FString::SanitizeFloat(NewRatio)), FString());
				},
				[this, AssetViewport, Original]()
				{
					UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
					TestEqual(TEXT("Undo reverts the asset"), AssetViewport->RenderSettings.BufferRatio, Original);
					TestEqual(TEXT("Undo reverts the stage"), StageViewport ? StageViewport->RenderSettings.BufferRatio : -1.0f, Original);
				},
				[this, AssetViewport, NewRatio]()
				{
					UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
					TestEqual(TEXT("The asset changed"), AssetViewport->RenderSettings.BufferRatio, NewRatio);
					TestEqual(TEXT("The stage followed"), StageViewport ? StageViewport->RenderSettings.BufferRatio : -1.0f, NewRatio);
					TestTrue(TEXT("The transaction records the stage viewport (Multi-User replicates it)"),
						DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(StageViewport));
				});

			TestTrue(TEXT("The asset is dirty"), Blueprint->GetOutermost()->IsDirty());
		});

		It("replaces a map, sets an existing key and adds a new one", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr)
			{
				AddError(TEXT("Missing asset viewport VP_0"));
				return;
			}

			TestEqual(TEXT("No error replacing the map"), SetViewport(TEXT("VP_0"), TEXT("ProjectionPolicy.Parameters"), TEXT("{\"a\": \"1\", \"b\": \"2\"}")), FString());
			TestEqual(TEXT("The map was replaced"), AssetViewport->ProjectionPolicy.Parameters.Num(), 2);

			TestEqual(TEXT("No error setting a key"), SetViewport(TEXT("VP_0"), TEXT("ProjectionPolicy.Parameters.a"), TEXT("\"3\"")), FString());
			TestEqual(TEXT("The key was set"), AssetViewport->ProjectionPolicy.Parameters.FindRef(TEXT("a")), FString(TEXT("3")));

			TestEqual(TEXT("No error adding a key"), SetViewport(TEXT("VP_0"), TEXT("projection_policy.parameters.c"), TEXT("\"4\"")), FString());
			TestEqual(TEXT("The key was added"), AssetViewport->ProjectionPolicy.Parameters.FindRef(TEXT("c")), FString(TEXT("4")));
			TestEqual(TEXT("The other keys are kept"), AssetViewport->ProjectionPolicy.Parameters.Num(), 3);

			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			TestTrue(TEXT("The stage followed"), StageViewport && StageViewport->ProjectionPolicy.Parameters.OrderIndependentCompareEqual(AssetViewport->ProjectionPolicy.Parameters));
		});

		It("sets a struct from its text form and an enum by name", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr)
			{
				AddError(TEXT("Missing asset viewport VP_0"));
				return;
			}

			TestEqual(TEXT("No error setting Region"), SetViewport(TEXT("VP_0"), TEXT("Region"), TEXT("\"(X=10,Y=20,W=300,H=200)\"")), FString());
			TestEqual(TEXT("Region.X"), AssetViewport->Region.X, 10);
			TestEqual(TEXT("Region.Y"), AssetViewport->Region.Y, 20);
			TestEqual(TEXT("Region.W"), AssetViewport->Region.W, 300);
			TestEqual(TEXT("Region.H"), AssetViewport->Region.H, 200);

			const bool bWasPixels = AssetViewport->RenderSettings.Overscan.Mode == EDisplayClusterConfigurationViewportOverscanMode::Pixels;
			const TCHAR* NewModeJson = bWasPixels ? TEXT("\"Percent\"") : TEXT("\"Pixels\"");
			TestEqual(TEXT("No error setting the enum"), SetViewport(TEXT("VP_0"), TEXT("RenderSettings.Overscan.Mode"), NewModeJson), FString());
			TestEqual(TEXT("The enum changed"), AssetViewport->RenderSettings.Overscan.Mode,
				bWasPixels ? EDisplayClusterConfigurationViewportOverscanMode::Percent : EDisplayClusterConfigurationViewportOverscanMode::Pixels);
		});

		It("leaves a stage's overridden value", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr || StageViewport == nullptr)
			{
				AddError(TEXT("Missing asset or stage viewport VP_0"));
				return;
			}

			{
				FScopedTransaction Transaction(NSLOCTEXT("PropertySettersScriptSpec", "Override", "Override on the stage"));
				StageViewport->Modify();
				StageViewport->RenderSettings.BufferRatio = 0.75f;
			}

			TestEqual(TEXT("No error"), SetViewport(TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), TEXT("0.25")), FString());
			TestEqual(TEXT("The asset changed"), AssetViewport->RenderSettings.BufferRatio, 0.25f);
			TestEqual(TEXT("The stage keeps its override"), StageViewport->RenderSettings.BufferRatio, 0.75f);
		});
	});

	Describe("SetNodeProperty", [this]()
	{
		It("sets a struct from a JSON object, keeping the fields it doesn't name", [this]()
		{
			UDisplayClusterConfigurationClusterNode* AssetNode = FindNode(GetAssetConfig(), TEXT("Node_0"));
			if (AssetNode == nullptr)
			{
				AddError(TEXT("Missing asset node Node_0"));
				return;
			}

			TestEqual(TEXT("No error setting the whole rectangle"), SetNode(TEXT("Node_0"), TEXT("WindowRect"), TEXT("{\"X\": 10, \"Y\": 20, \"W\": 640, \"H\": 480}")), FString());
			TestEqual(TEXT("No error setting one field"), SetNode(TEXT("Node_0"), TEXT("window_rect"), TEXT("{\"W\": 800}")), FString());

			TestEqual(TEXT("WindowRect.X is kept"), AssetNode->WindowRect.X, 10);
			TestEqual(TEXT("WindowRect.Y is kept"), AssetNode->WindowRect.Y, 20);
			TestEqual(TEXT("WindowRect.W is set"), AssetNode->WindowRect.W, 800);
			TestEqual(TEXT("WindowRect.H is kept"), AssetNode->WindowRect.H, 480);

			UDisplayClusterConfigurationClusterNode* StageNode = FindNode(GetStageConfig(), TEXT("Node_0"));
			TestEqual(TEXT("The stage followed"), StageNode ? StageNode->WindowRect.W : -1, 800);
		});
	});

	Describe("SetConfigProperty", [this]()
	{
		It("sets an EditDefaultsOnly field of the cluster in one undo step, and the stage follows", [this]()
		{
			UDisplayClusterConfigurationCluster* AssetCluster = GetAssetConfig() ? GetAssetConfig()->Cluster.Get() : nullptr;
			if (AssetCluster == nullptr)
			{
				AddError(TEXT("Missing asset cluster"));
				return;
			}

			const FString Original = AssetCluster->Sync.RenderSyncPolicy.Type;
			const FString NewType = Original == TEXT("ethernet") ? TEXT("none") : TEXT("ethernet");

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, NewType]()
				{
					TestEqual(TEXT("No error"), SetConfig(TEXT("Cluster.Sync.RenderSyncPolicy.Type"), FString::Printf(TEXT("\"%s\""), *NewType)), FString());
				},
				[this, AssetCluster, Original]()
				{
					UDisplayClusterConfigurationCluster* StageCluster = GetStageConfig() ? GetStageConfig()->Cluster.Get() : nullptr;
					TestEqual(TEXT("Undo reverts the asset"), AssetCluster->Sync.RenderSyncPolicy.Type, Original);
					TestEqual(TEXT("Undo reverts the stage"), StageCluster ? StageCluster->Sync.RenderSyncPolicy.Type : FString(), Original);
				},
				[this, AssetCluster, NewType]()
				{
					UDisplayClusterConfigurationCluster* StageCluster = GetStageConfig() ? GetStageConfig()->Cluster.Get() : nullptr;
					TestEqual(TEXT("The asset changed"), AssetCluster->Sync.RenderSyncPolicy.Type, NewType);
					TestEqual(TEXT("The stage followed"), StageCluster ? StageCluster->Sync.RenderSyncPolicy.Type : FString(), NewType);
				});
		});

		It("refuses a field its EditCondition disables, then sets a whole array and an element by index", [this]()
		{
			UDisplayClusterConfigurationCluster* AssetCluster = GetAssetConfig() ? GetAssetConfig()->Cluster.Get() : nullptr;
			if (AssetCluster == nullptr)
			{
				AddError(TEXT("Missing asset cluster"));
				return;
			}

			const TCHAR* const ItemNamesPath = TEXT("Cluster.Failover.CriticalNodes.ItemNames");
			if (!AssetCluster->Failover.bEnabled)
			{
				const FString Error = SetConfig(ItemNamesPath, TEXT("[\"Node_0\"]"));
				TestTrue(FString::Printf(TEXT("Refused while failover is off: '%s'"), *Error), Error.Contains(TEXT("EditCondition 'bEnabled'")));
				TestTrue(TEXT("Nothing was set"), AssetCluster->Failover.CriticalNodes.ItemNames.IsEmpty());

				TestEqual(TEXT("No error enabling failover"), SetConfig(TEXT("Cluster.Failover.enabled"), TEXT("true")), FString());
			}

			TestEqual(TEXT("No error setting the array"), SetConfig(ItemNamesPath, TEXT("[\"Node_0\"]")), FString());
			TestEqual(TEXT("No error setting an element"), SetConfig(FString(ItemNamesPath) + TEXT("[0]"), TEXT("\"Node_1\"")), FString());
			TestEqual(TEXT("The array has one element"), AssetCluster->Failover.CriticalNodes.ItemNames.Num(), 1);
			TestEqual(TEXT("The element was set"), AssetCluster->Failover.CriticalNodes.ItemNames.IsEmpty() ? FString() : AssetCluster->Failover.CriticalNodes.ItemNames[0], FString(TEXT("Node_1")));

			const FString Error = SetConfig(FString(ItemNamesPath) + TEXT("[1]"), TEXT("\"Node_0\""));
			TestTrue(FString::Printf(TEXT("An index out of range raises: '%s'"), *Error), Error.Contains(TEXT("not an index")));
			TestEqual(TEXT("The array is unchanged"), AssetCluster->Failover.CriticalNodes.ItemNames.Num(), 1);
		});
	});

	Describe("SetHostProperty", [this]()
	{
		It("sets a value of a host's layout in one undo step", [this]()
		{
			UDisplayClusterConfigurationCluster* AssetCluster = GetAssetConfig() ? GetAssetConfig()->Cluster.Get() : nullptr;
			const FString Host = GetTestHost();
			if (AssetCluster == nullptr || Host.IsEmpty())
			{
				AddError(TEXT("Missing asset cluster or host of Node_0"));
				return;
			}

			const UDisplayClusterConfigurationHostDisplayData* ExistingLayout = AssetCluster->HostDisplayData.FindRef(Host);
			const FLinearColor Original = ExistingLayout ? ExistingLayout->Color : FLinearColor::Black;
			const FLinearColor NewColor = Original.Equals(FLinearColor::Red) ? FLinearColor::Green : FLinearColor::Red;
			const FString NewColorJson = FString::Printf(TEXT("{\"R\": %s, \"G\": %s, \"B\": %s, \"A\": 1}"),
				*FString::SanitizeFloat(NewColor.R), *FString::SanitizeFloat(NewColor.G), *FString::SanitizeFloat(NewColor.B));

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, &Host, &NewColorJson]()
				{
					TestEqual(TEXT("No error"), SetHost(Host, TEXT("Color"), NewColorJson), FString());
				},
				[this, AssetCluster, &Host, Original]()
				{
					// Undo also removes a layout this call created
					const UDisplayClusterConfigurationHostDisplayData* Layout = AssetCluster->HostDisplayData.FindRef(Host);
					TestTrue(TEXT("Undo reverts the layout"), Layout == nullptr || Layout->Color.Equals(Original));
				},
				[this, AssetCluster, &Host, NewColor]()
				{
					const UDisplayClusterConfigurationHostDisplayData* Layout = AssetCluster->HostDisplayData.FindRef(Host);
					TestTrue(TEXT("The layout exists"), Layout != nullptr);
					TestTrue(TEXT("The color was set"), Layout && Layout->Color.Equals(NewColor));
				});
		});

		It("refuses Position until manual placement is allowed", [this]()
		{
			UDisplayClusterConfigurationCluster* AssetCluster = GetAssetConfig() ? GetAssetConfig()->Cluster.Get() : nullptr;
			const FString Host = GetTestHost();
			if (AssetCluster == nullptr || Host.IsEmpty())
			{
				AddError(TEXT("Missing asset cluster or host of Node_0"));
				return;
			}

			const UDisplayClusterConfigurationHostDisplayData* ExistingLayout = AssetCluster->HostDisplayData.FindRef(Host);
			if (ExistingLayout == nullptr || !ExistingLayout->bAllowManualPlacement)
			{
				const FString Error = SetHost(Host, TEXT("Position"), TEXT("{\"X\": 10, \"Y\": 20}"));
				TestTrue(FString::Printf(TEXT("Refused without manual placement: '%s'"), *Error), Error.Contains(TEXT("bAllowManualPlacement")));
				TestEqual(TEXT("No error allowing manual placement"), SetHost(Host, TEXT("allow_manual_placement"), TEXT("true")), FString());
			}

			TestEqual(TEXT("No error setting Position"), SetHost(Host, TEXT("Position"), TEXT("{\"X\": 10, \"Y\": 20}")), FString());
			const UDisplayClusterConfigurationHostDisplayData* Layout = AssetCluster->HostDisplayData.FindRef(Host);
			TestTrue(TEXT("Position was set"), Layout && Layout->Position.Equals(FVector2D(10.0, 20.0)));
		});
	});

	Describe("SetComponentProperty", [this]()
	{
		It("sets a value of a component added in the asset in one undo step, and the stage's component follows", [this]()
		{
			UDisplayClusterICVFXCameraComponent* Template = GetCameraTemplate();
			if (Template == nullptr || GetStageCamera() == nullptr)
			{
				AddError(TEXT("Missing camera template or stage camera"));
				return;
			}

			const TArray<FString> Original = Template->CameraSettings.HiddenICVFXViewports.ItemNames;
			const TArray<FString> Expected = { TEXT("VP_0") };

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this]()
				{
					TestEqual(TEXT("No error"), SetComponent(UE::DisplayCluster::Script::PropertySettersTests::CameraName,
						TEXT("CameraSettings.HiddenICVFXViewports.ItemNames"), TEXT("[\"VP_0\"]")), FString());
				},
				[this, Template, &Original]()
				{
					UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
					TestEqual(TEXT("Undo reverts the template"), Template->CameraSettings.HiddenICVFXViewports.ItemNames, Original);
					TestTrue(TEXT("Undo reverts the stage camera"), StageCamera && StageCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Original);
				},
				[this, Template, &Expected]()
				{
					UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
					TestEqual(TEXT("The template changed"), Template->CameraSettings.HiddenICVFXViewports.ItemNames, Expected);
					TestTrue(TEXT("The stage camera followed"), StageCamera && StageCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Expected);

					// A construction script component is recorded through its actor (UActorComponent::Modify)
					TestTrue(TEXT("The transaction records the stage (Multi-User replicates its camera)"),
						DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(Stage));
				});
		});

		It("leaves a stage component's overridden value", [this]()
		{
			UDisplayClusterICVFXCameraComponent* Template = GetCameraTemplate();
			UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
			if (Template == nullptr || StageCamera == nullptr)
			{
				AddError(TEXT("Missing camera template or stage camera"));
				return;
			}

			const TArray<FString> Override = { TEXT("VP_1") };
			{
				FScopedTransaction Transaction(NSLOCTEXT("PropertySettersScriptSpec", "OverrideCamera", "Override on the stage camera"));
				StageCamera->Modify();
				StageCamera->CameraSettings.HiddenICVFXViewports.ItemNames = Override;
			}

			TestEqual(TEXT("No error"), SetComponent(UE::DisplayCluster::Script::PropertySettersTests::CameraName,
				TEXT("CameraSettings.HiddenICVFXViewports.ItemNames"), TEXT("[\"VP_0\"]")), FString());
			TestEqual(TEXT("The template changed"), Template->CameraSettings.HiddenICVFXViewports.ItemNames, TArray<FString>({ TEXT("VP_0") }));

			// Look the camera up again: the edit reruns the stage's construction script, which replaces it
			UDisplayClusterICVFXCameraComponent* RebuiltCamera = GetStageCamera();
			TestTrue(TEXT("The stage camera keeps its override"), RebuiltCamera && RebuiltCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Override);
		});

		It("sets a value of an editable native component", [this]()
		{
			ADisplayClusterRootActor* DefaultActor = Blueprint && Blueprint->GeneratedClass ? Cast<ADisplayClusterRootActor>(Blueprint->GeneratedClass->GetDefaultObject(false)) : nullptr;
			UDisplayClusterCameraComponent* Template = DefaultActor ? DefaultActor->GetDefaultCamera() : nullptr;
			if (Template == nullptr || Stage->GetDefaultCamera() == nullptr)
			{
				AddError(TEXT("Missing the asset's or the stage's default view point"));
				return;
			}

			const float NewDistance = Template->GetInterpupillaryDistance() == 0.5f ? 0.25f : 0.5f;
			TestEqual(TEXT("No error"), SetComponent(TEXT("DefaultViewPoint"), TEXT("InterpupillaryDistance"), FString::SanitizeFloat(NewDistance)), FString());
			TestEqual(TEXT("The template changed"), Template->GetInterpupillaryDistance(), NewDistance);
			TestEqual(TEXT("The stage's default view point followed"), Stage->GetDefaultCamera()->GetInterpupillaryDistance(), NewDistance);
		});
	});

	Describe("Stage setters", [this]()
	{
		It("set a stage's viewport in one undo step as an override that the asset's edits leave", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr || StageViewport == nullptr)
			{
				AddError(TEXT("Missing asset or stage viewport VP_0"));
				return;
			}

			const float Original = AssetViewport->RenderSettings.BufferRatio;
			const float NewRatio = Original == 0.5f ? 0.25f : 0.5f;
			Blueprint->GetOutermost()->SetDirtyFlag(false);

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this, NewRatio]()
				{
					TestEqual(TEXT("No error"), CallStageSetter(TEXT("SetStageViewportProperty"), Stage, TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), FString::SanitizeFloat(NewRatio)), FString());
				},
				[this, StageViewport, Original]()
				{
					TestEqual(TEXT("Undo reverts the stage"), StageViewport->RenderSettings.BufferRatio, Original);
				},
				[this, AssetViewport, StageViewport, Original, NewRatio]()
				{
					TestEqual(TEXT("The stage changed"), StageViewport->RenderSettings.BufferRatio, NewRatio);
					TestEqual(TEXT("The asset is unchanged"), AssetViewport->RenderSettings.BufferRatio, Original);
					TestTrue(TEXT("The transaction records the stage viewport (Multi-User replicates it)"),
						DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(StageViewport));
				});

			TestFalse(TEXT("The asset isn't dirty"), Blueprint->GetOutermost()->IsDirty());

			const FString OverridePath = TEXT("Cluster.Nodes.Node_0.Viewports.VP_0.RenderSettings.BufferRatio");
			TestTrue(TEXT("The stage lists the override"), Subsystem->GetStageConfigOverrides(Stage).Contains(OverridePath));

			TestEqual(TEXT("No error setting the asset"), SetViewport(TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), TEXT("0.75")), FString());
			TestEqual(TEXT("The stage keeps its value"), StageViewport->RenderSettings.BufferRatio, NewRatio);

			Subsystem->ResetStageConfigToAsset(Stage, { OverridePath });
			TestEqual(TEXT("Reset gives the stage the asset's value"), StageViewport->RenderSettings.BufferRatio, 0.75f);
		});

		It("set a stage's config value and a BlueprintReadOnly node value", [this]()
		{
			UDisplayClusterConfigurationData* StageConfig = GetStageConfig();
			UDisplayClusterConfigurationClusterNode* StageNode = FindNode(StageConfig, TEXT("Node_0"));
			if (StageConfig == nullptr || StageNode == nullptr)
			{
				AddError(TEXT("Missing stage config or Node_0"));
				return;
			}

			const bool bInnerFrustums = !StageConfig->StageSettings.bEnableInnerFrustums;
			TestEqual(TEXT("No error setting the config"), CallStageSetter(TEXT("SetStageConfigProperty"), Stage, FString(),
				TEXT("stage_settings.enable_inner_frustums"), bInnerFrustums ? TEXT("true") : TEXT("false")), FString());
			TestEqual(TEXT("The config value was set"), StageConfig->StageSettings.bEnableInnerFrustums, bInnerFrustums);

			const bool bHeadless = !StageNode->bRenderHeadless;
			TestEqual(TEXT("No error setting the node"), CallStageSetter(TEXT("SetStageNodeProperty"), Stage, TEXT("Node_0"),
				TEXT("render_headless"), bHeadless ? TEXT("true") : TEXT("false")), FString());
			TestEqual(TEXT("The node value was set"), StageNode->bRenderHeadless, bHeadless);

			UDisplayClusterConfigurationClusterNode* AssetNode = FindNode(GetAssetConfig(), TEXT("Node_0"));
			TestTrue(TEXT("The asset's node is unchanged"), AssetNode && AssetNode->bRenderHeadless != bHeadless);
		});

		It("set a stage's camera in one undo step, and the value lasts through its construction script", [this]()
		{
			UDisplayClusterICVFXCameraComponent* Template = GetCameraTemplate();
			if (Template == nullptr || GetStageCamera() == nullptr)
			{
				AddError(TEXT("Missing camera template or stage camera"));
				return;
			}

			const TArray<FString> Original = Template->CameraSettings.HiddenICVFXViewports.ItemNames;
			const TArray<FString> Expected = { TEXT("VP_1") };

			// Look the camera up after each step: an edit reruns the stage's construction script, which replaces it
			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[this]()
				{
					TestEqual(TEXT("No error"), CallStageSetter(TEXT("SetStageComponentProperty"), Stage, UE::DisplayCluster::Script::PropertySettersTests::CameraName,
						TEXT("CameraSettings.HiddenICVFXViewports.ItemNames"), TEXT("[\"VP_1\"]")), FString());
				},
				[this, &Original]()
				{
					UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
					TestTrue(TEXT("Undo reverts the stage camera"), StageCamera && StageCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Original);
				},
				[this, Template, &Original, &Expected]()
				{
					UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
					TestTrue(TEXT("The stage camera changed"), StageCamera && StageCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Expected);
					TestEqual(TEXT("The template is unchanged"), Template->CameraSettings.HiddenICVFXViewports.ItemNames, Original);
					TestTrue(TEXT("The transaction records the stage (Multi-User replicates its camera)"),
						DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(Stage));
				});

			// Protected in ADisplayClusterRootActor, public in AActor
			static_cast<AActor*>(Stage)->RerunConstructionScripts();
			UDisplayClusterICVFXCameraComponent* RebuiltCamera = GetStageCamera();
			TestTrue(TEXT("The value lasts through the construction script"), RebuiltCamera && RebuiltCamera->CameraSettings.HiddenICVFXViewports.ItemNames == Expected);
		});

		It("keep a stage camera's edit after the asset's depth of field gain changes", [this]()
		{
			const TCHAR* const CameraName = UE::DisplayCluster::Script::PropertySettersTests::CameraName;
			if (GetCameraTemplate() == nullptr || GetStageCamera() == nullptr)
			{
				AddError(TEXT("Missing camera template or stage camera"));
				return;
			}

			// The template's PostEditChange must not give it a dynamic LUT, which would make the stage drop its CameraSettings edits
			TestEqual(TEXT("No error setting the asset's gain"), SetComponent(CameraName, TEXT("CameraSettings.CameraDepthOfField.DepthOfFieldGain"), TEXT("0.5")), FString());
			TestEqual(TEXT("No error setting the stage's buffer ratio"), CallStageSetter(TEXT("SetStageComponentProperty"), Stage, CameraName,
				TEXT("CameraSettings.BufferRatio"), TEXT("0.5")), FString());

			static_cast<AActor*>(Stage)->RerunConstructionScripts();
			UDisplayClusterICVFXCameraComponent* RebuiltCamera = GetStageCamera();
			TestTrue(TEXT("The stage's buffer ratio lasts through the construction script"), RebuiltCamera && FMath::IsNearlyEqual(RebuiltCamera->CameraSettings.BufferRatio, 0.5f));
		});

		It("are callable from Python with json.dumps values", [this]()
		{
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(GetStageConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (StageViewport == nullptr)
			{
				AddError(TEXT("Missing stage viewport VP_0"));
				return;
			}

			const FString Expression = FString::Printf(
				TEXT("__import__('unreal').get_editor_subsystem(__import__('unreal').DisplayClusterConfiguratorEditorSubsystem).set_stage_viewport_property(")
				TEXT("__import__('unreal').find_object(None, '%s'), 'VP_0', 'render_settings.buffer_ratio', __import__('json').dumps(0.25))"),
				*Stage->GetPathName());

			FString Result;
			bool bPythonAvailable = false;
			const bool bSucceeded = DisplayClusterScriptTestUtils::EvaluatePython(Expression, Result, bPythonAvailable);
			if (!bPythonAvailable)
			{
				AddWarning(TEXT("Python isn't available; skipped the Python call"));
				return;
			}

			if (TestTrue(TEXT("The Python call ran"), bSucceeded))
			{
				TestEqual(TEXT("The value was set"), StageViewport->RenderSettings.BufferRatio, 0.25f);
			}
		});

		It("raise without changing anything or recording a transaction", [this]()
		{
			UDisplayClusterConfigurationData* StageConfig = GetStageConfig();
			UDisplayClusterConfigurationViewport* StageViewport = FindViewport(StageConfig, TEXT("Node_0"), TEXT("VP_0"));
			UDisplayClusterICVFXCameraComponent* StageCamera = GetStageCamera();
			if (StageConfig == nullptr || StageConfig->Cluster == nullptr || StageViewport == nullptr || StageCamera == nullptr)
			{
				AddError(TEXT("Missing stage config, VP_0 or stage camera"));
				return;
			}

			const FString OriginalSyncType = StageConfig->Cluster->Sync.RenderSyncPolicy.Type;
			const int32 OriginalRenderOrder = StageCamera->CameraSettings.RenderSettings.RenderOrder;
			const int32 NumTransactions = DisplayClusterScriptTestUtils::GetNumUndoableTransactions();

			const TCHAR* const Setters[] = { TEXT("SetStageConfigProperty"), TEXT("SetStageNodeProperty"), TEXT("SetStageViewportProperty"), TEXT("SetStageComponentProperty") };
			for (const TCHAR* Setter : Setters)
			{
				const FString Error = CallStageSetter(Setter, nullptr, TEXT("Node_0"), TEXT("WindowRect"), TEXT("{}"));
				TestTrue(FString::Printf(TEXT("%s raises for a null RootActor: '%s'"), Setter, *Error), Error.Contains(TEXT("RootActor is null")));
			}

			struct FRaiseCase
			{
				const TCHAR* What;
				const TCHAR* Function;
				const TCHAR* Id;
				const TCHAR* Path;
				FString Value;
				const TCHAR* ExpectedText;
			};

			const TCHAR* const CameraName = UE::DisplayCluster::Script::PropertySettersTests::CameraName;
			const FRaiseCase Cases[] = {
				{ TEXT("an EditDefaultsOnly value (names the asset setter)"), TEXT("SetStageConfigProperty"), TEXT(""), TEXT("Cluster.Sync.RenderSyncPolicy.Type"), TEXT("\"none\""), TEXT("use SetConfigProperty") },
				{ TEXT("Cluster.Nodes"), TEXT("SetStageConfigProperty"), TEXT(""), TEXT("Cluster.Nodes"), TEXT("{}"), TEXT("AddClusterNode") },
				{ TEXT("a viewport's media"), TEXT("SetStageViewportProperty"), TEXT("VP_0"), TEXT("RenderSettings.Media"), TEXT("{}"), TEXT("SetViewportProperty") },
				{ TEXT("a camera's render order"), TEXT("SetStageComponentProperty"), CameraName, TEXT("CameraSettings.RenderSettings.RenderOrder"), FString::FromInt(OriginalRenderOrder + 1), TEXT("set_inner_frustum_priority") },
				{ TEXT("a camera's render order in a struct written whole"), TEXT("SetStageComponentProperty"), CameraName, TEXT("CameraSettings"),
					FString::Printf(TEXT("{\"RenderSettings\": {\"RenderOrder\": %d}}"), OriginalRenderOrder + 1), TEXT("would change RenderOrder") },
				{ TEXT("a camera's computed overscan ratio"), TEXT("SetStageComponentProperty"), CameraName, TEXT("CameraSettings.CustomFrustum.OverscanPixelsIncrease"), TEXT("0.5"),
					TEXT("BlueprintReadOnly and not editable") },
				{ TEXT("an EditDefaultsOnly component value"), TEXT("SetStageComponentProperty"), CameraName, TEXT("bReplicates"), TEXT("true"), TEXT("use SetComponentProperty") },
				{ TEXT("a script-only value of a rebuilt component"), TEXT("SetStageComponentProperty"), CameraName, TEXT("CameraSettings.Chromakey.ChromakeyRenderTexture.ChromakeySizeMult"),
					TEXT("0.5"), TEXT("construction script that rebuilds the component drops it") },
				{ TEXT("a script-only value of a rebuilt component in a struct written whole"), TEXT("SetStageComponentProperty"), CameraName,
					TEXT("CameraSettings.Chromakey.ChromakeyRenderTexture"), TEXT("{\"ChromakeySizeMult\": 0.5}"), TEXT("would change ChromakeySizeMult") },
				{ TEXT("an unknown component (lists the components)"), TEXT("SetStageComponentProperty"), TEXT("Nope"), TEXT("CameraSettings"), TEXT("{}"), CameraName },
				{ TEXT("an unknown viewport"), TEXT("SetStageViewportProperty"), TEXT("VP_9"), TEXT("Region"), TEXT("{}"), TEXT("no viewport 'VP_9'") },
			};

			for (const FRaiseCase& Case : Cases)
			{
				const FString Error = CallStageSetter(Case.Function, Stage, Case.Id, Case.Path, Case.Value);
				TestTrue(FString::Printf(TEXT("%s raises for %s: '%s' contains '%s'"), Case.Function, Case.What, *Error, Case.ExpectedText), Error.Contains(Case.ExpectedText));
			}

			UDisplayClusterICVFXCameraComponent* CameraAfter = GetStageCamera();
			TestEqual(TEXT("The sync policy is unchanged"), StageConfig->Cluster->Sync.RenderSyncPolicy.Type, OriginalSyncType);
			TestTrue(TEXT("The render order is unchanged"), CameraAfter && CameraAfter->CameraSettings.RenderSettings.RenderOrder == OriginalRenderOrder);
			TestEqual(TEXT("No transaction was recorded"), DisplayClusterScriptTestUtils::GetNumUndoableTransactions(), NumTransactions);
		});
	});

	Describe("All setters", [this]()
	{
		It("record no transaction when the value doesn't change", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr)
			{
				AddError(TEXT("Missing asset viewport VP_0"));
				return;
			}

			const int32 NumTransactions = DisplayClusterScriptTestUtils::GetNumUndoableTransactions();
			TestEqual(TEXT("No error"), SetViewport(TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), FString::SanitizeFloat(AssetViewport->RenderSettings.BufferRatio)), FString());
			TestEqual(TEXT("No transaction was recorded"), DisplayClusterScriptTestUtils::GetNumUndoableTransactions(), NumTransactions);
		});

		It("are callable from Python with json.dumps values", [this]()
		{
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(GetAssetConfig(), TEXT("Node_0"), TEXT("VP_0"));
			if (AssetViewport == nullptr)
			{
				AddError(TEXT("Missing asset viewport VP_0"));
				return;
			}

			const FString Expression = FString::Printf(
				TEXT("__import__('unreal').get_editor_subsystem(__import__('unreal').DisplayClusterConfiguratorEditorSubsystem).set_viewport_property(")
				TEXT("__import__('unreal').load_object(None, '%s'), 'VP_0', 'render_settings.buffer_ratio', __import__('json').dumps(0.25))"),
				*Blueprint->GetPathName());

			FString Result;
			bool bPythonAvailable = false;
			const bool bSucceeded = DisplayClusterScriptTestUtils::EvaluatePython(Expression, Result, bPythonAvailable);
			if (!bPythonAvailable)
			{
				AddWarning(TEXT("Python isn't available; skipped the Python call"));
				return;
			}

			if (TestTrue(TEXT("The Python call ran"), bSucceeded))
			{
				TestEqual(TEXT("The value was set"), AssetViewport->RenderSettings.BufferRatio, 0.25f);
			}
		});

		It("raise without changing anything or recording a transaction", [this]()
		{
			UDisplayClusterConfigurationData* AssetConfig = GetAssetConfig();
			UDisplayClusterConfigurationClusterNode* AssetNode = FindNode(AssetConfig, TEXT("Node_0"));
			UDisplayClusterConfigurationViewport* AssetViewport = FindViewport(AssetConfig, TEXT("Node_0"), TEXT("VP_0"));
			UDisplayClusterICVFXCameraComponent* CameraTemplate = GetCameraTemplate();
			if (AssetConfig == nullptr || AssetConfig->Cluster == nullptr || AssetNode == nullptr || AssetViewport == nullptr || CameraTemplate == nullptr)
			{
				AddError(TEXT("Missing asset config, Node_0, VP_0 or camera template"));
				return;
			}

			// The converter logs its own errors for some of the values below
			AddExpectedError(TEXT("JsonValueToUProperty"), EAutomationExpectedErrorFlags::Contains, -1, false);
			AddExpectedError(TEXT("Json Value of type"), EAutomationExpectedErrorFlags::Contains, -1, false);

			const FDisplayClusterConfigurationRectangle OriginalWindow = AssetNode->WindowRect;
			const FString OriginalHost = AssetNode->Host;
			const FString OriginalPrimary = AssetConfig->Cluster->PrimaryNode.Id;
			const FString OriginalVersion = AssetConfig->Info.Version;
			const float OriginalRatio = AssetViewport->RenderSettings.BufferRatio;
			const float OriginalOverscanIncrease = CameraTemplate->CameraSettings.CustomFrustum.OverscanPixelsIncrease;
			const int32 NumTransactions = DisplayClusterScriptTestUtils::GetNumUndoableTransactions();

			const TCHAR* const Setters[] = { TEXT("SetConfigProperty"), TEXT("SetNodeProperty"), TEXT("SetViewportProperty"), TEXT("SetHostProperty"), TEXT("SetComponentProperty") };
			for (const TCHAR* Setter : Setters)
			{
				const FString Error = CallSetter(Setter, nullptr, TEXT("Node_0"), TEXT("WindowRect"), TEXT("{}"));
				TestTrue(FString::Printf(TEXT("%s raises for a null Blueprint: '%s'"), Setter, *Error), Error.Contains(TEXT("Blueprint is null")));
			}

			struct FRaiseCase
			{
				const TCHAR* What;
				const TCHAR* Function;
				const TCHAR* Id;
				const TCHAR* Path;
				const TCHAR* Value;
				const TCHAR* ExpectedText;
			};

			const FRaiseCase Cases[] = {
				{ TEXT("unknown node"), TEXT("SetNodeProperty"), TEXT("Node_9"), TEXT("WindowRect"), TEXT("{}"), TEXT("no cluster node 'Node_9'") },
				{ TEXT("unknown viewport"), TEXT("SetViewportProperty"), TEXT("VP_9"), TEXT("Region"), TEXT("{}"), TEXT("no viewport 'VP_9'") },
				{ TEXT("unknown host"), TEXT("SetHostProperty"), TEXT("10.9.9.9"), TEXT("Color"), TEXT("{}"), TEXT("'10.9.9.9'") },
				{ TEXT("unknown component (lists the components)"), TEXT("SetComponentProperty"), TEXT("Nope"), TEXT("CameraSettings"), TEXT("{}"), UE::DisplayCluster::Script::PropertySettersTests::CameraName },
				{ TEXT("unknown property"), TEXT("SetConfigProperty"), TEXT(""), TEXT("StageSettings.Nope"), TEXT("true"), TEXT("'Nope' is not a property") },
				{ TEXT("transient property"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Scene"), TEXT("{}"), TEXT("transient") },
				{ TEXT("index out of range"), TEXT("SetViewportProperty"), TEXT("VP_0"), TEXT("ViewportRemap.RemapRegions[5]"), TEXT("{}"), TEXT("not an index") },
				{ TEXT("Cluster.Nodes"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.Nodes"), TEXT("{}"), TEXT("AddClusterNode") },
				{ TEXT("a node through Cluster.Nodes"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.Nodes.Node_0"), TEXT("{}"), TEXT("AddClusterNode") },
				{ TEXT("Cluster.HostDisplayData"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.HostDisplayData"), TEXT("{}"), TEXT("SetHostProperty") },
				{ TEXT("PrimaryNode.Id"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.PrimaryNode.Id"), TEXT("\"Node_1\""), TEXT("SetPrimaryNode") },
				{ TEXT("PrimaryNode with an Id"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.PrimaryNode"), TEXT("{\"Id\": \"Node_1\"}"), TEXT("SetPrimaryNode") },
				{ TEXT("a node's Host"), TEXT("SetNodeProperty"), TEXT("Node_0"), TEXT("Host"), TEXT("\"10.0.0.2\""), TEXT("SetClusterNodeHost") },
				{ TEXT("a node's Host through the config"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Cluster.Nodes.Node_0.Host"), TEXT("\"10.0.0.2\""), TEXT("SetClusterNodeHost") },
				{ TEXT("a node's Viewports"), TEXT("SetNodeProperty"), TEXT("Node_0"), TEXT("Viewports"), TEXT("{}"), TEXT("AddViewport") },
				{ TEXT("read-only property"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Info.Version"), TEXT("\"9.99\""), TEXT("read-only") },
				{ TEXT("read-only field in a struct's text form"), TEXT("SetConfigProperty"), TEXT(""), TEXT("Info"), TEXT("\"(Version=\\\"9.99\\\")\""),
					TEXT("would change Version, which is read-only (VisibleAnywhere or EditConst)") },
				{ TEXT("PythonReadOnly property"), TEXT("SetConfigProperty"), TEXT(""), TEXT("ImportedPath"), TEXT("\"x\""), TEXT("is read-only (PythonReadOnly)") },
				{ TEXT("JSON key naming a field hidden from scripts"), TEXT("SetViewportProperty"), TEXT("VP_0"), TEXT("RenderSettings.UpscalerSettings"),
					TEXT("{\"ParameterOverrideGuids\": []}"), TEXT("'RenderSettings.UpscalerSettings.ParameterOverrideGuids' is not a field") },
				{ TEXT("BlueprintReadOnly output"), TEXT("SetComponentProperty"), UE::DisplayCluster::Script::PropertySettersTests::CameraName,
					TEXT("CameraSettings.CustomFrustum.OverscanPixelsIncrease"), TEXT("0.5"), TEXT("BlueprintReadOnly and not editable") },
				{ TEXT("BlueprintReadOnly output in a struct written whole"), TEXT("SetComponentProperty"), UE::DisplayCluster::Script::PropertySettersTests::CameraName,
					TEXT("CameraSettings.CustomFrustum"), TEXT("{\"OverscanPixelsIncrease\": 0.5}"), TEXT("would change OverscanPixelsIncrease") },
				{ TEXT("invalid JSON"), TEXT("SetConfigProperty"), TEXT(""), TEXT("StageSettings.bEnableInnerFrustums"), TEXT("tru"), TEXT("not valid JSON") },
				{ TEXT("two JSON values"), TEXT("SetConfigProperty"), TEXT(""), TEXT("StageSettings.bEnableInnerFrustums"), TEXT("true, false"), TEXT("one JSON value") },
				{ TEXT("empty value"), TEXT("SetConfigProperty"), TEXT(""), TEXT("StageSettings.bEnableInnerFrustums"), TEXT(""), TEXT("one JSON value") },
				{ TEXT("type mismatch"), TEXT("SetNodeProperty"), TEXT("Node_0"), TEXT("WindowRect.X"), TEXT("{\"a\": 1}"), TEXT("WindowRect.X") },
				{ TEXT("unknown JSON key"), TEXT("SetNodeProperty"), TEXT("Node_0"), TEXT("WindowRect"), TEXT("{\"X\": 1, \"Nope\": 2}"), TEXT("'WindowRect.Nope' is not a field") },
				{ TEXT("value out of range"), TEXT("SetViewportProperty"), TEXT("VP_0"), TEXT("RenderSettings.BufferRatio"), TEXT("100"), TEXT("out of range") },
			};

			for (const FRaiseCase& Case : Cases)
			{
				const FString Error = CallSetter(Case.Function, Blueprint, Case.Id, Case.Path, Case.Value);
				TestTrue(FString::Printf(TEXT("%s raises for %s: '%s' contains '%s'"), Case.Function, Case.What, *Error, Case.ExpectedText), Error.Contains(Case.ExpectedText));
			}

			TestTrue(TEXT("WindowRect is unchanged"), AssetNode->WindowRect.X == OriginalWindow.X && AssetNode->WindowRect.W == OriginalWindow.W);
			TestEqual(TEXT("Host is unchanged"), AssetNode->Host, OriginalHost);
			TestEqual(TEXT("The primary node is unchanged"), AssetConfig->Cluster->PrimaryNode.Id, OriginalPrimary);
			TestEqual(TEXT("Info.Version is unchanged"), AssetConfig->Info.Version, OriginalVersion);
			TestEqual(TEXT("BufferRatio is unchanged"), AssetViewport->RenderSettings.BufferRatio, OriginalRatio);
			TestEqual(TEXT("OverscanPixelsIncrease is unchanged"), CameraTemplate->CameraSettings.CustomFrustum.OverscanPixelsIncrease, OriginalOverscanIncrease);
			TestEqual(TEXT("No transaction was recorded"), DisplayClusterScriptTestUtils::GetNumUndoableTransactions(), NumTransactions);
		});
	});

	// Per setter, one property of each kind: BlueprintReadOnly and editable, script-only, Python-only, set by its own function, not editable
	Describe("Property kinds", [this]()
	{
		using namespace UE::DisplayCluster::Script::PropertySettersTests;

		Describe("SetConfigProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				TestEqual(TEXT("No error adding an element"), SetConfig(TEXT("StageSettings.PerViewportColorGrading"), TEXT("[{}]")), FString());
				ExpectAssetSetterSets(
					[this]()
					{
						return SetConfig(TEXT("StageSettings.PerViewportColorGrading[0].ApplyPostProcessToObjects"), TEXT("[\"VP_0\"]"));
					},
					ReadConfig(false, &ReadViewportGradingTargets), ReadConfig(true, &ReadViewportGradingTargets), TEXT("VP_0"));
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetConfig(TEXT("Cluster.PrimaryNode.Id"), TEXT("\"Node_1\""));
					},
					TEXT("can't be set by path; use SetPrimaryNode"), ReadConfig(false, &ReadPrimaryNodeId), ReadConfig(true, &ReadPrimaryNodeId));
			});

			It("sets a script-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadConfig(false, &ReadClusterBufferRatioMult);
				const FString Expected = ReadAsset() == TEXT("1.5") ? TEXT("0.5") : TEXT("1.5");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetConfig(TEXT("RenderFrameSettings.ClusterBufferRatioMult"), Expected);
					},
					ReadAsset, ReadConfig(true, &ReadClusterBufferRatioMult), Expected);
			});
		});

		Describe("SetNodeProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadNode(false, &ReadFullscreen);
				const FString Expected = ReadAsset() == TEXT("true") ? TEXT("false") : TEXT("true");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetNode(TEXT("Node_0"), TEXT("bIsFullscreen"), Expected);
					},
					ReadAsset, ReadNode(true, &ReadFullscreen), Expected);
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetNode(TEXT("Node_0"), TEXT("Host"), TEXT("\"10.0.0.9\""));
					},
					TEXT("can't be set by path; use SetClusterNodeHost or RenameHost"), ReadNode(false, &ReadHost), ReadNode(true, &ReadHost));
			});
		});

		Describe("SetViewportProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				ExpectAssetSetterSets(
					[this]()
					{
						return SetViewport(TEXT("VP_0"), TEXT("ProjectionPolicy.Parameters.SetterTest"), TEXT("\"1\""));
					},
					ReadViewport(false, &ReadSetterTestParameter), ReadViewport(true, &ReadSetterTestParameter), TEXT("1"));
			});

			It("sets a Python-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadViewport(false, &ReadRenderTargetRatio);
				const FString Expected = ReadAsset() == TEXT("0.5") ? TEXT("0.25") : TEXT("0.5");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetViewport(TEXT("VP_0"), TEXT("RenderSettings.RenderTargetRatio"), Expected);
					},
					ReadAsset, ReadViewport(true, &ReadRenderTargetRatio), Expected);
			});

			It("sets a Python-only field named in a JSON object, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadViewport(false, &ReadPostprocessStartEnabled);
				const FString Expected = ReadAsset() == TEXT("true") ? TEXT("false") : TEXT("true");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetViewport(TEXT("VP_0"), TEXT("RenderSettings.CustomPostprocess"), FString::Printf(TEXT("{\"Start\": {\"bIsEnabled\": %s}}"), *Expected));
					},
					ReadAsset, ReadViewport(true, &ReadPostprocessStartEnabled), Expected);
			});

			It("refuses a value hidden from scripts and the details panel, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetViewport(TEXT("VP_0"), TEXT("RenderSettings.UpscalerSettings.ParameterOverrideGuids"), TEXT("[]"));
					},
					TEXT("is neither editable nor visible to scripts"), ReadViewport(false, &ReadNumParameterOverrides), ReadViewport(true, &ReadNumParameterOverrides));
			});
		});

		Describe("SetHostProperty", [this]()
		{
			It("sets a Python-only value, creating the layout, and undo reverts it", [this]()
			{
				UDisplayClusterConfigurationCluster* AssetCluster = GetAssetConfig() ? GetAssetConfig()->Cluster.Get() : nullptr;
				const FString Host = GetTestHost();
				if (AssetCluster == nullptr || Host.IsEmpty())
				{
					AddError(TEXT("Missing asset cluster or host of Node_0"));
					return;
				}

				const UDisplayClusterConfigurationHostDisplayData* ExistingLayout = AssetCluster->HostDisplayData.FindRef(Host);
				const bool bOriginal = ExistingLayout ? ExistingLayout->bIsVisible : GetDefault<UDisplayClusterConfigurationHostDisplayData>()->bIsVisible;

				DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
					[this, &Host, bOriginal]()
					{
						TestEqual(TEXT("No error"), SetHost(Host, TEXT("bIsVisible"), LexToString(!bOriginal)), FString());
					},
					[this, AssetCluster, &Host, bOriginal]()
					{
						// Undo also removes a layout this call created
						const UDisplayClusterConfigurationHostDisplayData* Layout = AssetCluster->HostDisplayData.FindRef(Host);
						TestTrue(TEXT("Undo reverts the layout"), Layout == nullptr || Layout->bIsVisible == bOriginal);
					},
					[this, AssetCluster, &Host, bOriginal]()
					{
						const UDisplayClusterConfigurationHostDisplayData* Layout = AssetCluster->HostDisplayData.FindRef(Host);
						TestTrue(TEXT("The layout exists"), Layout != nullptr);
						TestTrue(TEXT("The value was set"), Layout && Layout->bIsVisible == !bOriginal);
					});
			});
		});

		Describe("SetComponentProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				TestEqual(TEXT("No error adding an element"), SetComponent(CameraName, TEXT("CameraSettings.PerNodeColorGrading"), TEXT("[{}]")), FString());
				ExpectAssetSetterSets(
					[this]()
					{
						return SetComponent(CameraName, TEXT("CameraSettings.PerNodeColorGrading[0].ApplyPostProcessToObjects"), TEXT("[\"Node_0\"]"));
					},
					ReadCamera(false, &ReadNodeGradingTargets), ReadCamera(true, &ReadNodeGradingTargets), TEXT("Node_0"));
			});

			It("sets a script-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadCamera(false, &ReadChromakeySizeMult);
				const FString Expected = ReadAsset() == TEXT("0.5") ? TEXT("0.25") : TEXT("0.5");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetComponent(CameraName, TEXT("CameraSettings.Chromakey.ChromakeyRenderTexture.ChromakeySizeMult"), Expected);
					},
					ReadAsset, ReadCamera(true, &ReadChromakeySizeMult), Expected);
			});

			It("sets a Python-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadAsset = ReadCamera(false, &ReadCameraPostprocessStartEnabled);
				const FString Expected = ReadAsset() == TEXT("true") ? TEXT("false") : TEXT("true");
				ExpectAssetSetterSets(
					[this, Expected]()
					{
						return SetComponent(CameraName, TEXT("CameraSettings.RenderSettings.CustomPostprocess.Start.bIsEnabled"), Expected);
					},
					ReadAsset, ReadCamera(true, &ReadCameraPostprocessStartEnabled), Expected);
			});
		});

		Describe("SetStageConfigProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				TestEqual(TEXT("No error adding an element"), SetStageConfig(TEXT("StageSettings.PerViewportColorGrading"), TEXT("[{}]")), FString());
				ExpectStageSetterSets(
					[this]()
					{
						return SetStageConfig(TEXT("StageSettings.PerViewportColorGrading[0].ApplyPostProcessToObjects"), TEXT("[\"VP_0\"]"));
					},
					ReadConfig(false, &ReadViewportGradingTargets), ReadConfig(true, &ReadViewportGradingTargets), TEXT("VP_0"));
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageConfig(TEXT("Cluster.PrimaryNode.Id"), TEXT("\"Node_1\""));
					},
					TEXT("can't be set on a stage; use SetPrimaryNode on its asset"), ReadConfig(false, &ReadPrimaryNodeId), ReadConfig(true, &ReadPrimaryNodeId));
			});

			It("sets a script-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadStage = ReadConfig(true, &ReadClusterBufferRatioMult);
				const FString Expected = ReadStage() == TEXT("1.5") ? TEXT("0.5") : TEXT("1.5");
				ExpectStageSetterSets(
					[this, Expected]()
					{
						return SetStageConfig(TEXT("RenderFrameSettings.ClusterBufferRatioMult"), Expected);
					},
					ReadConfig(false, &ReadClusterBufferRatioMult), ReadStage, Expected);
			});
		});

		Describe("SetStageNodeProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				const FReadValue ReadStage = ReadNode(true, &ReadFullscreen);
				const FString Expected = ReadStage() == TEXT("true") ? TEXT("false") : TEXT("true");
				ExpectStageSetterSets(
					[this, Expected]()
					{
						return SetStageNode(TEXT("Node_0"), TEXT("bIsFullscreen"), Expected);
					},
					ReadNode(false, &ReadFullscreen), ReadStage, Expected);
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageNode(TEXT("Node_0"), TEXT("Host"), TEXT("\"10.0.0.9\""));
					},
					TEXT("can't be set on a stage; use SetClusterNodeHost or RenameHost on its asset"), ReadNode(false, &ReadHost), ReadNode(true, &ReadHost));
			});
		});

		Describe("SetStageViewportProperty", [this]()
		{
			It("refuses a BlueprintReadOnly value that only the asset can edit, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageViewport(TEXT("VP_0"), TEXT("ProjectionPolicy.Parameters.SetterTest"), TEXT("\"1\""));
					},
					TEXT("can only be edited on the asset (EditDefaultsOnly); use SetViewportProperty"),
					ReadViewport(false, &ReadSetterTestParameter), ReadViewport(true, &ReadSetterTestParameter));
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageViewport(TEXT("VP_0"), TEXT("RenderSettings.Media.bEnable"), TEXT("true"));
					},
					TEXT("whose construction script sets it again; use SetViewportProperty on its asset"), ReadViewport(false, &ReadMediaEnabled), ReadViewport(true, &ReadMediaEnabled));
			});

			It("sets a Python-only value, and undo reverts it", [this]()
			{
				const FReadValue ReadStage = ReadViewport(true, &ReadRenderTargetRatio);
				const FString Expected = ReadStage() == TEXT("0.5") ? TEXT("0.25") : TEXT("0.5");
				ExpectStageSetterSets(
					[this, Expected]()
					{
						return SetStageViewport(TEXT("VP_0"), TEXT("RenderSettings.RenderTargetRatio"), Expected);
					},
					ReadViewport(false, &ReadRenderTargetRatio), ReadStage, Expected);
			});
		});

		Describe("SetStageComponentProperty", [this]()
		{
			It("sets a BlueprintReadOnly editable value, and undo reverts it", [this]()
			{
				TestEqual(TEXT("No error adding an element"), SetStageComponent(CameraName, TEXT("CameraSettings.PerNodeColorGrading"), TEXT("[{}]")), FString());
				ExpectStageSetterSets(
					[this]()
					{
						return SetStageComponent(CameraName, TEXT("CameraSettings.PerNodeColorGrading[0].ApplyPostProcessToObjects"), TEXT("[\"Node_0\"]"));
					},
					ReadCamera(false, &ReadNodeGradingTargets), ReadCamera(true, &ReadNodeGradingTargets), TEXT("Node_0"));
			});

			It("refuses a value that has its own function, and undo leaves it", [this]()
			{
				const FReadValue ReadStage = ReadCamera(true, &ReadRenderOrder);
				const FString NewOrder = FString::FromInt(FCString::Atoi(*ReadStage()) + 1);
				ExpectSetterRefuses(
					[this, NewOrder]()
					{
						return SetStageComponent(CameraName, TEXT("CameraSettings.RenderSettings.RenderOrder"), NewOrder);
					},
					TEXT("whose construction script sets it again; use DisplayClusterRootActor.set_inner_frustum_priority"), ReadCamera(false, &ReadRenderOrder), ReadStage);
			});

			It("refuses a script-only value that the construction script drops, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageComponent(CameraName, TEXT("CameraSettings.Chromakey.ChromakeyRenderTexture.ChromakeySizeMult"), TEXT("0.5"));
					},
					TEXT("construction script that rebuilds the component drops it; use SetComponentProperty"),
					ReadCamera(false, &ReadChromakeySizeMult), ReadCamera(true, &ReadChromakeySizeMult));
			});

			It("refuses a Python-only value that the construction script drops, and undo leaves it", [this]()
			{
				ExpectSetterRefuses(
					[this]()
					{
						return SetStageComponent(CameraName, TEXT("CameraSettings.RenderSettings.CustomPostprocess.Start.bIsEnabled"), TEXT("true"));
					},
					TEXT("CustomPostprocess isn't editable, so the construction script that rebuilds the component drops it; use SetComponentProperty"),
					ReadCamera(false, &ReadCameraPostprocessStartEnabled), ReadCamera(true, &ReadCameraPostprocessStartEnabled));
			});
		});
	});
}

#endif
