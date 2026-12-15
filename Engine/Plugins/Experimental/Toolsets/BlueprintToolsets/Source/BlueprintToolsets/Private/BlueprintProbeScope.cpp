// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BlueprintProbeScope.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectGlobals.h"

namespace UE::BlueprintToolsets
{
	FBlueprintProbeScope::FBlueprintProbeScope(UBlueprint& InBlueprint)
		: Blueprint(InBlueprint)
		, StatusBefore(InBlueprint.Status)
	{
		const UPackage* Package = Blueprint.GetOutermost();
		bWasDirty = Package && Package->IsDirty();
		// A spawn marks the Blueprint modified: a property change notice (the thumbnail manager then loads the preview mesh) and, for
		// a structural node, a skeleton compile. Both are skipped while the Blueprint is being created; the destructor restores the status.
		Blueprint.Status = BS_BeingCreated;

		// Graphs the Blueprint holds, and also graphs it only outers, so that the destructor can tell scratch graphs apart.
		ForEachObjectWithOuter(&Blueprint, [this](UObject* Object)
		{
			if (const UEdGraph* Graph = Cast<UEdGraph>(Object))
			{
				GraphsBefore.Add(Graph);
			}
		}, EGetObjectsFlags::None);
		TArray<UEdGraph*> Graphs;
		Blueprint.GetAllGraphs(Graphs);
		for (const UEdGraph* Graph : Graphs)
		{
			GraphsBefore.Add(Graph);
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				NodesBefore.Add(Node);
				if (Node != nullptr)
				{
					PositionsBefore.Emplace(Node, FIntPoint(Node->NodePosX, Node->NodePosY));
				}
			}
			// Also nodes the graph outers but does not list, so that the destructor moves out only the nodes of this probe.
			ForEachObjectWithOuter(Graph, [this](UObject* Object)
			{
				if (const UEdGraphNode* Node = Cast<UEdGraphNode>(Object))
				{
					NodesBefore.Add(Node);
				}
			}, EGetObjectsFlags::None);
		}
	}

	FBlueprintProbeScope::~FBlueprintProbeScope()
	{
		TArray<UEdGraph*> Graphs;
		Blueprint.GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (!GraphsBefore.Contains(Graph))
			{
				continue;
			}
			// Copied because removal mutates the graph's node array.
			for (UEdGraphNode* Node : TArray<UEdGraphNode*>(Graph->Nodes))
			{
				if (Node != nullptr && !NodesBefore.Contains(Node))
				{
					FBlueprintEditorUtils::RemoveNode(&Blueprint, Node, /*bDontRecompile*/ true);
				}
			}
			// A removed node stays in its graph's outer chain until the next garbage collection, and so does the node of a create
			// that fails after its spawn; move each node of this probe out of the asset.
			TArray<UEdGraphNode*> Dropped;
			ForEachObjectWithOuter(Graph, [this, &Dropped](UObject* Object)
			{
				UEdGraphNode* Node = Cast<UEdGraphNode>(Object);
				if (Node != nullptr && !NodesBefore.Contains(Node))
				{
					Dropped.Add(Node);
				}
			}, EGetObjectsFlags::None);
			// A node such as an Anim Getter stays bound to Blueprint delegates until it is destroyed; as garbage it no longer receives them.
			for (UEdGraphNode* Node : Dropped)
			{
				Node->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
				Node->MarkAsGarbage();
			}
		}
		// Removing a node can take its bound graph with it, so ask again which graphs are left.
		Graphs.Reset();
		Blueprint.GetAllGraphs(Graphs);
		for (UEdGraph* Graph : Graphs)
		{
			if (!GraphsBefore.Contains(Graph))
			{
				FBlueprintEditorUtils::RemoveGraph(&Blueprint, Graph);
			}
		}

		// A new node or a compile can make a graph outered to the Blueprint that GetAllGraphs does not list, such as the macro clone that infers wildcard types; move it out of the asset.
		TArray<UEdGraph*> Scratch;
		ForEachObjectWithOuter(&Blueprint, [this, &Scratch](UObject* Object)
		{
			UEdGraph* Graph = Cast<UEdGraph>(Object);
			if (Graph != nullptr && !GraphsBefore.Contains(Graph))
			{
				Scratch.Add(Graph);
			}
		}, EGetObjectsFlags::None);
		for (UEdGraph* Graph : Scratch)
		{
			Graph->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		}

		// Creating an entry the Blueprint already has returns that node and places it at the probe position.
		for (const TPair<TWeakObjectPtr<UEdGraphNode>, FIntPoint>& Before : PositionsBefore)
		{
			if (UEdGraphNode* Node = Before.Key.Get())
			{
				Node->NodePosX = Before.Value.X;
				Node->NodePosY = Before.Value.Y;
			}
		}

		Blueprint.Status = StatusBefore;
		if (UPackage* Package = Blueprint.GetOutermost())
		{
			Package->SetDirtyFlag(bWasDirty);
		}
	}
}
