// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BlueprintUndoCaptureParticipant.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Logging/LogMacros.h"

DEFINE_LOG_CATEGORY_STATIC(LogBlueprintUndoCapture, Log, All);

namespace UE::EditorToolset
{
	namespace BlueprintUndoCaptureParticipant
	{
		// True when a link cannot be compiled: it is null, it ends on a pin or node
		// that is gone, or the pin at its other end does not link back.
		static bool IsBrokenLink(const UEdGraphPin& Pin, const UEdGraphPin* LinkedPin)
		{
			return !LinkedPin
				|| LinkedPin->WasTrashed()
				|| !IsValid(LinkedPin->GetOwningNodeUnchecked())
				|| !LinkedPin->LinkedTo.Contains(&Pin);
		}

		/**
		 * Remove the broken links a pin holds.
		 *
		 * A link to a pin that still exists is broken through UEdGraphPin::BreakLinkTo, which
		 * clears the snap state the two pins share. Left set, that state makes a later snap
		 * of either pin fail. BreakLinkTo expects the other pin to link back, so a link held
		 * by one side only is made two-sided first.
		 *
		 * @param Pin The pin whose links are checked.
		 * @return The number of links removed.
		 */
		static int32 DropBrokenLinks(UEdGraphPin& Pin)
		{
			int32 NumLinksDropped = Pin.LinkedTo.Remove(nullptr);
			const TArray<UEdGraphPin*> LinksToCheck = Pin.LinkedTo;
			for (UEdGraphPin* LinkedPin : LinksToCheck)
			{
				if (Pin.LinkedTo.Contains(LinkedPin) && IsBrokenLink(Pin, LinkedPin))
				{
					LinkedPin->LinkedTo.AddUnique(&Pin);
					Pin.BreakLinkTo(LinkedPin, /*bAlwaysMarkDirty=*/false);
					++NumLinksDropped;
				}
			}
			return NumLinksDropped;
		}

		// Drop what a rollback can leave broken in a Blueprint's graphs, which
		// crashes the compiler: nodes the rollback destroyed that a graph still
		// lists, null pins, and links that are null, end on a destroyed node, or are held
		// by one of their two pins only. A rollback restores a graph object by
		// object, so a change the call made without recording the object it
		// changed is left in place next to the restored objects.
		static int32 DropBrokenGraphElements(UBlueprint& Blueprint)
		{
			int32 NumDropped = 0;
			TArray<UEdGraph*> Graphs;
			Blueprint.GetAllGraphs(Graphs);
			for (UEdGraph* Graph : Graphs)
			{
				if (!IsValid(Graph))
				{
					continue;
				}
				// A destroyed node was moved out of the graph, but the graph's list
				// of nodes is only put back when the call recorded the graph.
				NumDropped += Graph->Nodes.RemoveAll([Graph](const UEdGraphNode* Node)
				{
					return !IsValid(Node) || Node->GetOuter() != Graph;
				});
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					int32 NumDroppedFromNode = Node->Pins.RemoveAll([](const UEdGraphPin* Pin)
					{
						return Pin == nullptr;
					});
					// A node can remove a pin when told its links changed, as a K2 node
					// does with an orphaned pin left with no links, so the loop walks a
					// copy and skips a pin the node has already removed.
					const TArray<UEdGraphPin*> PinsToCheck = Node->Pins;
					for (UEdGraphPin* Pin : PinsToCheck)
					{
						if (!Node->Pins.Contains(Pin))
						{
							continue;
						}
						const int32 NumLinksDropped = DropBrokenLinks(*Pin);
						// As breaking a link does, so a node whose pins take their type
						// from what they link to lets go of it.
						if (NumLinksDropped > 0)
						{
							Node->PinConnectionListChanged(Pin);
						}
						NumDroppedFromNode += NumLinksDropped;
					}
					if (NumDroppedFromNode > 0)
					{
						Node->NodeConnectionListChanged();
					}
					NumDropped += NumDroppedFromNode;
				}
			}
			return NumDropped;
		}
	}

	bool FBlueprintUndoCaptureParticipant::IsDerivedEditorState(const UObject& Object) const
	{
		return false;
	}

	void FBlueprintUndoCaptureParticipant::PostRollback(TConstArrayView<UObject*> RestoredAssets)
	{
		// A component template is reported as its generated class, so both name the Blueprint.
		TArray<UBlueprint*> Blueprints;
		for (UObject* Asset : RestoredAssets)
		{
			UBlueprint* Blueprint = Cast<UBlueprint>(Asset);
			if (!Blueprint)
			{
				if (const UBlueprintGeneratedClass* GeneratedClass =
					Cast<UBlueprintGeneratedClass>(Asset))
				{
					Blueprint = Cast<UBlueprint>(GeneratedClass->ClassGeneratedBy);
				}
			}
			if (IsValid(Blueprint))
			{
				Blueprints.AddUnique(Blueprint);
			}
		}

		// A collection would free objects a deletion marked as garbage that other pending undo
		// records still revive on restore. Saving would write the rolled-back Blueprint to disk
		// when Save on Compile is enabled.
		const EBlueprintCompileOptions CompileOptions =
			EBlueprintCompileOptions::SkipGarbageCollection | EBlueprintCompileOptions::SkipSave;
		for (UBlueprint* Blueprint : Blueprints)
		{
			const int32 NumDropped =
				BlueprintUndoCaptureParticipant::DropBrokenGraphElements(*Blueprint);
			UE_CLOGF(NumDropped > 0, LogBlueprintUndoCapture, Warning,
				"Agent undo: dropped %d node(s), pin(s) and link(s) the rollback left broken in "
				"'%ls' before recompiling it",
				NumDropped, *Blueprint->GetPathName());
			FKismetEditorUtilities::CompileBlueprint(Blueprint, CompileOptions);
		}
	}
}
