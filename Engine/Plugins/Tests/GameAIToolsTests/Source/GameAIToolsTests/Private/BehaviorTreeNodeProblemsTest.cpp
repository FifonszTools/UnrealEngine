// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetSandbox.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BehaviorTreeTypes.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Bool.h"
#include "BehaviorTree/Blackboard/BlackboardKeyType_Float.h"
#include "BehaviorTree/BlackboardData.h"
#include "BehaviorTree/BTDecorator.h"
#include "BehaviorTree/Composites/BTComposite_Selector.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BehaviorTree/Decorators/BTDecorator_Blackboard.h"
#include "BehaviorTree/Decorators/BTDecorator_Cooldown.h"
#include "BehaviorTree/Decorators/BTDecorator_LoopUntil.h"
#include "BehaviorTree/Tasks/BTTask_RunBehavior.h"
#include "BehaviorTree/Tasks/BTTask_Wait.h"
#include "BehaviorTree/ValueOrBBKey.h"
#include "BehaviorTreeDecoratorGraphNode.h"
#include "BehaviorTreeGraph.h"
#include "BehaviorTreeGraphNode.h"
#include "BehaviorTreeGraphNode_Task.h"
#include "EdGraph/EdGraph.h"
#include "GameAIToolsTestHelpers.h"
#include "Scripting/BehaviorTreeEditingSubsystem.h"
#include "Scripting/BlackboardEditingSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

BEGIN_DEFINE_SPEC(FBehaviorTreeNodeProblemsSpec, "System.AI.Scripting.BehaviorTree.Problems"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
	TUniquePtr<UE::GameAIToolsTests::FAssetSandbox> Sandbox;

	UBehaviorTree* Tree = nullptr;
	UBehaviorTreeGraphNode* RootComposite = nullptr;

	/** A blackboard asset in the sandbox holding Bool keys of the given names, under Parent when set. */
	UBlackboardData* MakeBlackboard(std::initializer_list<const TCHAR*> BoolKeys, UBlackboardData* Parent = nullptr)
	{
		const FString Name = FTestAssetSandbox::UniqueName(TEXT("BB"));
		UPackage* Package = CreatePackage(*(Sandbox->Folder() / Name));
		UBlackboardData* Blackboard = NewObject<UBlackboardData>(Package, *Name, RF_Public | RF_Standalone | RF_Transactional);
		FAssetRegistryModule::AssetCreated(Blackboard);
		if (Parent)
		{
			UBlackboardEditingSubsystem::SetParent(Blackboard, Parent);
		}
		for (const TCHAR* Key : BoolKeys)
		{
			TestNotNull(FString::Printf(TEXT("Key %s added"), Key)
				, UBlackboardEditingSubsystem::AddKey(Blackboard, Key, UBlackboardKeyType_Bool::StaticClass()));
		}
		return Blackboard;
	}

	/** A sandbox tree on Blackboard with a Selector root composite. False when the fixture could not be built. */
	bool MakeTree(UBlackboardData* Blackboard)
	{
		Tree = Sandbox->CreateTree();
		if (!TestNotNull(TEXT("Fixture tree"), Tree))
		{
			return false;
		}
		RootComposite = UBehaviorTreeEditingSubsystem::AddRootComposite(Tree, UBTComposite_Selector::StaticClass());
		Tree->BlackboardAsset = Blackboard;
		return TestNotNull(TEXT("Fixture root composite"), RootComposite);
	}

	template <typename T>
	T* InstanceOf(UBehaviorTreeGraphNode* GraphNode)
	{
		return GraphNode ? Cast<T>(UBehaviorTreeEditingSubsystem::GetNodeInstance(GraphNode)) : nullptr;
	}

	/** BlackboardKey is protected on the Blackboard decorator. */
	static FBlackboardKeySelector& SelectorOf(UBTDecorator_Blackboard& Decorator)
	{
		FStructProperty* Property = FindFieldChecked<FStructProperty>(UBTDecorator_Blackboard::StaticClass(), TEXT("BlackboardKey"));
		return *Property->ContainerPtrToValuePtr<FBlackboardKeySelector>(&Decorator);
	}

	static FValueOrBlackboardKeyBase& CooldownBindingOf(UBTDecorator_Cooldown& Decorator)
	{
		FStructProperty* Property = FindFieldChecked<FStructProperty>(UBTDecorator_Cooldown::StaticClass(), TEXT("CoolDownTime"));
		return *Property->ContainerPtrToValuePtr<FValueOrBlackboardKeyBase>(&Decorator);
	}

	/** A Blackboard decorator on Owner whose selector takes Bool keys only, bound to Key, with None allowed or not. */
	UBTDecorator_Blackboard* AddBoolCondition(UBehaviorTreeGraphNode* Owner, FName Key, bool bAllowNone)
	{
		UBTDecorator_Blackboard* Decorator = InstanceOf<UBTDecorator_Blackboard>(
			UBehaviorTreeEditingSubsystem::AddDecorator(Owner, UBTDecorator_Blackboard::StaticClass()));
		if (!TestNotNull(TEXT("Blackboard decorator added"), Decorator))
		{
			return nullptr;
		}
		Bind(*Decorator, Key, bAllowNone);
		return Decorator;
	}

	/**
	 * Gives the decorator's selector a Bool-only filter and binds it to Key. A later edit of the tree re-resolves every selector,
	 * picking a key for an unset one that does not accept None, so a binding meant to stay invalid is made after the last edit.
	 */
	static void Bind(UBTDecorator_Blackboard& Decorator, FName Key, bool bAllowNone)
	{
		FBlackboardKeySelector& Selector = SelectorOf(Decorator);
		Selector.AllowedTypes.Reset();
		Selector.AddBoolFilter(&Decorator, TEXT("BlackboardKey"));
		Selector.AllowNoneAsValue(bAllowNone);
		Selector.SelectedKeyName = Key;
	}

	static void SetAbortModeRaw(UBTDecorator& Decorator, EBTFlowAbortMode::Type Mode)
	{
		FByteProperty* Property = CastFieldChecked<FByteProperty>(UBTDecorator::StaticClass()->FindPropertyByName(TEXT("FlowAbortMode")));
		Property->SetPropertyValue_InContainer(&Decorator, static_cast<uint8>(Mode));
	}

	static TArray<FBehaviorTreeNodeProblem> ProblemsOfKind(const TArray<FBehaviorTreeNodeProblem>& Problems, EBehaviorTreeNodeProblemKind Kind)
	{
		return Problems.FilterByPredicate([Kind](const FBehaviorTreeNodeProblem& Problem) { return Problem.Kind == Kind; });
	}

	const FBehaviorTreeKeyRebinding* FindRebinding(const TArray<FBehaviorTreeKeyRebinding>& Rebindings, const UBTNode* Instance)
	{
		return Rebindings.FindByPredicate([Instance](const FBehaviorTreeKeyRebinding& Rebinding) { return Rebinding.NodeInstance == Instance; });
	}

	void ExpectRaise(const TCHAR* What, const TCHAR* Expected, TFunction<void()>&& Call)
	{
		UE::GameAIToolsTests::TestRaises(*this, What, Expected, MoveTemp(Call));
	}
END_DEFINE_SPEC(FBehaviorTreeNodeProblemsSpec)

void FBehaviorTreeNodeProblemsSpec::Define()
{
	using namespace UE::GameAIToolsTests;
	using FSubsystem = UBehaviorTreeEditingSubsystem;
	using EKind = EBehaviorTreeNodeProblemKind;

	// a sandbox per case: SaveDirtyPackages saves every dirty package in the folder, and the trees of the GetNodeProblems cases
	// would log their node errors when saved by a later case
	BeforeEach([this]()
	{
		Sandbox = MakeUnique<FAssetSandbox>(TEXT("BTProblemsTest"));
	});

	AfterEach([this]()
	{
		Tree = nullptr;
		RootComposite = nullptr;
		Sandbox.Reset();
	});

	Describe(TEXT("GetNodeProblems"), [this]()
	{
		It(TEXT("A clean tree has none"), [this]()
		{
			UBlackboardData* Blackboard = MakeBlackboard({ TEXT("Flag") });
			if (!MakeTree(Blackboard))
			{
				return;
			}
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			const TArray<FBehaviorTreeNodeProblem> Problems = FSubsystem::GetNodeProblems(Tree);
			for (const FBehaviorTreeNodeProblem& Problem : Problems)
			{
				AddError(FString::Printf(TEXT("Unexpected problem: %s"), *Problem.Message));
			}
		});

		It(TEXT("Reports an invalid Loop Until result as the node's own error"), [this]()
		{
			if (!MakeTree(MakeBlackboard({ TEXT("Flag") })))
			{
				return;
			}
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBehaviorTreeGraphNode* LoopNode = FSubsystem::AddDecorator(Wait, UBTDecorator_LoopUntil::StaticClass());
			UBTDecorator_LoopUntil* Loop = InstanceOf<UBTDecorator_LoopUntil>(LoopNode);
			if (!TestNotNull(TEXT("Loop Until added"), Loop))
			{
				return;
			}
			FStructProperty* Result = FindFieldChecked<FStructProperty>(UBTDecorator_LoopUntil::StaticClass(), TEXT("RequiredResult"));
			FByteProperty* Default = CastFieldChecked<FByteProperty>(Result->Struct->FindPropertyByName(TEXT("DefaultValue")));
			Default->SetPropertyValue_InContainer(Result->ContainerPtrToValuePtr<void>(Loop), static_cast<uint8>(EBTNodeResult::Aborted));

			const TArray<FBehaviorTreeNodeProblem> Errors = ProblemsOfKind(FSubsystem::GetNodeProblems(Tree), EKind::NodeError);
			if (TestEqual(TEXT("One node error"), Errors.Num(), 1))
			{
				TestTrue(TEXT("Reported on the Loop Until graph node"), Errors[0].GraphNode == LoopNode);
				TestTrue(TEXT("Carries its instance"), Errors[0].NodeInstance == Loop);
				TestTrue(TEXT("Carries the node's message"), Errors[0].Message.Contains(TEXT("Aborted")));
			}
		});

		It(TEXT("Reports an abort mode written raw that the parent does not allow, without clamping it"), [this]()
		{
			if (!MakeTree(MakeBlackboard({ TEXT("Flag") })))
			{
				return;
			}
			UBehaviorTreeGraphNode* Sequence = FSubsystem::AddComposite(RootComposite, UBTComposite_Sequence::StaticClass());
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(Sequence, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* Condition = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			UBTDecorator_Blackboard* RootLevel = AddBoolCondition(RootComposite, TEXT("Flag"), /*bAllowNone*/false);
			UBehaviorTreeGraphNode* Orphaned = FSubsystem::AddTask(Sequence, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* OnOrphaned = AddBoolCondition(Orphaned, TEXT("Flag"), /*bAllowNone*/false);
			if (!Condition || !RootLevel || !OnOrphaned)
			{
				return;
			}
			SetAbortModeRaw(*Condition, EBTFlowAbortMode::Both);
			SetAbortModeRaw(*RootLevel, EBTFlowAbortMode::Self);
			// a task whose class went missing: the compile skips its decorators
			SetAbortModeRaw(*OnOrphaned, EBTFlowAbortMode::Both);
			Orphaned->NodeInstance = nullptr;
			UBehaviorTreeGraph* Graph = FSubsystem::GetGraph(Tree);
			const int32 ModCounter = Graph->ModCounter;

			const TArray<FBehaviorTreeNodeProblem> Observer = ProblemsOfKind(FSubsystem::GetNodeProblems(Tree), EKind::InvalidObserverSetup);
			if (TestEqual(TEXT("One observer problem; root-level decorators and those of an instance-less node are not checked"), Observer.Num(), 1))
			{
				TestTrue(TEXT("Reported on the decorator under the Sequence"), Observer[0].NodeInstance == Condition);
				TestTrue(TEXT("Names the valid modes"), Observer[0].Message.Contains(TEXT("valid modes")));
			}
			TestEqual(TEXT("Abort mode left as written"), Condition->GetFlowAbortMode(), EBTFlowAbortMode::Both);
			TestEqual(TEXT("Graph not modified"), Graph->ModCounter, ModCounter);
		});

		It(TEXT("Reports a missing key, a key of a refused type and an unset key"), [this]()
		{
			UBlackboardData* Blackboard = MakeBlackboard({ TEXT("Flag") });
			if (!MakeTree(Blackboard))
			{
				return;
			}
			TestNotNull(TEXT("Float key added"), UBlackboardEditingSubsystem::AddKey(Blackboard, TEXT("Time"), UBlackboardKeyType_Float::StaticClass()));
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* Missing = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			UBTDecorator_Blackboard* WrongType = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			UBTDecorator_Blackboard* Unset = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			UBTDecorator_Blackboard* UnsetAllowed = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/true);
			if (!Missing || !WrongType || !Unset || !UnsetAllowed)
			{
				return;
			}
			Bind(*Missing, TEXT("Gone"), /*bAllowNone*/false);
			Bind(*WrongType, TEXT("Time"), /*bAllowNone*/false);
			Bind(*Unset, NAME_None, /*bAllowNone*/false);
			Bind(*UnsetAllowed, NAME_None, /*bAllowNone*/true);

			const TArray<FBehaviorTreeNodeProblem> Keys = ProblemsOfKind(FSubsystem::GetNodeProblems(Tree), EKind::InvalidBlackboardKey);
			auto MessageFor = [&Keys](const UBTNode* Instance)
			{
				const FBehaviorTreeNodeProblem* Found = Keys.FindByPredicate([Instance](const FBehaviorTreeNodeProblem& Problem) { return Problem.NodeInstance == Instance; });
				return Found ? Found->Message : FString();
			};
			TestEqual(TEXT("Three key problems"), Keys.Num(), 3);
			TestTrue(TEXT("Missing key"), MessageFor(Missing).Contains(TEXT("does not exist")));
			TestTrue(TEXT("Refused type"), MessageFor(WrongType).Contains(TEXT("does not accept")));
			TestTrue(TEXT("Unset key"), MessageFor(Unset).Contains(TEXT("no key is selected")));
			TestTrue(TEXT("Unset key that accepts None is fine"), MessageFor(UnsetAllowed).IsEmpty());
		});

		It(TEXT("Reports a subtree blackboard the runtime refuses and accepts a parent blackboard"), [this]()
		{
			UBlackboardData* Base = MakeBlackboard({ TEXT("BaseKey") });
			UBlackboardData* Derived = MakeBlackboard({ TEXT("DerivedKey") }, Base);
			UBlackboardData* Unrelated = MakeBlackboard({ TEXT("OtherKey") });
			if (!MakeTree(Derived))
			{
				return;
			}
			UBehaviorTree* ParentBlackboardTree = Sandbox->CreateTree();
			UBehaviorTree* UnrelatedTree = Sandbox->CreateTree();
			if (!TestNotNull(TEXT("Subtrees created"), ParentBlackboardTree) || !UnrelatedTree)
			{
				return;
			}
			ParentBlackboardTree->BlackboardAsset = Base;
			UnrelatedTree->BlackboardAsset = Unrelated;
			UBehaviorTreeGraphNode* Accepted = FSubsystem::AddTask(RootComposite, UBTTask_RunBehavior::StaticClass());
			UBehaviorTreeGraphNode* Refused = FSubsystem::AddTask(RootComposite, UBTTask_RunBehavior::StaticClass());
			FSubsystem::SetSubtree(Accepted, ParentBlackboardTree);
			FSubsystem::SetSubtree(Refused, UnrelatedTree);

			const TArray<FBehaviorTreeNodeProblem> Subtree = ProblemsOfKind(FSubsystem::GetNodeProblems(Tree), EKind::SubtreeBlackboardIncompatible);
			if (TestEqual(TEXT("One subtree problem"), Subtree.Num(), 1))
			{
				TestTrue(TEXT("On the task running the unrelated tree"), Subtree[0].GraphNode == Refused);
			}
		});

		It(TEXT("Reports disconnected nodes and conditions, and a node of an unknown class"), [this]()
		{
			if (!MakeTree(MakeBlackboard({ TEXT("Flag") })))
			{
				return;
			}
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBehaviorTreeGraphNode* Composite = FSubsystem::AddCompositeDecorator(Wait);
			UBehaviorTreeDecoratorGraphNode* Condition = FSubsystem::AddCompositeDecoratorCondition(Composite, UBTDecorator_Cooldown::StaticClass());
			if (!TestNotNull(TEXT("Condition added"), Condition))
			{
				return;
			}
			// placed by hand after the last edit: nothing links them, as after a copy or an undo the graph keeps
			UBehaviorTreeGraph* Graph = FSubsystem::GetGraph(Tree);
			UBehaviorTreeGraphNode* Loose = PlaceGraphNode<UBehaviorTreeGraphNode_Task>(*Graph, UBTTask_Wait::StaticClass());
			UBehaviorTreeGraphNode* Unknown = PlaceGraphNode<UBehaviorTreeGraphNode_Task>(*Graph, nullptr);
			Unknown->ClassData = FGraphNodeClassData(TEXT("BTT_Missing"), TEXT("/Game/Missing/BTT_Missing"), TEXT("BTT_Missing_C"), nullptr);

			const TArray<FBehaviorTreeNodeProblem> Problems = FSubsystem::GetNodeProblems(Tree);
			const TArray<FBehaviorTreeNodeProblem> Disconnected = ProblemsOfKind(Problems, EKind::Disconnected);
			auto IsReported = [&Disconnected](const UEdGraphNode* Node)
			{
				return Disconnected.ContainsByPredicate([Node](const FBehaviorTreeNodeProblem& Problem) { return Problem.GraphNode == Node; });
			};
			TestEqual(TEXT("Three disconnected"), Disconnected.Num(), 3);
			TestTrue(TEXT("Loose task"), IsReported(Loose));
			TestTrue(TEXT("Unknown class task"), IsReported(Unknown));
			TestTrue(TEXT("Unwired condition"), IsReported(Condition));
			const TArray<FBehaviorTreeNodeProblem> UnknownClass = ProblemsOfKind(Problems, EKind::UnknownClass);
			if (TestEqual(TEXT("One unknown class"), UnknownClass.Num(), 1))
			{
				TestTrue(TEXT("On the node without an instance"), UnknownClass[0].GraphNode == Unknown && UnknownClass[0].NodeInstance == nullptr);
				TestTrue(TEXT("Names the class"), UnknownClass[0].Message.Contains(TEXT("BTT_Missing class missing")));
			}
		});

		It(TEXT("Raises for a null tree, a tree with no editor graph and a graph of another class"), [this]()
		{
			ExpectRaise(TEXT("Null tree"), TEXT("BehaviorTree is null"), []()
			{
				FSubsystem::GetNodeProblems(nullptr);
			});
			UBehaviorTree* NoGraph = Sandbox->CreateTree();
			ExpectRaise(TEXT("No graph"), TEXT("has no editor graph"), [NoGraph]()
			{
				FSubsystem::GetNodeProblems(NoGraph);
			});
			UBehaviorTree* ForeignGraph = Sandbox->CreateTree();
			ForeignGraph->BTGraph = NewObject<UEdGraph>(ForeignGraph);
			ExpectRaise(TEXT("Graph of another class"), TEXT("not a Behavior Tree graph"), [ForeignGraph]()
			{
				FSubsystem::GetNodeProblems(ForeignGraph);
			});
		});
	});

	Describe(TEXT("PreviewBlackboardKeyRebindings"), [this]()
	{
		It(TEXT("Reports what the save rebinds without writing, and the save does exactly that"), [this]()
		{
			UBlackboardData* Blackboard = MakeBlackboard({ TEXT("Target"), TEXT("Flag") });
			if (!MakeTree(Blackboard))
			{
				return;
			}
			TestNotNull(TEXT("Float key added"), UBlackboardEditingSubsystem::AddKey(Blackboard, TEXT("Time"), UBlackboardKeyType_Float::StaticClass()));
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* Resets = AddBoolCondition(Wait, TEXT("Target"), /*bAllowNone*/false);
			UBTDecorator_Blackboard* Moves = AddBoolCondition(Wait, TEXT("Target"), /*bAllowNone*/true);
			UBTDecorator_Blackboard* Valid = AddBoolCondition(Wait, TEXT("Flag"), /*bAllowNone*/false);
			UBTDecorator_Cooldown* Cooldown = InstanceOf<UBTDecorator_Cooldown>(FSubsystem::AddDecorator(Wait, UBTDecorator_Cooldown::StaticClass()));
			if (!Resets || !Moves || !Valid || !TestNotNull(TEXT("Cooldown added"), Cooldown))
			{
				return;
			}
			CooldownBindingOf(*Cooldown).SetKey(TEXT("Time"));
			TestTrue(TEXT("Clean tree previews nothing"), FSubsystem::PreviewBlackboardKeyRebindings(Tree).IsEmpty());

			UBlackboardEditingSubsystem::RemoveKey(Blackboard, TEXT("Target"));
			UBlackboardEditingSubsystem::SetKeyType(Blackboard, TEXT("Time"), UBlackboardKeyType_Bool::StaticClass());
			const TArray<FBehaviorTreeKeyRebinding> Preview = FSubsystem::PreviewBlackboardKeyRebindings(Tree);
			TestEqual(TEXT("Three rebindings"), Preview.Num(), 3);
			const FBehaviorTreeKeyRebinding* ResetEntry = FindRebinding(Preview, Resets);
			const FBehaviorTreeKeyRebinding* MoveEntry = FindRebinding(Preview, Moves);
			const FBehaviorTreeKeyRebinding* CooldownEntry = FindRebinding(Preview, Cooldown);
			if (!TestNotNull(TEXT("Selector without None reported"), ResetEntry)
				|| !TestNotNull(TEXT("Selector with None reported"), MoveEntry)
				|| !TestNotNull(TEXT("Value-or-key reported"), CooldownEntry))
			{
				return;
			}
			TestEqual(TEXT("Property"), ResetEntry->SelectorProperty, FName(TEXT("BlackboardKey")));
			TestEqual(TEXT("Previous key"), ResetEntry->PreviousKey, FName(TEXT("Target")));
			TestEqual(TEXT("Reset to None"), ResetEntry->NewKey, FName(NAME_None));
			TestEqual(TEXT("Moved to the Bool key"), MoveEntry->NewKey, FName(TEXT("Flag")));
			TestEqual(TEXT("Property"), CooldownEntry->SelectorProperty, FName(TEXT("CoolDownTime")));
			TestEqual(TEXT("Reset to None"), CooldownEntry->NewKey, FName(NAME_None));
			TestTrue(TEXT("Says the type is refused"), CooldownEntry->Reason.Contains(TEXT("does not accept")));
			TestTrue(TEXT("Valid binding not reported"), FindRebinding(Preview, Valid) == nullptr);
			TestEqual(TEXT("Preview wrote nothing"), SelectorOf(*Resets).SelectedKeyName, FName(TEXT("Target")));
			TestEqual(TEXT("Preview wrote nothing to the value-or-key"), CooldownBindingOf(*Cooldown).GetKey(), FName(TEXT("Time")));

			AddExpectedMessagePlain(TEXT("is bound to key"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			if (!TestTrue(TEXT("Saved"), Sandbox->SaveDirtyPackages()))
			{
				return;
			}
			TestEqual(TEXT("Save reset the selector as previewed"), SelectorOf(*Resets).SelectedKeyName, ResetEntry->NewKey);
			TestEqual(TEXT("Save moved the selector as previewed"), SelectorOf(*Moves).SelectedKeyName, MoveEntry->NewKey);
			TestEqual(TEXT("Save reset the value-or-key as previewed"), CooldownBindingOf(*Cooldown).GetKey(), CooldownEntry->NewKey);
			TestTrue(TEXT("Nothing left to rebind"), FSubsystem::PreviewBlackboardKeyRebindings(Tree).IsEmpty());
		});

		It(TEXT("Moves to the matching key of the last blackboard up the parent chain"), [this]()
		{
			UBlackboardData* Base = MakeBlackboard({ TEXT("BaseFlag") });
			UBlackboardData* Derived = MakeBlackboard({ TEXT("DerivedFlag") }, Base);
			if (!MakeTree(Derived))
			{
				return;
			}
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* Moves = AddBoolCondition(Wait, TEXT("Gone"), /*bAllowNone*/true);
			if (!Moves)
			{
				return;
			}
			const TArray<FBehaviorTreeKeyRebinding> Preview = FSubsystem::PreviewBlackboardKeyRebindings(Tree);
			const FBehaviorTreeKeyRebinding* Entry = FindRebinding(Preview, Moves);
			if (!TestNotNull(TEXT("Reported"), Entry))
			{
				return;
			}
			TestEqual(TEXT("The parent's key wins over the tree's own blackboard's"), Entry->NewKey, FName(TEXT("BaseFlag")));
			AddExpectedMessagePlain(TEXT("is bound to key"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			if (TestTrue(TEXT("Saved"), Sandbox->SaveDirtyPackages()))
			{
				TestEqual(TEXT("Save agrees"), SelectorOf(*Moves).SelectedKeyName, Entry->NewKey);
			}
		});

		It(TEXT("Says when the save keeps an invalid key for want of a replacement"), [this]()
		{
			UBlackboardData* Blackboard = MakeBlackboard({ TEXT("Target") });
			if (!MakeTree(Blackboard))
			{
				return;
			}
			UBehaviorTreeGraphNode* Wait = FSubsystem::AddTask(RootComposite, UBTTask_Wait::StaticClass());
			UBTDecorator_Blackboard* Kept = AddBoolCondition(Wait, TEXT("Target"), /*bAllowNone*/true);
			if (!Kept)
			{
				return;
			}
			UBlackboardEditingSubsystem::RemoveKey(Blackboard, TEXT("Target"));
			const TArray<FBehaviorTreeKeyRebinding> Preview = FSubsystem::PreviewBlackboardKeyRebindings(Tree);
			const FBehaviorTreeKeyRebinding* Entry = FindRebinding(Preview, Kept);
			if (TestNotNull(TEXT("Reported"), Entry))
			{
				TestEqual(TEXT("Key kept"), Entry->NewKey, FName(TEXT("Target")));
				TestTrue(TEXT("Says so"), Entry->Reason.Contains(TEXT("keeps the key")));
			}
			AddExpectedMessagePlain(TEXT("is bound to key"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
			if (TestTrue(TEXT("Saved"), Sandbox->SaveDirtyPackages()))
			{
				TestEqual(TEXT("Save kept it"), SelectorOf(*Kept).SelectedKeyName, FName(TEXT("Target")));
				TestTrue(TEXT("Still reported after the save"), FindRebinding(FSubsystem::PreviewBlackboardKeyRebindings(Tree), Kept) != nullptr);
			}
		});

		It(TEXT("Raises for a null tree"), [this]()
		{
			ExpectRaise(TEXT("Null tree"), TEXT("BehaviorTree is null"), []()
			{
				FSubsystem::PreviewBlackboardKeyRebindings(nullptr);
			});
		});

		It(TEXT("Has nothing for a tree in the transient package, which is never saved"), [this]()
		{
			UBehaviorTree* Transient = NewObject<UBehaviorTree>(GetTransientPackage());
			TestTrue(TEXT("Empty"), FSubsystem::PreviewBlackboardKeyRebindings(Transient).IsEmpty());
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
