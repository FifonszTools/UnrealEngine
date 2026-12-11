// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AsyncFunctionResultEditor/TransactionBufferOverride.h"
#include "Components/StaticMeshComponent.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/StaticMesh.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Actor.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ExecutionSequence.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "Templates/UniquePtr.h"
#include "ToolsetRegistry/UndoCaptureParticipant.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include "ToolsetRegistry/AgentUndoRecorder.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ToolsetRegistry
{
	BEGIN_DEFINE_SPEC(
		FBlueprintAgentUndoSpec,
		"AIAssistant.Toolsets.EditorToolset.BlueprintAgentUndo",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter
		| EAutomationTestFlags::CriticalPriority)
		TUniquePtr<FAgentUndoRecorder> Recorder;
		TStrongObjectPtr<UPackage> Package;
		TStrongObjectPtr<UBlueprint> Blueprint;
		TStrongObjectPtr<UStaticMesh> OriginalMesh;
		TStrongObjectPtr<UStaticMesh> EditedMesh;
		int32 CompileCount = 0;
		FDelegateHandle CompiledHandle;

		UStaticMeshComponent* FindMeshTemplate() const
		{
			if (!Blueprint.IsValid() || !Blueprint->SimpleConstructionScript)
			{
				return nullptr;
			}
			for (const USCS_Node* Node : Blueprint->SimpleConstructionScript->GetAllNodes())
			{
				if (UStaticMeshComponent* Template =
					Cast<UStaticMeshComponent>(Node->ComponentTemplate))
				{
					return Template;
				}
			}
			return nullptr;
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

		// Whether every link in the graph ends on a live node's pin that links back to it.
		static bool AreGraphLinksReciprocal(const UEdGraph& Graph)
		{
			for (const UEdGraphNode* Node : Graph.Nodes)
			{
				if (!IsValid(Node))
				{
					continue;
				}
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin)
					{
						return false;
					}
					for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
					{
						if (!LinkedPin
							|| LinkedPin->WasTrashed()
							|| !IsValid(LinkedPin->GetOwningNodeUnchecked())
							|| !LinkedPin->LinkedTo.Contains(Pin))
						{
							return false;
						}
					}
				}
			}
			return true;
		}
	END_DEFINE_SPEC(FBlueprintAgentUndoSpec)

	void FBlueprintAgentUndoSpec::Define()
	{
		BeforeEach([this]
		{
			// The Blueprint is recompiled after a rollback by the undo capture participant the
			// editor toolset registers.
			TestTrue(
				TEXT("UndoCaptureParticipantRegistered"),
				IModularFeatures::Get().IsModularFeatureAvailable(
					UE::ToolsetRegistry::IUndoCaptureParticipant::ModularFeatureName));
			Recorder = MakeUnique<FAgentUndoRecorder>();
			// A package of its own for each spec: the previous spec's Blueprint keeps its name
			// in its package until garbage collection.
			Package.Reset(CreatePackage(*FString::Printf(
				TEXT("/Temp/AgentUndoBlueprintSpec_%s"), *FGuid::NewGuid().ToString())));

			OriginalMesh.Reset(
				LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
			EditedMesh.Reset(
				LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere")));
			TestNotNull(TEXT("OriginalMesh"), OriginalMesh.Get());
			TestNotNull(TEXT("EditedMesh"), EditedMesh.Get());

			Blueprint.Reset(FKismetEditorUtilities::CreateBlueprint(
				AActor::StaticClass(), Package.Get(), TEXT("AgentUndoSpecBlueprint"),
				BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
			if (TestNotNull(TEXT("Blueprint"), Blueprint.Get()))
			{
				USCS_Node* Node = Blueprint->SimpleConstructionScript->CreateNode(
					UStaticMeshComponent::StaticClass(), TEXT("Mesh"));
				Blueprint->SimpleConstructionScript->AddNode(Node);
				CastChecked<UStaticMeshComponent>(Node->ComponentTemplate)
					->SetStaticMesh(OriginalMesh.Get());
				FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());

				CompileCount = 0;
				CompiledHandle = Blueprint->OnCompiled().AddLambda([this](UBlueprint*)
				{
					++CompileCount;
				});
			}
		});

		AfterEach([this]
		{
			Recorder.Reset();
			if (Blueprint.IsValid())
			{
				Blueprint->OnCompiled().Remove(CompiledHandle);
				Blueprint->ClearFlags(RF_Public | RF_Standalone);
				Blueprint->MarkAsGarbage();
			}
			Blueprint.Reset();
			EditedMesh.Reset();
			OriginalMesh.Reset();
			Package->MarkAsGarbage();
			Package.Reset();
		});

		Describe(
			TEXT("UndoAllEntries after a call changed a component template of a Blueprint"),
			[this]
		{
			It(TEXT("restores the template and recompiles the Blueprint"), [this]
			{
				UStaticMeshComponent* Template = FindMeshTemplate();
				if (!TestNotNull(TEXT("Template"), Template))
				{
					return;
				}

				const FString ConversationId = TEXT("conv-1");
				const FString CallId = TEXT("conv-1-call");
				if (!TestTrue(
					TEXT("BeginToolCall"),
					Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue()))
				{
					return;
				}
				{
					// The capture step a tool call's span installs.
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(CallId).Get());
					Template->Modify();
					Template->SetStaticMesh(EditedMesh.Get());
					FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
				}
				Recorder->FinalizeToolCall(CallId);
				const int32 CompileCountAfterCall = CompileCount;
				TestEqual(TEXT("CompileCountAfterCall"), CompileCountAfterCall, 1);

				Recorder->UndoAllEntries(ConversationId);

				Template = FindMeshTemplate();
				if (TestNotNull(TEXT("TemplateAfterUndo"), Template))
				{
					TestTrue(
						TEXT("TemplateShowsOriginalMeshAfterUndo"),
						Template->GetStaticMesh() == OriginalMesh.Get());
				}
				TestEqual(
					TEXT("CompilesTriggeredByUndo"), CompileCount - CompileCountAfterCall, 1);
			});
		});

		Describe(
			TEXT("AbortToolCall after a call rewired the event graph of an existing Blueprint"),
			[this]
		{
			It(TEXT("restores the original link with both of its pins linked to each other"),
				[this]
			{
				UEdGraph* EventGraph = Blueprint.IsValid()
					? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
					: nullptr;
				if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
				{
					return;
				}
				UK2Node_CallFunction* First = AddPrintStringNode(*EventGraph);
				UK2Node_CallFunction* Second = AddPrintStringNode(*EventGraph);
				UEdGraphPin* FirstThen = First->GetThenPin();
				UEdGraphPin* SecondExecute = Second->GetExecPin();
				if (!TestTrue(TEXT("ExecPinsFound"), FirstThen && SecondExecute)
					|| !FirstThen || !SecondExecute)
				{
					return;
				}
				FirstThen->MakeLinkTo(SecondExecute);
				FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());

				const FString ConversationId = TEXT("conv-1");
				const FString CallId = TEXT("conv-1-call");
				if (!TestTrue(
					TEXT("BeginToolCall"),
					Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue()))
				{
					return;
				}
				{
					// Insert a node between the two, as a graph edit tool does.
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(CallId).Get());
					UK2Node_CallFunction* Inserted = AddPrintStringNode(*EventGraph);
					FirstThen->BreakLinkTo(SecondExecute);
					FirstThen->MakeLinkTo(Inserted->GetExecPin());
					Inserted->GetThenPin()->MakeLinkTo(SecondExecute);
				}
				const int32 CompileCountBeforeAbort = CompileCount;
				// The graph's node list was not recorded, so the rollback leaves the inserted
				// node listed there, and the Blueprint participant drops it before recompiling.
				AddExpectedMessagePlain(TEXT("the rollback left broken"), ELogVerbosity::Warning);

				Recorder->AbortToolCall(CallId);

				FirstThen = First->GetThenPin();
				SecondExecute = Second->GetExecPin();
				if (!TestTrue(TEXT("ExecPinsFoundAfterAbort"), FirstThen && SecondExecute)
					|| !FirstThen || !SecondExecute)
				{
					return;
				}
				TestEqual(TEXT("FirstThenLinkCount"), FirstThen->LinkedTo.Num(), 1);
				TestTrue(TEXT("FirstLinksToSecond"), FirstThen->LinkedTo.Contains(SecondExecute));
				TestTrue(TEXT("SecondLinksToFirst"), SecondExecute->LinkedTo.Contains(FirstThen));
				TestTrue(TEXT("GraphLinksReciprocal"), AreGraphLinksReciprocal(*EventGraph));
				TestEqual(
					TEXT("CompilesTriggeredByAbort"), CompileCount - CompileCountBeforeAbort, 1);
			});
		});

		Describe(
			TEXT("AbortToolCall after a call removed a linked output pin of a sequence node"),
			[this]
		{
			It(TEXT("restores the pin with its link to the node it was linked to"), [this]
			{
				UEdGraph* EventGraph = Blueprint.IsValid()
					? FBlueprintEditorUtils::FindEventGraph(Blueprint.Get())
					: nullptr;
				if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
				{
					return;
				}
				FGraphNodeCreator<UK2Node_ExecutionSequence> SequenceCreator(*EventGraph);
				UK2Node_ExecutionSequence* Sequence =
					SequenceCreator.CreateNode(/*bSelectNewNode=*/false);
				SequenceCreator.Finalize();
				Sequence->AddInputPin();
				UK2Node_CallFunction* Linked = AddPrintStringNode(*EventGraph);
				UEdGraphPin* ThirdThen = Sequence->GetThenPinGivenIndex(2);
				UEdGraphPin* LinkedExecute = Linked->GetExecPin();
				if (!TestTrue(TEXT("PinsFound"), ThirdThen && LinkedExecute)
					|| !ThirdThen || !LinkedExecute)
				{
					return;
				}
				ThirdThen->MakeLinkTo(LinkedExecute);
				const FGuid ThirdThenId = ThirdThen->PinId;
				FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());

				const FString ConversationId = TEXT("conv-1");
				const FString CallId = TEXT("conv-1-call");
				if (!TestTrue(
					TEXT("BeginToolCall"),
					Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue()))
				{
					return;
				}
				{
					// Remove the pin as the graph editor's remove-pin action does. The linked
					// node is captured after the sequence node, so the rollback, newest first,
					// reads it back first, while the pin it links to does not exist yet.
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(CallId).Get());
					Sequence->Modify();
					ThirdThen->BreakAllPinLinks();
					Sequence->RemovePinFromExecutionNode(ThirdThen);
				}

				Recorder->AbortToolCall(CallId);

				ThirdThen = Sequence->FindPinById(ThirdThenId);
				LinkedExecute = Linked->GetExecPin();
				if (!TestNotNull(TEXT("PinRestored"), ThirdThen)
					|| !TestNotNull(TEXT("LinkedExecuteAfterAbort"), LinkedExecute)
					|| !ThirdThen || !LinkedExecute)
				{
					return;
				}
				TestTrue(TEXT("PinLinksToNode"), ThirdThen->LinkedTo.Contains(LinkedExecute));
				TestTrue(TEXT("NodeLinksToPin"), LinkedExecute->LinkedTo.Contains(ThirdThen));
				TestTrue(TEXT("GraphLinksReciprocal"), AreGraphLinksReciprocal(*EventGraph));
			});
		});

		Describe(
			TEXT("AbortToolCall after a call created a Blueprint that was then flagged transient"),
			[this]
		{
			It(TEXT("keeps the generated classes and graphs of the Blueprint alive"), [this]
			{
				// The Blueprint node template cache builds its Blueprints this way, and keeps
				// using them after the call.
				const FString ConversationId = TEXT("conv-1");
				const FString CallId = TEXT("conv-1-call");
				if (!TestTrue(
					TEXT("BeginToolCall"),
					Recorder->BeginToolCall(CallId, ConversationId, TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UBlueprint* ScratchBlueprint = nullptr;
				{
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(CallId).Get());
					ScratchBlueprint = FKismetEditorUtilities::CreateBlueprint(
						AActor::StaticClass(), GetTransientPackage(),
						MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(),
							TEXT("PROTO_BP_AgentUndoSpec")),
						BPTYPE_Normal, UBlueprint::StaticClass(),
						UBlueprintGeneratedClass::StaticClass());
					if (ScratchBlueprint)
					{
						ScratchBlueprint->SetFlags(RF_Transient);
					}
				}
				const TStrongObjectPtr<UBlueprint> CacheReference(ScratchBlueprint);

				Recorder->AbortToolCall(CallId);

				if (!TestNotNull(TEXT("ScratchBlueprint"), ScratchBlueprint) || !ScratchBlueprint)
				{
					return;
				}
				TestTrue(TEXT("BlueprintKept"), IsValid(ScratchBlueprint));
				TestTrue(TEXT("GeneratedClassKept"), IsValid(ScratchBlueprint->GeneratedClass));
				TestTrue(
					TEXT("SkeletonClassKept"), IsValid(ScratchBlueprint->SkeletonGeneratedClass));
				TArray<UEdGraph*> Graphs;
				ScratchBlueprint->GetAllGraphs(Graphs);
				TestTrue(TEXT("HasGraphs"), !Graphs.IsEmpty());
				for (const UEdGraph* Graph : Graphs)
				{
					if (!TestTrue(TEXT("GraphKept"), IsValid(Graph)) || !Graph)
					{
						continue;
					}
					for (const UEdGraphNode* Node : Graph->Nodes)
					{
						TestTrue(TEXT("NodeKept"), IsValid(Node));
					}
				}
				ScratchBlueprint->ClearFlags(RF_Public | RF_Standalone);
			});
		});

		Describe(
			TEXT("UndoAllEntries after one call created and saved a Blueprint and another call "
				"edited its graph"),
			[this]
		{
			It(TEXT("leaves the kept Blueprint without recompiling it"), [this]
			{
				const FString ConversationId = TEXT("conv-1");
				const FString AssetCallId = TEXT("conv-1-asset-call");
				const FString GraphCallId = TEXT("conv-1-graph-call");
				if (!TestTrue(TEXT("BeginAssetCall"),
					Recorder->BeginToolCall(
						AssetCallId, ConversationId, TEXT("test-tool")).HasValue())
					|| !TestTrue(TEXT("BeginGraphCall"),
						Recorder->BeginToolCall(
							GraphCallId, ConversationId, TEXT("test-tool")).HasValue()))
				{
					return;
				}
				UPackage* CreatedPackage = nullptr;
				UBlueprint* Created = nullptr;
				{
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(AssetCallId).Get());
					CreatedPackage = CreatePackage(*FString::Printf(
						TEXT("/Temp/AgentUndoBlueprintSpecCreated_%s"),
						*FGuid::NewGuid().ToString()));
					Created = FKismetEditorUtilities::CreateBlueprint(
						AActor::StaticClass(), CreatedPackage,
						TEXT("AgentUndoSpecCreatedBlueprint"), BPTYPE_Normal,
						UBlueprint::StaticClass(),
						UBlueprintGeneratedClass::StaticClass());
				}
				if (!TestNotNull(TEXT("Created"), Created) || !Created)
				{
					return;
				}
				const TStrongObjectPtr<UBlueprint> CreatedReference(Created);
				int32 CreatedCompileCount = 0;
				const FDelegateHandle CreatedCompiledHandle =
					Created->OnCompiled().AddLambda([&CreatedCompileCount](UBlueprint*)
					{
						++CreatedCompileCount;
					});
				ON_SCOPE_EXIT
				{
					Created->OnCompiled().Remove(CreatedCompiledHandle);
					Created->ClearFlags(RF_Public | RF_Standalone);
					Created->MarkAsGarbage();
					CreatedPackage->MarkAsGarbage();
				};
				UEdGraph* EventGraph = FBlueprintEditorUtils::FindEventGraph(Created);
				if (!TestNotNull(TEXT("EventGraph"), EventGraph) || !EventGraph)
				{
					return;
				}
				{
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(GraphCallId).Get());
					AddPrintStringNode(*EventGraph);
				}
				Recorder->FinalizeToolCall(GraphCallId);
				{
					// What a save leaves on the package and on the Blueprint it writes.
					const UE::AsyncFunctionResult::FTransactionBufferOverride Span(
						Recorder->GetCaptureBuffer(AssetCallId).Get());
					CreatedPackage->SetFlags(RF_WasLoaded | RF_LoadCompleted);
					Created->SetFlags(RF_WasLoaded | RF_LoadCompleted);
				}
				Recorder->FinalizeToolCall(AssetCallId);

				Recorder->UndoAllEntries(ConversationId);

				TestTrue(TEXT("CreatedKept"), IsValid(Created));
				TestEqual(TEXT("CompilesOfKeptBlueprint"), CreatedCompileCount, 0);
			});
		});
	}
}

#endif
