// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AnimBlueprintDslTestKit.h"

#include "Animation/AnimBlueprint.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "GraphDsl/GraphDslService.h"
#include "GraphDsl/GraphDslServiceTypes.h"
#include "UObject/GarbageCollection.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"

// Reads an Animation Blueprint with both dialects and reports what the reads changed in the asset. A read must change nothing.
namespace AnimBlueprintReadCheckTestKit
{
	struct FReadCheck
	{
		FString AnimText;
		FString BlueprintText;
		// One line for each change the reads made: a new or removed node, a changed pin, the dirty flag or the status.
		FString Changes;
	};

	struct FNodeState
	{
		FString Name;
		FString Pins;
	};

	// The Blueprint dialect's toolset is not exported, so the read goes through reflection.
	inline FGraphDslReadResult ReadWithBlueprintToolset(const FString& AssetPath)
	{
		FGraphDslReadResult Out;
		const UClass* Toolset = FindObject<UClass>(nullptr, TEXT("/Script/BlueprintToolsets.BlueprintDslToolset"));
		UFunction* Read = Toolset ? Toolset->FindFunctionByName(TEXT("Read")) : nullptr;
		FStrProperty* PathParam = Read ? CastField<FStrProperty>(Read->FindPropertyByName(TEXT("AssetPath"))) : nullptr;
		FStructProperty* ReturnParam = Read ? CastField<FStructProperty>(Read->GetReturnProperty()) : nullptr;
		if (PathParam == nullptr || ReturnParam == nullptr || ReturnParam->Struct != FGraphDslReadResult::StaticStruct())
		{
			return Out;
		}
		uint8* Params = static_cast<uint8*>(FMemory_Alloca_Aligned(Read->ParmsSize, Read->GetMinAlignment()));
		Read->InitializeStruct(Params);
		PathParam->SetPropertyValue_InContainer(Params, AssetPath);
		Toolset->GetDefaultObject()->ProcessEvent(Read, Params);
		Out = *ReturnParam->ContainerPtrToValuePtr<FGraphDslReadResult>(Params);
		Read->DestroyStruct(Params);
		return Out;
	}

	// The names, links and default values of the pins. The order of the links is not part of the asset's meaning.
	inline FString DescribePins(const UEdGraphNode& Node)
	{
		FString Out;
		for (const UEdGraphPin* Pin : Node.Pins)
		{
			if (Pin == nullptr)
			{
				continue;
			}
			TArray<FString> Links;
			for (const UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (Linked != nullptr && Linked->GetOwningNodeUnchecked() != nullptr)
				{
					Links.Add(Linked->GetOwningNodeUnchecked()->GetPathName() + TEXT(":") + Linked->PinName.ToString());
				}
			}
			Links.Sort();
			Out += FString::Printf(TEXT("%s:%s/%s/%s/%d%s=%s|%s|%s->%s;"), *Pin->PinName.ToString(), *Pin->PinType.PinCategory.ToString(), *Pin->PinType.PinSubCategory.ToString(), *GetPathNameSafe(Pin->PinType.PinSubCategoryObject.Get()),
				static_cast<int32>(Pin->PinType.ContainerType), Pin->bHidden ? TEXT(" hidden") : TEXT(""), *Pin->DefaultValue, *GetPathNameSafe(Pin->DefaultObject), *Pin->DefaultTextValue.BuildSourceString(), *FString::Join(Links, TEXT(",")));
		}
		return Out;
	}

	inline TMap<FObjectKey, FNodeState> CollectNodes(UAnimBlueprint& Blueprint)
	{
		TMap<FObjectKey, FNodeState> Nodes;
		ForEachObjectWithOuter(&Blueprint, [&Nodes](UObject* Object)
		{
			if (const UEdGraphNode* Node = Cast<UEdGraphNode>(Object))
			{
				Nodes.Add(FObjectKey(Node), { Node->GetClass()->GetName() + TEXT(" ") + Node->GetPathName(), FString::Printf(TEXT("at %d,%d "), Node->NodePosX, Node->NodePosY) + DescribePins(*Node) });
			}
			else if (Object->IsA<UEdGraph>())
			{
				Nodes.Add(FObjectKey(Object), { Object->GetClass()->GetName() + TEXT(" ") + Object->GetPathName(), FString() });
			}
		}, EGetObjectsFlags::IncludeNestedObjects, RF_NoFlags, EInternalObjectFlags::Garbage);
		return Nodes;
	}

	inline FReadCheck ReadAndCheck(UAnimBlueprint& Blueprint)
	{
		const TStrongObjectPtr<UAnimBlueprint> Keep(&Blueprint);
		const FString AssetPath = Blueprint.GetPathName();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		const TMap<FObjectKey, FNodeState> Before = CollectNodes(Blueprint);
		const bool bDirtyBefore = Blueprint.GetOutermost()->IsDirty();
		const EBlueprintStatus StatusBefore = Blueprint.Status;

		FReadCheck Check;
		const FGraphDslReadResult BlueprintRead = ReadWithBlueprintToolset(AssetPath);
		Check.BlueprintText = BlueprintRead.Dsl;
		TValueOrError<UE::GraphDsl::FGraphDslResult, UE::GraphDsl::FGraphDslError> AnimRead = UE::GraphDsl::FGraphDslService::Get().Read(AnimBlueprintDslTestKit::Domain(), AssetPath, FString(), false);
		if (AnimRead.HasValue())
		{
			Check.AnimText = AnimRead.GetValue().Dsl;
		}

		// A node that the read made and nothing holds is gone after the next collection, so look before it (UE-417392).
		const TMap<FObjectKey, FNodeState> BeforeCollection = CollectNodes(Blueprint);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		const TMap<FObjectKey, FNodeState> After = CollectNodes(Blueprint);

		// A failed read probes nothing, so it must not pass as a read that changed nothing.
		TArray<FString> Changes;
		if (BlueprintRead.Revision.IsEmpty() || AnimRead.HasError())
		{
			Changes.Add(TEXT("a read failed"));
		}
		for (const TPair<FObjectKey, FNodeState>& Node : BeforeCollection)
		{
			if (!Before.Contains(Node.Key))
			{
				Changes.Add(FString::Printf(TEXT("the read made the node %s"), *Node.Value.Name));
			}
		}
		for (const TPair<FObjectKey, FNodeState>& Node : Before)
		{
			const FNodeState* Now = After.Find(Node.Key);
			if (Now == nullptr)
			{
				Changes.Add(FString::Printf(TEXT("the read removed the node %s"), *Node.Value.Name));
			}
			else if (Now->Pins != Node.Value.Pins)
			{
				Changes.Add(FString::Printf(TEXT("the read changed the pins or the position of the node %s"), *Node.Value.Name));
			}
		}
		if (Blueprint.GetOutermost()->IsDirty() != bDirtyBefore)
		{
			Changes.Add(TEXT("the read changed the dirty flag of the package"));
		}
		if (Blueprint.Status != StatusBefore)
		{
			Changes.Add(FString::Printf(TEXT("the read changed the Blueprint status from %d to %d"), static_cast<int32>(StatusBefore), static_cast<int32>(Blueprint.Status)));
		}
		Check.Changes = FString::Join(Changes, TEXT("\n"));
		return Check;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
