// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MaterialUMSLCodeTabs.h"

#include "Containers/Ticker.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Framework/Docking/TabManager.h"
#include "IMaterialEditor.h"
#include "MaterialEditorUtilities.h"
#include "MaterialGraph/MaterialGraph.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionGraphData.h"
#include "Materials/MaterialExpressionUMSL.h"
#include "Materials/UMSLCompiler.h"
#include "MaterialEditorModule.h"
#include "Modules/ModuleManager.h"
#include "SMaterialUMSLCodeView.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"

namespace UE::MaterialUMSLCodeTabs
{

// A document tab showing the code of an expression, in the material editor editing it.
struct FCodeTab
{
	TWeakObjectPtr<UMaterialExpressionUMSL> Expression;
	TWeakPtr<IMaterialEditor> Editor;
	TWeakPtr<SDockTab> Tab;
	TWeakPtr<SMaterialUMSLCodeView> CodeView;
};

// The code tabs of all material editors, and the ticker closing those whose expression the editor no longer edits.
static TArray<FCodeTab> GCodeTabs;
static FTSTicker::FDelegateHandle GTickerHandle;
static FDelegateHandle GErrorNavigationHandle;

// Whether Editor edits Expression: whether the node of the expression is in the graph of the material the editor edits, or
// in a subgraph of it. An undo removing the expression removes its node, and a refresh of the editor replaces the graph.
static bool IsEdited(const UMaterialExpressionUMSL* Expression, const IMaterialEditor& Editor)
{
	UEdGraphNode* Node = Expression ? Expression->GetPartial<FMaterialExpressionGraphData>().GraphNode.Get() : nullptr;
	UEdGraph* Graph = Node ? Node->GetGraph() : nullptr;
	if (!Graph || !Graph->Nodes.Contains(Node))
	{
		return false;
	}
	while (UEdGraph* OuterGraph = UEdGraph::GetOuterGraph(Graph))
	{
		Graph = OuterGraph;
	}
	const UMaterial* Material = Cast<UMaterial>(Editor.GetMaterialInterface());
	return Material && Material->GetPartial<FMaterialGraphData>().MaterialGraph == Graph;
}

static bool CloseCodeTabsOfRemovedExpressions(float DeltaTime)
{
	for (int32 Index = GCodeTabs.Num() - 1; Index >= 0; --Index)
	{
		const FCodeTab CodeTab = GCodeTabs[Index];
		const TSharedPtr<SDockTab> Tab = CodeTab.Tab.Pin();
		const TSharedPtr<IMaterialEditor> Editor = CodeTab.Editor.Pin();
		if (Tab && Editor && IsEdited(CodeTab.Expression.Get(), *Editor))
		{
			continue;
		}

		// The pending code of an expression the editor no longer edits is dropped, like the other edits of what it removed.
		GCodeTabs.RemoveAt(Index);
		if (const TSharedPtr<SMaterialUMSLCodeView> CodeView = CodeTab.CodeView.Pin())
		{
			CodeView->DiscardPendingCode();
		}
		if (Tab)
		{
			Tab->RequestCloseTab();
		}
	}

	if (GCodeTabs.IsEmpty())
	{
		GTickerHandle.Reset();
		return false;
	}
	return true;
}

bool OpenCode(UMaterialExpressionUMSL& Expression, int32 Line, int32 Column)
{
	for (const FCodeTab& CodeTab : GCodeTabs)
	{
		const TSharedPtr<SDockTab> Tab = CodeTab.Tab.Pin();
		const TSharedPtr<SMaterialUMSLCodeView> CodeView = CodeTab.CodeView.Pin();
		if (Tab && CodeView && CodeTab.Expression.Get() == &Expression)
		{
			Tab->ActivateInParent(ETabActivationCause::SetDirectly);
			if (Line > 0)
			{
				CodeView->GoToLocation(Line, Column);
			}
			return true;
		}
	}

	UEdGraphNode* GraphNode = Expression.GetPartial<FMaterialExpressionGraphData>().GraphNode;
	UEdGraph* Graph = GraphNode ? GraphNode->GetGraph() : nullptr;
	const TSharedPtr<IMaterialEditor> Editor = Graph ? FMaterialEditorUtilities::GetIMaterialEditorForObject(Graph) : nullptr;
	if (!Editor || !IsEdited(&Expression, *Editor))
	{
		return false;
	}

	const TWeakObjectPtr<UMaterialExpressionUMSL> WeakExpression = &Expression;
	const TWeakPtr<IMaterialEditor> WeakEditor = Editor;
	const TSharedRef<SMaterialUMSLCodeView> CodeView = SNew(SMaterialUMSLCodeView, &Expression)
		.Material_Lambda([WeakEditor]() -> UMaterial*
		{
			const TSharedPtr<IMaterialEditor> PinnedEditor = WeakEditor.Pin();
			return PinnedEditor ? Cast<UMaterial>(PinnedEditor->GetMaterialInterface()) : nullptr;
		});

	// Closing the tab destroys the code view, which doesn't apply its pending code by itself.
	const TSharedRef<SDockTab> Tab = SNew(SDockTab)
		.TabRole(ETabRole::DocumentTab)
		.Label_Lambda([WeakExpression]()
		{
			TArray<FString> Captions;
			if (const UMaterialExpressionUMSL* Shown = WeakExpression.Get())
			{
				Shown->GetCaption(Captions);
			}
			return Captions.IsEmpty() ? FText::GetEmpty() : FText::FromString(Captions[0]);
		})
		.OnTabClosed_Lambda([WeakExpression, WeakEditor, WeakCodeView = TWeakPtr<SMaterialUMSLCodeView>(CodeView)](TSharedRef<SDockTab>)
		{
			const TSharedPtr<IMaterialEditor> PinnedEditor = WeakEditor.Pin();
			const TSharedPtr<SMaterialUMSLCodeView> PinnedCodeView = WeakCodeView.Pin();
			if (PinnedEditor && PinnedCodeView && IsEdited(WeakExpression.Get(), *PinnedEditor))
			{
				PinnedCodeView->ApplyPendingCode();
			}
		})
		[
			CodeView
		];
	Tab->SetTabIcon(FAppStyle::GetBrush(TEXT("GraphEditor.SubGraph_16x")));
	if (Line > 0)
	{
		CodeView->GoToLocation(Line, Column);
	}

	// Next to the graphs, the documents of the editor.
	Editor->GetTabManager()->InsertNewDocumentTab(TEXT("Document"), TEXT("MaterialUMSLCode"), FTabManager::FLiveTabSearch(), Tab);

	GCodeTabs.Add({ .Expression = WeakExpression, .Editor = WeakEditor, .Tab = Tab, .CodeView = CodeView });
	if (!GTickerHandle.IsValid())
	{
		GTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&CloseCodeTabsOfRemovedExpressions));
	}
	return true;
}

// Opens the code of a UMSL expression at its compile error Error, e.g. "at 3:17: ...", if the error is located in it.
static void OnExpressionErrorActivated(UMaterialExpression* Expression, const FString& Error)
{
	UMaterialExpressionUMSL* UMSL = Cast<UMaterialExpressionUMSL>(Expression);
	int32 Line = 0;
	int32 Column = 0;
	if (UMSL && FUMSLCompiler::TryGetErrorLocation(Error, Line, Column))
	{
		OpenCode(*UMSL, Line, Column);
	}
}

void RegisterErrorNavigation()
{
	GErrorNavigationHandle = IMaterialEditorModule::Get().OnExpressionErrorActivated().AddStatic(&OnExpressionErrorActivated);
}

void UnregisterErrorNavigation()
{
	if (FModuleManager::Get().IsModuleLoaded("MaterialEditor"))
	{
		IMaterialEditorModule::Get().OnExpressionErrorActivated().Remove(GErrorNavigationHandle);
	}
	GErrorNavigationHandle.Reset();
}

void CloseCodeTabs()
{
	if (GTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(GTickerHandle);
		GTickerHandle.Reset();
	}

	// Closing a tab runs its OnTabClosed, which applies its pending code.
	const TArray<FCodeTab> CodeTabs = MoveTemp(GCodeTabs);
	GCodeTabs.Reset();
	for (const FCodeTab& CodeTab : CodeTabs)
	{
		if (const TSharedPtr<SDockTab> Tab = CodeTab.Tab.Pin())
		{
			Tab->RequestCloseTab();
		}
	}
}

} // namespace UE::MaterialUMSLCodeTabs
