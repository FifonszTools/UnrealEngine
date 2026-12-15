// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Blueprints/DisplayClusterBlueprint.h"
#include "DisplayClusterConfigurationTypes.h"
#include "DisplayClusterConfiguratorEditorSubsystem.h"
#include "DisplayClusterLightCardEditorSubsystem.h"
#include "DisplayClusterRootActor.h"
#include "DisplayClusterScriptTestUtils.h"
#include "DisplayClusterTestUtils.h"
#include "Editor.h"
#include "Editor/EditorEngine.h"
#include "Engine/World.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/AutomationTest.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::DisplayCluster::Script::Tests
{
	/** Python names of every function of the two script subsystems. */
	const TCHAR* const ExpectedPythonFunctions =
		TEXT("{'DisplayClusterConfiguratorEditorSubsystem': '")
		TEXT("add_cluster_node remove_cluster_node rename_cluster_node duplicate_cluster_node ")
		TEXT("get_cluster_node_ids set_primary_node get_primary_node_id ")
		TEXT("add_viewport remove_viewport rename_viewport move_viewport get_viewport find_viewport ")
		TEXT("get_viewport_ids ")
		TEXT("get_hosts rename_host set_cluster_node_host remove_host get_host_display_data ")
		TEXT("set_config_property set_node_property set_viewport_property set_host_property set_component_property ")
		TEXT("set_stage_config_property set_stage_node_property set_stage_viewport_property set_stage_component_property ")
		TEXT("add_component rename_component remove_component ")
		TEXT("get_component_names ")
		TEXT("create_config_asset export_config export_config_to_string reimport_config validate_config ")
		TEXT("import_mpcdi get_mpcdi_regions ")
		TEXT("get_stage_config_overrides reset_stage_config_to_asset ")
		TEXT("get_upscaler_methods get_upscaler_parameter_overrides set_upscaler_parameter_override ")
		TEXT("configure_media_tiles initialize_media_objects configure_bloom_media ")
		TEXT("', 'DisplayClusterLightCardEditorSubsystem': '")
		TEXT("spawn_light_card spawn_chromakey_card add_light_card_to_stage remove_light_card_from_stage ")
		TEXT("get_light_card_type set_light_card_type ")
		TEXT("get_light_card_position set_light_card_position ")
		TEXT("world_location_to_light_card_position light_card_position_to_world_transform view_point_to_light_card_position ")
		TEXT("get_light_card_label_settings set_light_card_label_settings ")
		TEXT("create_light_card_template get_light_card_templates is_light_card_template_favorite set_light_card_template_favorite ")
		TEXT("get_light_card_editor_projection set_light_card_editor_projection render_stage_projection ")
		TEXT("'}");

	/** Python names of the new script types. */
	const TCHAR* const ExpectedPythonTypes =
		TEXT("('DisplayClusterConfiguratorEditorSubsystem', 'DisplayClusterLightCardEditorSubsystem', 'DisplayClusterLightCardTemplate', ")
		TEXT("'DisplayClusterStageActorTemplate', 'DisplayClusterConfigValidationMessage', 'DisplayClusterConfigValidationSeverity', ")
		TEXT("'DisplayClusterMPCDIImportOptions', 'DisplayClusterMPCDIRegion', 'DisplayClusterMediaTileTarget', 'DisplayClusterMediaTileSetup', ")
		TEXT("'DisplayClusterLightCardType', 'DisplayClusterLightCardEditorProjection', 'DisplayClusterLightCardLabelSettings')");

	/** How to call a script function that takes no object argument, which can't be checked with null arguments. */
	struct FNoObjectArgumentCase
	{
		/** Sets arguments on the zeroed parameters; may be null. */
		TFunction<void(DisplayClusterScriptTestUtils::FScriptCallParams&)> SetParams;

		bool bRaises = false;

		/** Text the error must contain when it raises; may be null. */
		const TCHAR* ErrorText = nullptr;
	};
}

BEGIN_DEFINE_SPEC(FFoundationScriptSpec, "DisplayCluster.Script.Foundation", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

	UDisplayClusterBlueprint* Blueprint = nullptr;
	UWorld* World = nullptr;

	/** Calls a subsystem function with zeroed arguments after SetParams, and checks whether it raises. A raise must name
	 *  the function, and contain ErrorText when given. */
	void ExpectCall(UObject* Subsystem, FName FunctionName, bool bExpectRaise, const TCHAR* ErrorText = nullptr,
		TFunction<void(DisplayClusterScriptTestUtils::FScriptCallParams&)> SetParams = nullptr);

	/** Calls every PythonCallable function of Subsystem: one in Cases as the case says, any other with zeroed arguments,
	 *  which must raise "<Argument> is null". A function with no object argument and no case fails the test. */
	void ExpectEveryFunctionChecked(UObject* Subsystem, const TMap<FName, UE::DisplayCluster::Script::Tests::FNoObjectArgumentCase>& Cases);

	/** Evaluates a Python expression that lists missing names, and checks the list is empty. Skips if Python isn't loaded. */
	void ExpectNothingMissingInPython(const TCHAR* What, const FString& Expression);

END_DEFINE_SPEC(FFoundationScriptSpec)

void FFoundationScriptSpec::ExpectCall(UObject* Subsystem, FName FunctionName, bool bExpectRaise, const TCHAR* ErrorText,
	TFunction<void(DisplayClusterScriptTestUtils::FScriptCallParams&)> SetParams)
{
	const FString Name = FunctionName.ToString();
	if (Subsystem == nullptr)
	{
		AddError(FString::Printf(TEXT("No subsystem to call %s on"), *Name));
		return;
	}

	DisplayClusterScriptTestUtils::FScriptCallParams Params(Subsystem, FunctionName);
	if (Params.GetFunction() == nullptr)
	{
		AddError(FString::Printf(TEXT("%s is not a UFunction of %s"), *Name, *Subsystem->GetClass()->GetName()));
		return;
	}

	if (SetParams)
	{
		SetParams(Params);
	}

	FString Error;
	const bool bRaised = DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error);
	if (!bExpectRaise)
	{
		TestFalse(FString::Printf(TEXT("%s doesn't raise (raised '%s')"), *Name, *Error), bRaised);
		return;
	}

	if (TestTrue(FString::Printf(TEXT("%s raises"), *Name), bRaised))
	{
		TestTrue(FString::Printf(TEXT("%s's error names it: '%s'"), *Name, *Error), Error.StartsWith(Name + TEXT(": ")));
		if (ErrorText)
		{
			TestTrue(FString::Printf(TEXT("%s's error contains '%s': '%s'"), *Name, ErrorText, *Error), Error.Contains(ErrorText));
		}
	}
}

void FFoundationScriptSpec::ExpectEveryFunctionChecked(UObject* Subsystem, const TMap<FName, UE::DisplayCluster::Script::Tests::FNoObjectArgumentCase>& Cases)
{
	using UE::DisplayCluster::Script::Tests::FNoObjectArgumentCase;

	if (Subsystem == nullptr)
	{
		AddError(TEXT("No subsystem to check the functions of"));
		return;
	}

	UClass* Class = Subsystem->GetClass();
	for (const TPair<FName, FNoObjectArgumentCase>& Case : Cases)
	{
		if (Class->FindFunctionByName(Case.Key, EIncludeSuperFlag::ExcludeSuper) == nullptr)
		{
			AddError(FString::Printf(TEXT("A case names %s, which isn't a function of %s"), *Case.Key.ToString(), *Class->GetName()));
		}
	}

	int32 NumFunctions = 0;
	for (TFieldIterator<UFunction> FunctionIt(Class, EFieldIteratorFlags::ExcludeSuper); FunctionIt; ++FunctionIt)
	{
		const UFunction* Function = *FunctionIt;
		if (!Function->HasMetaData(TEXT("PythonCallable")))
		{
			continue;
		}

		++NumFunctions;
		const FName FunctionName = Function->GetFName();
		if (const FNoObjectArgumentCase* Case = Cases.Find(FunctionName))
		{
			ExpectCall(Subsystem, FunctionName, Case->bRaises, Case->ErrorText, Case->SetParams);
			continue;
		}

		bool bHasObjectArgument = false;
		for (TFieldIterator<FProperty> ParamIt(Function); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
		{
			// TSubclassOf counts: FClassProperty is an FObjectPropertyBase
			if (!ParamIt->HasAnyPropertyFlags(CPF_ReturnParm) && CastField<FObjectPropertyBase>(*ParamIt) != nullptr)
			{
				bHasObjectArgument = true;
				break;
			}
		}

		if (bHasObjectArgument)
		{
			ExpectCall(Subsystem, FunctionName, true, TEXT(" is null"));
		}
		else
		{
			AddError(FString::Printf(TEXT("%s takes no object argument; give it a case in Foundation.spec.cpp"), *FunctionName.ToString()));
		}
	}

	TestTrue(FString::Printf(TEXT("%s has script functions"), *Class->GetName()), NumFunctions > 0);
}

void FFoundationScriptSpec::ExpectNothingMissingInPython(const TCHAR* What, const FString& Expression)
{
	FString Result;
	bool bPythonAvailable = false;
	const bool bSucceeded = DisplayClusterScriptTestUtils::EvaluatePython(Expression, Result, bPythonAvailable);
	if (!bPythonAvailable)
	{
		AddWarning(FString::Printf(TEXT("Python isn't available; skipped the check that %s"), What));
		return;
	}

	if (TestTrue(FString::Printf(TEXT("The Python check that %s ran"), What), bSucceeded))
	{
		TestEqual(FString::Printf(TEXT("Nothing is missing: %s"), What), Result, FString(TEXT("[]")));
	}
}

void FFoundationScriptSpec::Define()
{
	AfterEach([this]()
	{
		DisplayClusterScriptTestUtils::ResetTransactions();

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

	Describe("CallAndCaptureScriptError", [this]()
	{
		It("captures the message of RaiseScriptError", [this]()
		{
			UObject* KismetLibrary = UKismetSystemLibrary::StaticClass()->GetDefaultObject();
			DisplayClusterScriptTestUtils::FScriptCallParams Params(KismetLibrary, TEXT("RaiseScriptError"));
			Params.Set<FString>(TEXT("ErrorMessage"), TEXT("Foundation test error"));

			FString Error;
			TestTrue(TEXT("An error was raised"), DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error));
			TestEqual(TEXT("The raised message is captured"), Error, FString(TEXT("Foundation test error")));
		});

		It("reports no error for a call that doesn't raise", [this]()
		{
			UObject* KismetLibrary = UKismetSystemLibrary::StaticClass()->GetDefaultObject();
			DisplayClusterScriptTestUtils::FScriptCallParams Params(KismetLibrary, TEXT("IsValid"));

			FString Error;
			TestFalse(TEXT("No error was raised"), DisplayClusterScriptTestUtils::CallAndCaptureScriptError(Params, Error));
			TestTrue(TEXT("The message is empty"), Error.IsEmpty());

			const bool* ReturnValue = Params.Find<bool>(TEXT("ReturnValue"));
			if (ReturnValue == nullptr)
			{
				AddError(TEXT("IsValid has no return value"));
				return;
			}
			TestFalse(TEXT("The return value is written back"), *ReturnValue);
		});
	});

	Describe("Subsystem functions", [this]()
	{
		It("raise on null arguments from every Configurator subsystem function", [this]()
		{
			using UE::DisplayCluster::Script::Tests::FNoObjectArgumentCase;

			UDisplayClusterConfiguratorEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UDisplayClusterConfiguratorEditorSubsystem>() : nullptr;
			if (Subsystem == nullptr)
			{
				AddError(TEXT("The Configurator editor subsystem doesn't exist"));
				return;
			}

			// The functions without an object argument; an empty path raises before anything is created or read
			TMap<FName, FNoObjectArgumentCase> Cases;
			Cases.Add(TEXT("CreateConfigAsset"), { nullptr, true, TEXT("is not an asset path") });
			Cases.Add(TEXT("GetMPCDIRegions"), { nullptr, true });
			Cases.Add(TEXT("GetUpscalerMethods"), {});
			ExpectEveryFunctionChecked(Subsystem, Cases);
		});

		It("raise on null arguments from every Light Card Editor subsystem function", [this]()
		{
			using UE::DisplayCluster::Script::Tests::FNoObjectArgumentCase;

			UDisplayClusterLightCardEditorSubsystem* Subsystem = GEditor ? GEditor->GetEditorSubsystem<UDisplayClusterLightCardEditorSubsystem>() : nullptr;
			if (Subsystem == nullptr)
			{
				AddError(TEXT("The Light Card Editor subsystem doesn't exist"));
				return;
			}

			// One past the last projection, rejected before the user setting is written
			const auto SetInvalidProjection = [](DisplayClusterScriptTestUtils::FScriptCallParams& Params)
			{
				Params.Set<EDisplayClusterLightCardEditorProjection>(TEXT("Projection"),
					static_cast<EDisplayClusterLightCardEditorProjection>(static_cast<uint8>(EDisplayClusterLightCardEditorProjection::OrthographicBottom) + 1));
			};

			// The functions without an object argument
			TMap<FName, FNoObjectArgumentCase> Cases;
			Cases.Add(TEXT("GetLightCardLabelSettings"), {});
			Cases.Add(TEXT("GetLightCardTemplates"), {});
			Cases.Add(TEXT("GetLightCardEditorProjection"), {});
			Cases.Add(TEXT("SetLightCardEditorProjection"), { SetInvalidProjection, true, TEXT("is not a projection") });
			ExpectEveryFunctionChecked(Subsystem, Cases);
		});
	});

	Describe("ExpectUndoRedo", [this]()
	{
		It("verifies a Modify() and property change on an asset config object", [this]()
		{
			Blueprint = DisplayClusterScriptTestUtils::CreateTestConfigAsset(1, 1);
			UDisplayClusterConfigurationData* Config = Blueprint ? Blueprint->GetOrLoadConfig() : nullptr;
			UDisplayClusterConfigurationClusterNode* Node = (Config && Config->Cluster) ? Config->Cluster->Nodes.FindRef(TEXT("Node_0")).Get() : nullptr;
			if (Node == nullptr)
			{
				AddError(TEXT("The test asset has no Node_0"));
				return;
			}

			const FString OriginalHost = Node->Host;
			const FString NewHost = TEXT("10.20.30.40");

			DisplayClusterScriptTestUtils::ExpectUndoRedo(*this,
				[Node, NewHost]()
				{
					FScopedTransaction Transaction(NSLOCTEXT("FoundationScriptSpec", "SetHost", "Set host"));
					Node->Modify();
					Node->Host = NewHost;
				},
				[this, Node, OriginalHost]()
				{
					TestEqual(TEXT("Undo restored the host"), Node->Host, OriginalHost);
				},
				[this, Node, NewHost]()
				{
					TestEqual(TEXT("The host is changed"), Node->Host, NewHost);
				});

			TestFalse(TEXT("A template object doesn't count as replicated"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(Node));
		});
	});

	Describe("LastTransactionContainsNonTemplateConfigObject", [this]()
	{
		It("finds a placed stage's config object in the last transaction", [this]()
		{
			Blueprint = DisplayClusterScriptTestUtils::CreateTestConfigAsset(2, 1);
			World = DisplayClusterTestUtils::CreateWorld();
			ADisplayClusterRootActor* Stage = DisplayClusterScriptTestUtils::PlaceTestStage(World, Blueprint);
			UDisplayClusterConfigurationData* StageConfig = Stage ? Stage->GetConfigData() : nullptr;
			UDisplayClusterConfigurationClusterNode* StageNode = (StageConfig && StageConfig->Cluster) ? StageConfig->Cluster->Nodes.FindRef(TEXT("Node_0")).Get() : nullptr;
			UDisplayClusterConfigurationClusterNode* OtherStageNode = (StageConfig && StageConfig->Cluster) ? StageConfig->Cluster->Nodes.FindRef(TEXT("Node_1")).Get() : nullptr;
			if (StageNode == nullptr || OtherStageNode == nullptr)
			{
				AddError(TEXT("The placed stage has no Node_0 and Node_1"));
				return;
			}

			{
				FScopedTransaction Transaction(NSLOCTEXT("FoundationScriptSpec", "SetStageHost", "Set stage host"));
				StageNode->Modify();
				StageNode->Host = TEXT("10.20.30.41");
			}

			TestTrue(TEXT("The modified stage node is in the last transaction"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(StageNode));
			TestFalse(TEXT("An unmodified stage node isn't"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(OtherStageNode));
			TestFalse(TEXT("Null isn't"), DisplayClusterScriptTestUtils::LastTransactionContainsNonTemplateConfigObject(nullptr));
		});
	});

	Describe("Python", [this]()
	{
		It("exposes the subsystems and the new types", [this]()
		{
			ExpectNothingMissingInPython(TEXT("every new type is in the unreal module"),
				FString::Printf(TEXT("[n for n in %s if not hasattr(__import__('unreal'), n)]"), UE::DisplayCluster::Script::Tests::ExpectedPythonTypes));
		});

		It("exposes every designed subsystem function", [this]()
		{
			ExpectNothingMissingInPython(TEXT("every designed subsystem function is visible"),
				FString::Printf(TEXT("[c + '.' + f for c, fs in %s.items() for f in fs.split() if not hasattr(getattr(__import__('unreal'), c, None), f)]"),
					UE::DisplayCluster::Script::Tests::ExpectedPythonFunctions));
		});
	});
}

#endif
