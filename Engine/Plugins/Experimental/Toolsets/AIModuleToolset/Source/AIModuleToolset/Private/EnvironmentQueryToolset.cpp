// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EnvironmentQueryToolset.h"

#include "AIGraphTypes.h"
#include "AIToolsetUtils.h"
#include "AssetToolsModule.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_EnvironmentQuery.h"
#include "EnvironmentQuery/EnvQuery.h"
#include "EnvironmentQuery/EnvQueryContext.h"
#include "EnvironmentQuery/EnvQueryGenerator.h"
#include "EnvironmentQuery/EnvQueryNode.h"
#include "EnvironmentQuery/EnvQueryOption.h"
#include "EnvironmentQuery/EnvQueryTest.h"
#include "EnvironmentQueryFactory.h"
#include "EnvironmentQueryGraph.h"
#include "EnvironmentQueryGraphNode.h"
#include "EnvironmentQueryGraphNode_Option.h"
#include "EnvironmentQueryGraphNode_Root.h"
#include "EnvironmentQueryGraphNode_Test.h"
#include "IAssetTools.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Modules/ModuleManager.h"
#include "ScopedTransaction.h"
#include "ToolsetRegistry/ToolsetLibrary.h"
#include "UObject/UObjectHash.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(EnvironmentQueryToolset)

#define LOCTEXT_NAMESPACE "EnvironmentQueryToolset"

using namespace UE::AIModuleToolset::Graph;

namespace
{
	constexpr float OptionXSpacing = 400.0f;

	UEnvironmentQueryGraph* GetEQSGraph(UEnvQuery* Query)
	{
		return Query ? Cast<UEnvironmentQueryGraph>(Query->EdGraph) : nullptr;
	}

	UEnvironmentQueryGraphNode_Root* GetRoot(UEnvQuery* Query)
	{
		UEnvironmentQueryGraph* Graph = GetEQSGraph(Query);
		if (!Graph)
		{
			return nullptr;
		}
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			if (UEnvironmentQueryGraphNode_Root* Root = Cast<UEnvironmentQueryGraphNode_Root>(Node))
			{
				return Root;
			}
		}
		return nullptr;
	}

	/** Returns the query's editor graph, first building it as FEnvironmentQueryEditor::SpawnTab_UpdateGraph does when a query without one is opened. */
	UEnvironmentQueryGraph* GetOrCreateEQSGraph(UEnvQuery* Query)
	{
		if (UEnvironmentQueryGraph* Graph = GetEQSGraph(Query))
		{
			return Graph;
		}
		UEnvironmentQueryGraph* MyGraph = NewObject<UEnvironmentQueryGraph>(Query, NAME_None, RF_Transactional);
		Query->EdGraph = MyGraph;

		const UEdGraphSchema* Schema = MyGraph->GetSchema();
		Schema->CreateDefaultNodesForGraph(*MyGraph);
		MyGraph->OnCreated();
		MyGraph->Initialize();
		return MyGraph;
	}

	/** Returns the query's root node; raises and returns null for a null query, a query without an editor graph, or a graph without a root node. */
	UEnvironmentQueryGraphNode_Root* GetRootOrRaise(UEnvQuery* Query, const TCHAR* FunctionName)
	{
		if (!Query)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s: Query is null."), FunctionName));
			return nullptr;
		}
		if (!GetEQSGraph(Query))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: %s has no editor graph yet (created by EnvironmentQueryFactory and never opened in the EQS editor); AddOption or opening it in the EQS editor creates one."),
				FunctionName, *Query->GetName()));
			return nullptr;
		}
		UEnvironmentQueryGraphNode_Root* Root = GetRoot(Query);
		if (!Root)
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(
				TEXT("%s: %s's editor graph has no root node; open it in the EQS editor to repair it."), FunctionName, *Query->GetName()));
			return nullptr;
		}
		return Root;
	}

	/** Returns the root's option nodes, ordered as they appear on its output pin. */
	TArray<UEnvironmentQueryGraphNode*> GetOrderedOptions(UEnvironmentQueryGraphNode_Root* Root)
	{
		TArray<UEnvironmentQueryGraphNode*> Result;
		UEdGraphPin* OutPin = FindPin(Root, EGPD_Output);
		if (!OutPin)
		{
			return Result;
		}
		Result.Reserve(OutPin->LinkedTo.Num());
		for (UEdGraphPin* LinkedPin : OutPin->LinkedTo)
		{
			if (LinkedPin)
			{
				if (UEnvironmentQueryGraphNode_Option* Option = Cast<UEnvironmentQueryGraphNode_Option>(LinkedPin->GetOwningNode()))
				{
					Result.Add(Option);
				}
			}
		}
		return Result;
	}

	/** Computes an X position that, when sorted with existing options' X, lands at TargetIndex. */
	float ComputeOptionXPosition(UEnvironmentQueryGraphNode_Root* Root, int32 TargetIndex)
	{
		TArray<UEnvironmentQueryGraphNode*> Siblings = GetOrderedOptions(Root);
		const int32 Count = Siblings.Num();
		const float RootX = static_cast<float>(Root->NodePosX);

		if (Count == 0)
		{
			return RootX;
		}
		// Options are ordered by X, so -1 (and anything past the end) maps to the rightmost slot to
		// append; only an explicit 0 prepends.
		if (TargetIndex < 0 || TargetIndex >= Count)
		{
			return static_cast<float>(Siblings[Count - 1]->NodePosX) + OptionXSpacing;
		}
		if (TargetIndex == 0)
		{
			return static_cast<float>(Siblings[0]->NodePosX) - OptionXSpacing;
		}
		const float Left = static_cast<float>(Siblings[TargetIndex - 1]->NodePosX);
		const float Right = static_cast<float>(Siblings[TargetIndex]->NodePosX);
		return 0.5f * (Left + Right);
	}

	// Move a test to Index within its option's SubNodes list, the single order that drives the built
	// query (UpdateAsset assigns TestOrder from this position). Index is the final array slot; a
	// negative Index, or one past the end, appends.
	void MoveTestInBucket(UEnvironmentQueryGraphNode* Option, UAIGraphNode* Test, int32 Index)
	{
		const int32 CurrentIdx = Option->SubNodes.IndexOfByKey(Test);
		if (CurrentIdx == INDEX_NONE)
		{
			return;
		}
		Option->SubNodes.RemoveAt(CurrentIdx);
		const int32 Count = Option->SubNodes.Num();
		const int32 Target = (Index < 0 || Index > Count) ? Count : Index;
		Option->SubNodes.Insert(Test, Target);
	}

	/** Records the graph and the query an edit of Option changes, and what UEnvironmentQueryGraph::UpdateAsset then rewrites for it: the query's option list, Option's runtime test list and its tests' TestOrder. Option is null for an edit that only changes the option list; the root's pin links are left to the caller. */
	void ModifyForRebuild(UEnvironmentQueryGraph& Graph, UEnvironmentQueryGraphNode* Option)
	{
		Graph.Modify();
		if (UObject* Query = Graph.GetOuter())
		{
			Query->Modify();
		}
		if (!Option)
		{
			return;
		}
		Option->Modify();
		if (Option->NodeInstance)
		{
			Option->NodeInstance->Modify();
		}
		for (UAIGraphNode* Test : Option->SubNodes)
		{
			if (Test && Test->NodeInstance)
			{
				Test->NodeInstance->Modify();
			}
		}
	}
}

// ------------------------------------------------------------------ //
// Asset
// ------------------------------------------------------------------ //

UEnvQuery* UEnvironmentQueryToolset::CreateEnvironmentQuery(const FDirectoryPath& FolderPath, const FString& AssetName)
{
	if (FolderPath.Path.IsEmpty() || AssetName.IsEmpty())
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("CreateEnvironmentQuery: FolderPath and AssetName are required."));
		return nullptr;
	}

	if (!UToolsetLibrary::ValidateAssetPath(FolderPath.Path))
	{
		return nullptr;
	}

	FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools");
	UEnvironmentQueryFactory* Factory = NewObject<UEnvironmentQueryFactory>();
	UObject* NewAsset = AssetToolsModule.Get().CreateAsset(AssetName, FolderPath.Path, UEnvQuery::StaticClass(), Factory);
	UEnvQuery* Query = Cast<UEnvQuery>(NewAsset);
	if (!Query)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("CreateEnvironmentQuery: could not create %s in %s (for example an asset of that name may already exist; see the output log)."),
			*AssetName, *FolderPath.Path));
		return nullptr;
	}

	// Mirror FEnvironmentQueryEditor::SpawnTab_UpdateGraph's fresh-graph setup so the asset is
	// editable immediately without needing the EQS editor window to be opened.
	GetOrCreateEQSGraph(Query);

	Query->MarkPackageDirty();
	return Query;
}

UEnvironmentQueryGraphNode* UEnvironmentQueryToolset::GetRootGraphNode(UEnvQuery* Query)
{
	return GetRootOrRaise(Query, TEXT("GetRootGraphNode"));
}

// ------------------------------------------------------------------ //
// Options
// ------------------------------------------------------------------ //

UEnvironmentQueryGraphNode* UEnvironmentQueryToolset::AddOption(UEnvQuery* Query, TSubclassOf<UEnvQueryGenerator> GeneratorClass, int32 Index)
{
	if (!Query)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddOption: Query is null."));
		return nullptr;
	}
	if (!IsPlaceableClass(*GeneratorClass, UEnvQueryGenerator::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddOption: %s is not a placeable generator; pass a concrete UEnvQueryGenerator subclass."),
			*GetNameSafe(*GeneratorClass)));
		return nullptr;
	}
	FScopedTransaction Transaction(LOCTEXT("AddOption", "Add EQS Option"));
	Query->Modify();
	// a write builds the editor graph a query made by EnvironmentQueryFactory lacks, as opening it in the EQS editor does
	UEnvironmentQueryGraph* Graph = GetOrCreateEQSGraph(Query);
	UEnvironmentQueryGraphNode_Root* Root = GetRootOrRaise(Query, TEXT("AddOption"));
	if (!Root)
	{
		return nullptr;
	}
	UEdGraphPin* RootOut = FindPin(Root, EGPD_Output);
	if (!RootOut)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddOption: %s's root node has no output pin; open it in the EQS editor to repair it."), *Query->GetName()));
		return nullptr;
	}
	ModifyForRebuild(*Graph, nullptr);
	Root->Modify();

	const float TargetX = ComputeOptionXPosition(Root, Index);

	UEnvironmentQueryGraphNode_Option* Option = NewObject<UEnvironmentQueryGraphNode_Option>(Graph, NAME_None, RF_Transactional);
	Option->ClassData = FGraphNodeClassData(*GeneratorClass, FString());
	Option->CreateNewGuid();
	Graph->AddNode(Option, /*bUserAction*/false, /*bSelectNewNode*/false);
	Option->PostPlacedNewNode();
	Option->AllocateDefaultPins();

	Option->NodePosX = static_cast<int32>(TargetX);
	Option->NodePosY = Root->NodePosY + 100;

	if (UEdGraphPin* OptionIn = FindPin(Option, EGPD_Input))
	{
		RootOut->MakeLinkTo(OptionIn);
	}

	Graph->NotifyGraphChanged();
	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
	return Option;
}

void UEnvironmentQueryToolset::MoveOption(UEnvQuery* Query, UEnvironmentQueryGraphNode* Option, int32 NewIndex)
{
	if (!Option)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("MoveOption: Option is null."));
		return;
	}
	UEnvironmentQueryGraph* Graph = GetEQSGraph(Query);
	UEnvironmentQueryGraphNode_Root* Root = GetRootOrRaise(Query, TEXT("MoveOption"));
	if (!Root)
	{
		return;
	}
	TArray<UEnvironmentQueryGraphNode*> Siblings = GetOrderedOptions(Root);
	const int32 CurrentIndex = Siblings.IndexOfByKey(Option);
	if (CurrentIndex == INDEX_NONE)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("MoveOption: %s is not an option of %s."), *GetNameSafe(Option), *GetNameSafe(Query)));
		return;
	}
	// Compute the X position without the option being considered.
	Siblings.RemoveAt(CurrentIndex);
	const int32 Count = Siblings.Num();
	const int32 ClampedTarget = FMath::Clamp(NewIndex, 0, Count);

	float TargetX;
	if (Count == 0)
	{
		TargetX = static_cast<float>(Root->NodePosX);
	}
	else if (ClampedTarget == 0)
	{
		TargetX = static_cast<float>(Siblings[0]->NodePosX) - OptionXSpacing;
	}
	else if (ClampedTarget >= Count)
	{
		TargetX = static_cast<float>(Siblings[Count - 1]->NodePosX) + OptionXSpacing;
	}
	else
	{
		const float Left = static_cast<float>(Siblings[ClampedTarget - 1]->NodePosX);
		const float Right = static_cast<float>(Siblings[ClampedTarget]->NodePosX);
		TargetX = 0.5f * (Left + Right);
	}

	FScopedTransaction Transaction(LOCTEXT("MoveOption", "Move EQS Option"));
	ModifyForRebuild(*Graph, Option);
	// UpdateAsset re-sorts the root's output pin links by X
	Root->Modify();
	Option->NodePosX = static_cast<int32>(TargetX);
	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
}

void UEnvironmentQueryToolset::RemoveOption(UEnvironmentQueryGraphNode* Option)
{
	if (!Option)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveOption: Option is null."));
		return;
	}
	if (Option->IsA(UEnvironmentQueryGraphNode_Root::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveOption: cannot remove the root node."));
		return;
	}
	if (!Option->IsA(UEnvironmentQueryGraphNode_Option::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("RemoveOption: %s is not an option node; RemoveTest removes a test."), *Option->GetName()));
		return;
	}
	UEnvironmentQueryGraph* Graph = Cast<UEnvironmentQueryGraph>(Option->GetGraph());
	if (!Graph)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("RemoveOption: %s is not in an Environment Query graph."), *Option->GetName()));
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("RemoveOption", "Remove EQS Option"));
	ModifyForRebuild(*Graph, nullptr);
	Option->Modify();
	if (UEnvironmentQueryGraphNode_Root* Root = GetRoot(Cast<UEnvQuery>(Graph->GetOuter())))
	{
		Root->Modify();
	}
	Option->DestroyNode();

	Graph->NotifyGraphChanged();
	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
}

TArray<UEnvironmentQueryGraphNode*> UEnvironmentQueryToolset::GetOptionGraphNodes(UEnvQuery* Query)
{
	UEnvironmentQueryGraphNode_Root* Root = GetRootOrRaise(Query, TEXT("GetOptionGraphNodes"));
	return Root ? GetOrderedOptions(Root) : TArray<UEnvironmentQueryGraphNode*>();
}

// ------------------------------------------------------------------ //
// Tests
// ------------------------------------------------------------------ //

UEnvironmentQueryGraphNode* UEnvironmentQueryToolset::AddTest(UEnvironmentQueryGraphNode* Option, TSubclassOf<UEnvQueryTest> TestClass, int32 Index)
{
	if (!Option)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddTest: Option graph node is null."));
		return nullptr;
	}
	if (!Option->IsA(UEnvironmentQueryGraphNode_Option::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("AddTest: Tests can only be added to an option node."));
		return nullptr;
	}
	if (!IsPlaceableClass(*TestClass, UEnvQueryTest::StaticClass()))
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(
			TEXT("AddTest: %s is not a placeable test; pass a concrete UEnvQueryTest subclass."),
			*GetNameSafe(*TestClass)));
		return nullptr;
	}
	UEnvironmentQueryGraph* Graph = Cast<UEnvironmentQueryGraph>(Option->GetGraph());
	if (!Graph)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("AddTest: %s is not in an Environment Query graph."), *Option->GetName()));
		return nullptr;
	}

	FScopedTransaction Transaction(LOCTEXT("AddTest", "Add EQS Test"));
	ModifyForRebuild(*Graph, Option);
	UEnvironmentQueryGraphNode_Test* Test = NewObject<UEnvironmentQueryGraphNode_Test>(Graph, NAME_None, RF_Transactional);
	Test->ClassData = FGraphNodeClassData(*TestClass, FString());
	Option->AddSubNode(Test, Graph);
	MoveTestInBucket(Option, Test, Index);

	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
	return Test;
}

void UEnvironmentQueryToolset::MoveTest(UEnvironmentQueryGraphNode* Option, UEnvironmentQueryGraphNode* Test, int32 Index)
{
	if (!Option || !Test)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("MoveTest: Option or Test is null."));
		return;
	}
	UEnvironmentQueryGraph* Graph = Cast<UEnvironmentQueryGraph>(Option->GetGraph());
	if (!Graph)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("MoveTest: %s is not in an Environment Query graph."), *Option->GetName()));
		return;
	}
	if (!Option->SubNodes.Contains(Test))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("MoveTest: Test is not a test of Option."));
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("MoveTest", "Move EQS Test"));
	ModifyForRebuild(*Graph, Option);
	MoveTestInBucket(Option, Test, Index);

	Graph->NotifyGraphChanged();
	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
}

void UEnvironmentQueryToolset::RemoveTest(UEnvironmentQueryGraphNode* Option, UEnvironmentQueryGraphNode* Test)
{
	if (!Option || !Test)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveTest: Option or Test is null."));
		return;
	}
	UEnvironmentQueryGraph* Graph = Cast<UEnvironmentQueryGraph>(Option->GetGraph());
	if (!Graph)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("RemoveTest: %s is not in an Environment Query graph."), *Option->GetName()));
		return;
	}
	if (!Option->SubNodes.Contains(Test))
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("RemoveTest: Test is not a test of Option."));
		return;
	}
	FScopedTransaction Transaction(LOCTEXT("RemoveTest", "Remove EQS Test"));
	ModifyForRebuild(*Graph, Option);
	Test->Modify();
	Option->RemoveSubNode(Test);
	Test->DestroyNode();

	Graph->NotifyGraphChanged();
	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
}

void UEnvironmentQueryToolset::SetTestEnabled(UEnvironmentQueryGraphNode* Test, bool bEnabled)
{
	UEnvironmentQueryGraphNode_Test* TestNode = Cast<UEnvironmentQueryGraphNode_Test>(Test);
	if (!TestNode)
	{
		UKismetSystemLibrary::RaiseScriptError(TEXT("SetTestEnabled: node is not a test."));
		return;
	}
	UEnvironmentQueryGraph* Graph = Cast<UEnvironmentQueryGraph>(TestNode->GetGraph());
	if (!Graph)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("SetTestEnabled: %s is not in an Environment Query graph."), *TestNode->GetName()));
		return;
	}
	FScopedTransaction Transaction(LOCTEXT("SetTestEnabled", "Set EQS Test Enabled"));
	ModifyForRebuild(*Graph, Cast<UEnvironmentQueryGraphNode>(TestNode->ParentNode));
	TestNode->Modify();
	TestNode->bTestEnabled = bEnabled;

	Graph->UpdateAsset();
	Graph->MarkPackageDirty();
}

TArray<UEnvironmentQueryGraphNode*> UEnvironmentQueryToolset::GetTestGraphNodes(UEnvironmentQueryGraphNode* Option)
{
	TArray<UEnvironmentQueryGraphNode*> Result;
	if (Option)
	{
		Result.Reserve(Option->SubNodes.Num());
		for (UAIGraphNode* SubNode : Option->SubNodes)
		{
			if (UEnvironmentQueryGraphNode* Test = Cast<UEnvironmentQueryGraphNode>(SubNode))
			{
				Result.Add(Test);
			}
		}
	}
	return Result;
}

// ------------------------------------------------------------------ //
// Read
// ------------------------------------------------------------------ //

UEnvQueryGenerator* UEnvironmentQueryToolset::GetGenerator(UEnvironmentQueryGraphNode* Option)
{
	UEnvQueryOption* OptionInstance = Option ? Cast<UEnvQueryOption>(Option->NodeInstance) : nullptr;
	return OptionInstance ? OptionInstance->Generator : nullptr;
}

UEnvQueryOption* UEnvironmentQueryToolset::GetOptionInstance(UEnvironmentQueryGraphNode* Option)
{
	return Option ? Cast<UEnvQueryOption>(Option->NodeInstance) : nullptr;
}

UEnvQueryTest* UEnvironmentQueryToolset::GetTestInstance(UEnvironmentQueryGraphNode* Test)
{
	return Test ? Cast<UEnvQueryTest>(Test->NodeInstance) : nullptr;
}

bool UEnvironmentQueryToolset::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}

#undef LOCTEXT_NAMESPACE
