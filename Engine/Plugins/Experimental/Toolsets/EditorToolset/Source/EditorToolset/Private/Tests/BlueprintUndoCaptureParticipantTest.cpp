// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BlueprintUndoCaptureParticipant.h"

#include "AssetToolsModule.h"
#include "Components/StaticMeshComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Factories/BlueprintFactory.h"
#include "GameFramework/Actor.h"
#include "IAssetTools.h"
#include "K2Node_CallFunction.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Materials/Material.h"
#include "Misc/AutomationTest.h"
#include "Templates/UniquePtr.h"
#include "Tests/TestAssetSandbox.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

BEGIN_DEFINE_SPEC(FBlueprintUndoCaptureParticipantSpec,
	"AIAssistant.Toolsets.EditorToolset.BlueprintUndoCaptureParticipant",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
	| EAutomationTestFlags::CriticalPriority)

	UE::EditorToolset::FBlueprintUndoCaptureParticipant Participant;
	TUniquePtr<FTestAssetSandbox> Sandbox;
	TStrongObjectPtr<UBlueprint> Blueprint;
	int32 NumCompiles = 0;
	FDelegateHandle CompiledHandle;

	// Creates an actor Blueprint with a static mesh component and counts its compiles from here on.
	UBlueprint* CreateBlueprintWithMeshComponent()
	{
		IAssetTools& AssetTools =
			FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		UBlueprintFactory* Factory = NewObject<UBlueprintFactory>();
		Factory->ParentClass = AActor::StaticClass();
		const FString Name = FTestAssetSandbox::UniqueName(TEXT("BP_BlueprintUndoCaptureParticipantTest"));
		UBlueprint* Created = Cast<UBlueprint>(AssetTools.CreateAsset(
			Name, Sandbox->Folder(), UBlueprint::StaticClass(), Factory));
		if (Created && Created->SimpleConstructionScript)
		{
			USCS_Node* Node = Created->SimpleConstructionScript->CreateNode(
				UStaticMeshComponent::StaticClass(), TEXT("Mesh"));
			Created->SimpleConstructionScript->AddNode(Node);
			FKismetEditorUtilities::CompileBlueprint(Created);
			CompiledHandle = Created->OnCompiled().AddLambda(
				[this](UBlueprint*)
				{
					++NumCompiles;
				});
		}
		return Created;
	}

	// Add a Print String call to a graph, as a graph edit tool does.
	static UK2Node_CallFunction* AddPrintStringNode(UEdGraph& Graph)
	{
		FGraphNodeCreator<UK2Node_CallFunction> NodeCreator(Graph);
		UK2Node_CallFunction* Node = NodeCreator.CreateNode(/*bSelectNewNode=*/false);
		Node->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(
			GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, PrintString)));
		NodeCreator.Finalize();
		return Node;
	}

END_DEFINE_SPEC(FBlueprintUndoCaptureParticipantSpec)

void FBlueprintUndoCaptureParticipantSpec::Define()
{
	BeforeAll([this]()
	{
		Sandbox = MakeUnique<FTestAssetSandbox>(TEXT("BlueprintUndoCaptureParticipantSpecTemp"));
	});

	AfterAll([this]()
	{
		Sandbox.Reset();
	});

	BeforeEach([this]()
	{
		NumCompiles = 0;
		Blueprint.Reset(CreateBlueprintWithMeshComponent());
	});

	AfterEach([this]()
	{
		if (Blueprint.IsValid())
		{
			Blueprint->OnCompiled().Remove(CompiledHandle);
		}
		Blueprint.Reset();
	});

	Describe(TEXT("IsDerivedEditorState"), [this]()
	{
		It(TEXT("leaves a Blueprint and its component templates unclaimed"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UActorComponent* Template =
				Blueprint->SimpleConstructionScript->GetAllNodes()[0]->ComponentTemplate;

			TestFalse(TEXT("Blueprint claimed"), Participant.IsDerivedEditorState(*Blueprint));
			TestFalse(TEXT("Template claimed"), Participant.IsDerivedEditorState(*Template));
		});
	});

	Describe(TEXT("PostRollback"), [this]()
	{
		It(TEXT("recompiles the Blueprint of a restored generated class"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UObject* RestoredAsset = Blueprint->GeneratedClass;

			Participant.PostRollback({RestoredAsset});

			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("recompiles a restored Blueprint"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UObject* RestoredAsset = Blueprint.Get();

			Participant.PostRollback({RestoredAsset});

			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("recompiles a Blueprint once when its class and the Blueprint were both restored"),
			[this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			TArray<UObject*> RestoredAssets = {Blueprint->GeneratedClass, Blueprint.Get()};

			Participant.PostRollback(RestoredAssets);

			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("leaves a Blueprint that is already garbage alone"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UObject* RestoredAsset = Blueprint.Get();
			Blueprint->MarkAsGarbage();

			Participant.PostRollback({RestoredAsset});
			// The sandbox can't delete a garbage asset, which would leave GC to collect it.
			Blueprint->ClearGarbage();

			TestEqual(TEXT("Compiles"), NumCompiles, 0);
		});

		It(TEXT("keeps objects marked as garbage alive while recompiling"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UMaterial* Deleted = NewObject<UMaterial>(GetTransientPackage());
			const TWeakObjectPtr<UObject> DeletedRef(Deleted);
			Deleted->MarkAsGarbage();
			UObject* RestoredAsset = Blueprint.Get();

			Participant.PostRollback({RestoredAsset});

			TestEqual(TEXT("Compiles"), NumCompiles, 1);
			TestNotNull(TEXT("Deleted object"), DeletedRef.Get(true));
		});

		It(TEXT("drops a pin link that only one of its two pins holds before recompiling"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UEdGraphPin* FirstThen = AddPrintStringNode(*EventGraph)->GetThenPin();
			UEdGraphPin* SecondExecute = AddPrintStringNode(*EventGraph)->GetExecPin();
			if (!TestTrue(TEXT("ExecPinsFound"), FirstThen && SecondExecute)
				|| !FirstThen || !SecondExecute)
			{
				return;
			}
			FirstThen->MakeLinkTo(SecondExecute);
			// What a restore leaves when it puts back one node's links and not the other's.
			SecondExecute->LinkedTo.Remove(FirstThen);
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestFalse(TEXT("OneSidedLinkDropped"), FirstThen->LinkedTo.Contains(SecondExecute));
			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("clears the snap state of both pins when it drops a one-sided link held by the "
			"snapped parent"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UEdGraphPin* ParentThen = AddPrintStringNode(*EventGraph)->GetThenPin();
			UEdGraphPin* ChildExecute = AddPrintStringNode(*EventGraph)->GetExecPin();
			if (!TestTrue(TEXT("ExecPinsFound"), ParentThen && ChildExecute)
				|| !ParentThen || !ChildExecute)
			{
				return;
			}
			ParentThen->MakeLinkTo(ChildExecute);
			ParentThen->SetSnappedChild(ChildExecute);
			// What a restore leaves when it puts back the child's links and not the parent's.
			ChildExecute->LinkedTo.Remove(ParentThen);
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestFalse(TEXT("OneSidedLinkDropped"), ParentThen->LinkedTo.Contains(ChildExecute));
			TestFalse(TEXT("ParentSnapped"), ParentThen->IsSnapped());
			TestFalse(TEXT("ChildSnapped"), ChildExecute->IsSnapped());
			TestFalse(TEXT("LinkAddedToChild"), ChildExecute->LinkedTo.Contains(ParentThen));
		});

		It(TEXT("clears the snap state of both pins when it drops a one-sided link held by the "
			"snapped child"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UEdGraphPin* ParentThen = AddPrintStringNode(*EventGraph)->GetThenPin();
			UEdGraphPin* ChildExecute = AddPrintStringNode(*EventGraph)->GetExecPin();
			if (!TestTrue(TEXT("ExecPinsFound"), ParentThen && ChildExecute)
				|| !ParentThen || !ChildExecute)
			{
				return;
			}
			ParentThen->MakeLinkTo(ChildExecute);
			ParentThen->SetSnappedChild(ChildExecute);
			// What a restore leaves when it puts back the parent's links and not the child's.
			ParentThen->LinkedTo.Remove(ChildExecute);
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestFalse(TEXT("OneSidedLinkDropped"), ChildExecute->LinkedTo.Contains(ParentThen));
			TestFalse(TEXT("ParentSnapped"), ParentThen->IsSnapped());
			TestFalse(TEXT("ChildSnapped"), ChildExecute->IsSnapped());
			TestFalse(TEXT("LinkAddedToParent"), ParentThen->LinkedTo.Contains(ChildExecute));
		});

		It(TEXT("drops a one-sided link from an orphaned pin, which removes the pin, before "
			"recompiling"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UK2Node_CallFunction* First = AddPrintStringNode(*EventGraph);
			UEdGraphPin* SecondExecute = AddPrintStringNode(*EventGraph)->GetExecPin();
			if (!TestNotNull(TEXT("SecondExecute"), SecondExecute) || !SecondExecute)
			{
				return;
			}
			// A pin the node no longer defines, kept because it still held a link when the
			// node was rebuilt. Once that link is gone the node removes the pin.
			UEdGraphPin* OrphanedThen =
				First->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, TEXT("OrphanedThen"));
			OrphanedThen->bOrphanedPin = true;
			// What a restore leaves when it puts back one node's links and not the other's.
			OrphanedThen->LinkedTo.Add(SecondExecute);
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestFalse(TEXT("OrphanedPinRemoved"), First->Pins.Contains(OrphanedThen));
			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("drops a pin link to a node the rollback destroyed before recompiling"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UEdGraphPin* FirstThen = AddPrintStringNode(*EventGraph)->GetThenPin();
			UK2Node_CallFunction* Destroyed = AddPrintStringNode(*EventGraph);
			UEdGraphPin* DestroyedExecute = Destroyed->GetExecPin();
			if (!TestTrue(TEXT("ExecPinsFound"), FirstThen && DestroyedExecute)
				|| !FirstThen || !DestroyedExecute)
			{
				return;
			}
			FirstThen->MakeLinkTo(DestroyedExecute);
			// What a rollback leaves when it destroys a node the call created and restores
			// its graph, but not a node that was linked to it.
			EventGraph->Nodes.Remove(Destroyed);
			Destroyed->MarkAsGarbage();
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestTrue(TEXT("LinkToDestroyedNodeDropped"), FirstThen->LinkedTo.IsEmpty());
			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("drops a node the rollback destroyed from a graph that still lists it before "
			"recompiling"), [this]()
		{
			UEdGraph* EventGraph = Blueprint.IsValid()
				? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
				: nullptr;
			if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
			{
				return;
			}
			UEdGraphPin* FirstThen = AddPrintStringNode(*EventGraph)->GetThenPin();
			UK2Node_CallFunction* Destroyed = AddPrintStringNode(*EventGraph);
			UEdGraphPin* DestroyedExecute = Destroyed->GetExecPin();
			if (!TestTrue(TEXT("ExecPinsFound"), FirstThen && DestroyedExecute)
				|| !FirstThen || !DestroyedExecute)
			{
				return;
			}
			FirstThen->MakeLinkTo(DestroyedExecute);
			// What a rollback leaves when it destroys a node the call created in a graph whose
			// node list the call changed without recording it.
			Destroyed->Rename(nullptr, GetTransientPackage(),
				REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
			Destroyed->MarkAsGarbage();
			AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

			Participant.PostRollback({Blueprint.Get()});

			TestFalse(TEXT("DestroyedNodeDropped"), EventGraph->Nodes.Contains(Destroyed));
			TestTrue(TEXT("LinkToDestroyedNodeDropped"), FirstThen->LinkedTo.IsEmpty());
			TestEqual(TEXT("Compiles"), NumCompiles, 1);
		});

		It(TEXT("leaves a restored class that no Blueprint generated alone"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			UObject* RestoredAsset = AActor::StaticClass();

			Participant.PostRollback({RestoredAsset});

			TestEqual(TEXT("Compiles"), NumCompiles, 0);
		});

		It(TEXT("leaves a restored asset that is not a Blueprint alone"), [this]()
		{
			if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get()))
			{
				return;
			}
			TStrongObjectPtr<UMaterial> Material(NewObject<UMaterial>(GetTransientPackage()));
			UObject* RestoredAsset = Material.Get();

			Participant.PostRollback({RestoredAsset});

			TestEqual(TEXT("Compiles"), NumCompiles, 0);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
