// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/GraphCompiler.h"

#if WITH_EDITOR
#include "Algo/AllOf.h"
#include "Assets/AssetTypes.h"
#include "Bounded.h"
#include "Editor.h"
#include "Entity.h"
#include "EntityContainerInterface.h"
#include "EntityStreamingLog.h"
#include "HAL/FileManager.h"
#include "ProfilingDebugging/ScopedTimers.h"
#include "StreamingComponent.h"
#include "TransformEntityComponent.h"
#include "TreeParser.h"
#include "UObject/UObjectIterator.h"

namespace UE::EntityStreaming::Private
{
	// Uses the full subpath: prefab children keep their archetype leaf names, so the leaf name alone repeats across instances.
	static FGuid MakeEntityNodeGuid(const FSoftObjectPath& EntityPath)
	{
		return FGuid::NewDeterministicGuid(EntityPath.GetSubPathString());
	}
}

FGraphCompiler::FGraphCompiler(FTopLevelAssetPath InWorld, const FParams& InParams)
	: Timestamp(FDateTime::Now())
	, World(InWorld)
	, Params(InParams)
{}

bool FGraphCompiler::Compile()
{
	{
		UE_SCOPED_TIMER(TEXT("FGraphCompiler::Compile::Compile"), LogEntityStreaming, Log);

		FFrontEnd FrontEnd;
		if (!FrontEnd.ParseGraph(World, Params))
		{
			return false;
		}

		IGT = FrontEnd.GetIntermediateGraphTree();
	}

	return ProcessIntermediateGraphTree();
}

FGuid FGraphCompiler::ComputeCellGuid(const FCellNode& InCellNode)
{
	// Sorted: FGuid::Combine depends on the order of its arguments, so sorting makes the cell Guid independent of visiting/entity order.
	TArray<FGuid> RootEntityGuids;
	RootEntityGuids.Reserve(InCellNode.Entities.Num());
	for (const FCellNode::FEntity& Entity : InCellNode.Entities)
	{
		RootEntityGuids.Add(UE::EntityStreaming::Private::MakeEntityNodeGuid(Entity.Path));
	}
	RootEntityGuids.Sort();

	FGuid CellGuid;
	for (const FGuid& RootEntityGuid : RootEntityGuids)
	{
		CellGuid = FGuid::CombineValid(CellGuid, RootEntityGuid);
	}
	return CellGuid;
}

bool FGraphCompiler::ProcessIntermediateGraphTree()
{
	CompiledGraphTree.Reset();

	if (IGT.IsEmpty())
	{
		return true;
	}

	{
		UE_SCOPED_TIMER(TEXT("FGraphCompiler::Compile::RunProcessors"), LogEntityStreaming, Log);
		for (IProcessor* Processor : Params.Processors)
		{
			Processor->Execute(*this, IGT);
		}
	}

	{
		UE_SCOPED_TIMER(TEXT("FGraphCompiler::Compile::DetectCycles"), LogEntityStreaming, Log);

		// Detect cycles in the graph
		FGraphCompiler::FIGTParserProfile IGTParserProfile(IGT);

		for (int32 RootNodeIndex : GetRootNodeIndices(IGT))
		{
			TArray<int32> ParentStack;
			TSet<TPair<int32, int32>> VertexEdgeVisit;
			UE::FTreeParser::ParseRooted(
				RootNodeIndex,
				IGTParserProfile,
				[&VertexEdgeVisit, &ParentStack](int32 NodeIndex)
				{
					if (ParentStack.Num())
					{
						bool bWasAlreadyInSet;
						VertexEdgeVisit.Add({ ParentStack.Top(), NodeIndex }, &bWasAlreadyInSet);
						check(!bWasAlreadyInSet);
					}

					ParentStack.Push(NodeIndex);
					return UE::FTreeParser::EParseAction::Continue;
				},
				[&VertexEdgeVisit, &ParentStack](int32 NodeIndex)
				{
					verify(ParentStack.Pop() == NodeIndex);
					if (ParentStack.Num())
					{
						verify(VertexEdgeVisit.Remove({ ParentStack.Top(), NodeIndex }));
					}
					return UE::FTreeParser::EParseAction::Continue;
				});
		}
	}

	{
		UE_SCOPED_TIMER(TEXT("FGraphCompiler::Compile::ComputeCellGuids"), LogEntityStreaming, Log);
		CompiledGraphTree.Reserve(IGT.Num());
		for (FCellNode& CellNode : IGT)
		{
			FCompiledCellNode& CompiledNode = CompiledGraphTree.AddDefaulted_GetRef();
			static_cast<FCellNode&>(CompiledNode) = MoveTemp(CellNode);
			CompiledNode.Guid = ComputeCellGuid(CompiledNode);
		}
		IGT.Empty();
	}

	// Perform various, potentially slow but fatal validations
	{
		UE_SCOPED_TIMER(TEXT("FGraphCompiler::Compile::Validations"), LogEntityStreaming, Log);

		TSet<FGuid> SeenGuids;
		SeenGuids.Reserve(CompiledGraphTree.Num());

		for (int32 NodeIndex = 0; NodeIndex < CompiledGraphTree.Num(); NodeIndex++)
		{
			const FCompiledCellNode& CellNode = CompiledGraphTree[NodeIndex];
			check(CellNode.Guid.IsValid());
			bool bDuplicateGuid = false;
			SeenGuids.Add(CellNode.Guid, &bDuplicateGuid);
			check(!bDuplicateGuid);

			for (int32 DependentIndex : CellNode.Dependents)
			{
				check(!CellNode.Prerequisites.Contains(DependentIndex));
				const FCompiledCellNode& CellDependentNode = CompiledGraphTree[DependentIndex];
				check(!CellDependentNode.Dependents.Contains(NodeIndex));
				check(CellDependentNode.Prerequisites.Contains(NodeIndex));
				check(CellNode.Bounds.IsInsideOrOn(CellDependentNode.Bounds));
				check(CellDependentNode.bIsSpatial || !CellNode.bIsSpatial);
			}

			// Every entity container is a root node
			if (CellNode.Prerequisites.IsEmpty())
			{
				check(CellNode.Entities.Num() == 1);
				check(CellNode.InnerEntities.IsEmpty());
			}
			else
			{
				for (int32 PrerequisiteIndex : CellNode.Prerequisites)
				{
					check(!CellNode.Dependents.Contains(PrerequisiteIndex));
					const FCompiledCellNode& CellPrerequisiteNode = CompiledGraphTree[PrerequisiteIndex];
					check(CellPrerequisiteNode.Dependents.Contains(NodeIndex));
					check(!CellPrerequisiteNode.Prerequisites.Contains(NodeIndex));
					check(CellPrerequisiteNode.Bounds.IsInsideOrOn(CellNode.Bounds));
					check(CellNode.bIsSpatial || !CellPrerequisiteNode.bIsSpatial);
				}
			}
		}
	}

	return true;
}

const FGraphCompiler::FCompiledGraphTree& FGraphCompiler::GetCompiledGraphTree() const
{
	return CompiledGraphTree;
}

bool FGraphCompiler::FFrontEnd::ParseGraph(FTopLevelAssetPath InWorld, const FParams& InParams)
{
	UWorld* WorldAsset = nullptr;
	{
		// Make sure to resolve the main world, not the duplicated one
		FTemporaryPlayInEditorIDOverride PIEOverride(INDEX_NONE);

		// Resolve the already loaded world
		FSoftObjectPath WorldPath(InWorld);
		WorldAsset = CastChecked<UWorld>(WorldPath.ResolveObject(), ECastCheckedType::NullAllowed);
	}

	if (!WorldAsset)
	{
		return false;
	}

	const UPackage* WorldPackage = WorldAsset->GetPackage();

	// Parse all actors, gather entity containers and parse their contained entities
	for (AActor* Actor : WorldAsset->PersistentLevel->Actors)
	{
		if (IsValid(Actor))
		{
			if (IEntityContainerInterface* EntityContainerInterface = Cast<IEntityContainerInterface>(Actor))
			{
				TNotNull<verse::entity*> Entity = EntityContainerInterface->GetContainedEntity();
				ParseEntity(Entity, INDEX_NONE);
			}
		}
	}

	// Resolve referenced entities
	for (TPair<int32, TArray<const verse::entity*>> EntityReferencesToResolve : EntityReferencesUnresolvedMap)
	{
		const int32 EntityReferencerIndex = EntityReferencesToResolve.Key;
		for (const verse::entity* EntityReferenceToResolve : EntityReferencesToResolve.Value)
		{
			EntityDescs[EntityReferencerIndex].EntityReferences.Add(EntityIndexMap.FindChecked(EntityReferenceToResolve));
		}
	}

	// Generate the intermediate graph tree representation
	GenerateNodes();

	// Cleanup
	for (TObjectIterator<UObjectRedirector> RedirectorIt; RedirectorIt; ++RedirectorIt)
	{
		if (Cast<verse::entity>(RedirectorIt->DestinationObject))
		{
			RedirectorIt->ClearFlags(RF_Standalone);
		}
	}

	return true;
}

void FGraphCompiler::FFrontEnd::ParseEntityDescs(TArray<FEntityDesc>&& InEntityDescs)
{
	check(!EntityDescs.Num());

	for (FEntityDesc& InEntityDesc : InEntityDescs)
	{
		const int32 EntityDescIndex = EntityDescs.Add();
		EntityDescs[EntityDescIndex] = MoveTemp(InEntityDesc);

		if (EntityDescs[EntityDescIndex].ParentDescIndex == INDEX_NONE)
		{
			EntityContainerDescs.Add(EntityDescIndex);
		}
	}

	GenerateNodes();
}

FGraphCompiler::FIntermediateGraphTree FGraphCompiler::FFrontEnd::GetIntermediateGraphTree()
{
	FGraphCompiler::FIntermediateGraphTree Result;
	CellNodes.MoveToLinearArray(Result);
	return Result;
}

TUniquePtr<FArchive> FGraphCompiler::CreateLogFileArchive(const FString& LogName, const FString& LogExtension) const
{
	TUniquePtr<FArchive> LogFileAr;

	if (!GIsBuildMachine || GIsAutomationTesting || IsRunningCookCommandlet())
	{
		TStringBuilder<256> StateLogSuffix;

		switch (Params.Type)
		{
		case EStreamingGenerationType::PlayInEditor:
			StateLogSuffix += TEXT("PIE");
			break;
		case EStreamingGenerationType::EditorGame:
			StateLogSuffix += TEXT("EditorGame");
			break;
		case EStreamingGenerationType::Cooking:
			StateLogSuffix += TEXT("Cook");
			break;
		case EStreamingGenerationType::Game:
			StateLogSuffix += TEXT("Game");
			break;
		}

		if (GIsAutomationTesting)
		{
			StateLogSuffix += TEXT("-UnitTest");
		}

		StateLogSuffix += TEXT("-");
		StateLogSuffix += LogName;
			
		const FString LogDir = GIsBuildMachine ? FPaths::Combine(*FPaths::EngineDir(), TEXT("Programs"), TEXT("AutomationTool"), TEXT("Saved"), TEXT("Logs")) : FPaths::ProjectLogDir();
		const FString LogTimeStamp = GIsBuildMachine ? TEXT("") : FString::Printf(TEXT("%08x-%s"), FPlatformProcess::GetCurrentProcessId(), *Timestamp.ToIso8601().Replace(TEXT(":"), TEXT(".")));
		const FString StateLogOutputFilename = FPaths::Combine(LogDir, TEXT("EntityStreaming"), FString::Printf(TEXT("%s-Compile-%s-%s.%s"), *World.GetAssetName().ToString(), *StateLogSuffix, *LogTimeStamp, *LogExtension));

		LogFileAr = TUniquePtr<FArchive>(IFileManager::Get().CreateFileWriter(*StateLogOutputFilename));
	}

	return LogFileAr;
}

void FGraphCompiler::AddFilterGroup(TArray<FEntityStreamingFilterGroup>& InOutGroups, TConstArrayView<UClass*> InFilters)
{
	auto IsSubsetOf = [](const FEntityStreamingFilterGroup& InGroup, const FEntityStreamingFilterGroup& InOfGroup)
	{
		return Algo::AllOf(InGroup.Filters, [&InOfGroup](const TObjectPtr<UClass>& Filter) { return InOfGroup.Filters.Contains(Filter); });
	};
	auto GetGroupKey = [](const FEntityStreamingFilterGroup& InGroup)
	{
		return FString::JoinBy(InGroup.Filters, TEXT("|"), [](const TObjectPtr<UClass>& Filter) { return Filter->GetPathName(); });
	};

	// The group: sorted and without duplicates, so the order filters are listed in does not matter.
	FEntityStreamingFilterGroup NewGroup;
	for (UClass* Filter : InFilters)
	{
		if (Filter)
		{
			NewGroup.Filters.AddUnique(Filter);
		}
	}
	if (NewGroup.Filters.IsEmpty())
	{
		return;
	}
	NewGroup.Filters.Sort([](const UClass& A, const UClass& B) { return A.GetPathName() < B.GetPathName(); });

	// Every group must allow the entity, so a group that contains another one adds nothing: whenever the smaller one
	// allows, the larger one does. Dropping it keeps entities that are filtered the same way in the same cells.
	for (const FEntityStreamingFilterGroup& Group : InOutGroups)
	{
		if (IsSubsetOf(Group, NewGroup))
		{
			return;
		}
	}
	InOutGroups.RemoveAll([&NewGroup, &IsSubsetOf](const FEntityStreamingFilterGroup& Group) { return IsSubsetOf(NewGroup, Group); });
	InOutGroups.Add(MoveTemp(NewGroup));

	// Sorted, so two entities with the same groups always compare equal.
	InOutGroups.Sort([&GetGroupKey](const FEntityStreamingFilterGroup& A, const FEntityStreamingFilterGroup& B) { return GetGroupKey(A) < GetGroupKey(B); });
}

int32 FGraphCompiler::FFrontEnd::ParseEntity(verse::entity* InEntity, int32 InParentDescIndex)
{
	// Register the current entity descriptor
	const int32 EntityDescIndex = EntityDescs.Add();
	FEntityDesc& EntityDesc = EntityDescs[EntityDescIndex];

	EntityDesc.EntityPackage = InEntity->GetPackage()->GetLoadedPath().GetPackageFName();
	EntityDesc.EntityPath = FSoftObjectPath(InEntity);
	EntityDesc.EntityClass = InEntity->GetClass()->GetClassPathName();
	EntityDesc.ParentDescIndex = InParentDescIndex;

	// The filter groups of the enclosing entities; the entity's own group is added below.
	if (InParentDescIndex != INDEX_NONE)
	{
		EntityDesc.Filters = EntityDescs[InParentDescIndex].Filters;
	}

	// Gather referenced entities
	TArray<TNotNull<const verse::entity*>> ReferencedEntities;
	if (UE::SceneGraphAPI::GetReferencedEntities(InEntity, ReferencedEntities))
	{
		for (TNotNull<const verse::entity*> ReferencedEntity : ReferencedEntities)
		{
			EntityReferencesUnresolvedMap.FindOrAdd(EntityDescIndex).Add(NotNullGet(ReferencedEntity));
		}
	}

	// Gather referenced assets
	TArray<TObjectPtr<UVerseAssetPtr>> CollectedAssets;
	FForEachEntityComponentHelper::ForEachComponent(InEntity, [&CollectedAssets](TNotNull<const verse::component*> Component)
	{
		verse::Assets::CollectReferencedAssets(Component, CollectedAssets);
		return true;
	});
	
	if (const int32 AssetCount = CollectedAssets.Num())
	{
		EntityDesc.Assets.Reserve(AssetCount);
		for (UVerseAssetPtr* Asset : CollectedAssets)
		{
			EntityDesc.Assets.AddUnique(Asset->GetSoftObjectPtr().ToSoftObjectPath().GetAssetPath());
		}
	}

	// Keep the graph in local space, but ignoring the container entity transform
	if (InParentDescIndex != INDEX_NONE)
	{
		EntityDesc.LocalTransform = UE::SceneGraphAPI::GetLocalFTransform(InEntity);
	}
	
	const FBox EntitySelfLocalBounds = UE::SceneGraphAPI::GetSelfLocalBounds(InEntity);
	if (EntitySelfLocalBounds.IsValid)
	{
		EntityDesc.LocalBounds = EntitySelfLocalBounds;
	}

	if (const verse::streaming_component* StreamingComponent = InEntity->GetComponentByType<verse::streaming_component>())
	{
		EntityDesc.EntityStreamingPolicy = StreamingComponent->GetStreamingEntityPolicy();
		EntityDesc.ChildrenStreamingPolicy = StreamingComponent->GetStreamingChildrenPolicy();
		EntityDesc.StreamingDistance = StreamingComponent->GetStreamingDistance();

		// An entry without a class filters nothing, so an entity that only has such entries is not filtered by its own
		// list: say so, as a class that was deleted leaves this behind.
		const TArray<UClass*> EntityFilters = StreamingComponent->GetFilters();
		if (EntityFilters.Num() != StreamingComponent->GetNumFilterEntries())
		{
			UE_LOGF(LogEntityStreaming, Warning, "Entity '%ls' lists %d streaming filter(s) without a class, which are ignored%ls", *EntityDesc.EntityPath.ToString(),
				StreamingComponent->GetNumFilterEntries() - EntityFilters.Num(), EntityFilters.IsEmpty() ? TEXT(": its own list does not filter it") : TEXT(""));
		}
		AddFilterGroup(EntityDesc.Filters, EntityFilters);
	}

	// Gather owned entities
	TArray<verse::entity*> OwnedEntities;
	ForEachObjectWithOuter(InEntity, [&OwnedEntities, &InEntity](UObject* Object)
	{
		if (verse::entity* OwnedEntity = Cast<verse::entity>(Object))
		{
			OwnedEntities.Add(OwnedEntity);
		}
		return true;
	}, EGetObjectsFlags::None, /*ExclusionFlags=*/RF_MirroredGarbage);

	// Sort children by name so sibling visiting order does not depend on UObject hash / loader order.
	OwnedEntities.Sort([](const verse::entity& A, const verse::entity& B)
	{
		return A.GetFName().LexicalLess(B.GetFName());
	});

	// Register the current entity owned entity descriptors
	for (verse::entity* OwnedEntity : OwnedEntities)
	{
		EntityDesc.ChildDescIndices.Add(ParseEntity(OwnedEntity, EntityDescIndex));
	}

	if (InParentDescIndex == INDEX_NONE)
	{
		EntityContainerDescs.Add(EntityDescIndex);
	}

	EntityIndexMap.Add(InEntity, EntityDescIndex);

	return EntityDescIndex;
}

void FGraphCompiler::FFrontEnd::GenerateNodes()
{
	// Register the top-level entity container desc nodes
	for (int32 EntityContainerDescIndex : EntityContainerDescs)
	{
		const FEntityDesc& EntityContainerDesc = EntityDescs[EntityContainerDescIndex];

		const EEntityStreamingPolicy EntityStreamingPolicy = EntityContainerDesc.EntityStreamingPolicy.Get(EEntityStreamingPolicy::Spatial);
		const EChildrenStreamingPolicy ChildrenStreamingPolicy = EntityContainerDesc.ChildrenStreamingPolicy.Get(EChildrenStreamingPolicy::Discrete);
		const double StreamingDistance = EntityContainerDesc.StreamingDistance.Get(3200.0);

		// Register the entity container node. The container entity is always there: it is loaded with its level, not by
		// streaming, so its own filters do not filter it. They filter every entity below it, which got them in ParseEntity.
		const int32 EntityContainerNodeIndex =
			CellNodes.AddElement(
			{
				.bIsSpatial = false,
				.StreamingDistance = StreamingDistance,
				.Entities = { { EntityContainerDesc.EntityPackage, EntityContainerDesc.EntityPath, EntityContainerDesc.Assets, StreamingDistance, TArray<FEntityStreamingFilterGroup>(), EntityContainerDesc.EntityClass } },
			});

		FCellNode& EntityContainerNode = CellNodes[EntityContainerNodeIndex];

		const FNodeState NodeState = 
		{
			.EntityDescIndex = EntityContainerDescIndex,
			.EntityNodeIndex = EntityContainerNodeIndex,
			.ParentGlobalTransform = FTransform::Identity,
			.EntityStreamingPolicy = EntityStreamingPolicy,
			.ChildrenStreamingPolicy = ChildrenStreamingPolicy,
			.StreamingDistance = StreamingDistance,
			.bIsContainerNode = true
		};

		GenerateNodesInternal(NodeState);
	}
}

void FGraphCompiler::FFrontEnd::GenerateNodesInternal(const FNodeState& InParentState)
{
	const FEntityDesc& EntityDesc = EntityDescs[InParentState.EntityDescIndex];
	const FTransform GlobalTransform = EntityDesc.LocalTransform * InParentState.ParentGlobalTransform;
	const FBox LocalBounds = EntityDesc.LocalBounds.IsSet() ? EntityDesc.LocalBounds.GetValue() : FBox(FVector::ZeroVector, FVector::ZeroVector);
	const EEntityStreamingPolicy EntityStreamingPolicy = EntityDesc.EntityStreamingPolicy.Get(InParentState.EntityStreamingPolicy);
	// ChildrenStreamingPolicy is non-inheriting: container nodes default to Discrete (direct children stream independently),
	// while non-container entities default to Atomic (children stream as one block with their parent unless explicitly Discrete).
	const EChildrenStreamingPolicy ChildrenStreamingPolicy = EntityDesc.ChildrenStreamingPolicy.Get(
		InParentState.bIsContainerNode ? InParentState.ChildrenStreamingPolicy : EChildrenStreamingPolicy::Atomic);
	const double EntityStreamingDistance = EntityDesc.StreamingDistance.Get(InParentState.StreamingDistance);

	FCellNode& EntityNode = CellNodes[InParentState.EntityNodeIndex];	
	EntityNode.Bounds += LocalBounds.TransformBy(GlobalTransform);
	EntityNode.Assets += EntityDesc.Assets;

	for (int32 ChildEntityDescIndex : EntityDesc.ChildDescIndices)
	{
		const FEntityDesc& ChildEntityDesc = EntityDescs[ChildEntityDescIndex];
		check(ChildEntityDesc.ParentDescIndex == InParentState.EntityDescIndex);

		const EEntityStreamingPolicy ChildEntityStreamingPolicy = ChildEntityDesc.EntityStreamingPolicy.Get(EntityStreamingPolicy);
		const EChildrenStreamingPolicy ChildChildrenStreamingPolicy = ChildEntityDesc.ChildrenStreamingPolicy.Get(EChildrenStreamingPolicy::Atomic);
		const double ChildEntityStreamingDistance = ChildEntityDesc.StreamingDistance.Get(EntityStreamingDistance);

		if (ChildEntityStreamingPolicy == EEntityStreamingPolicy::Persistent)
		{
			const int32 SubNodeIndex = CellNodes.AddElement(
			{
				.bIsSpatial = false,
				.StreamingDistance = ChildEntityStreamingDistance,
				.Entities = { { ChildEntityDesc.EntityPackage, ChildEntityDesc.EntityPath, ChildEntityDesc.Assets, ChildEntityStreamingDistance, ChildEntityDesc.Filters, ChildEntityDesc.EntityClass } },
				.Prerequisites = { InParentState.EntityNodeIndex }
			});

			EntityNode.Dependents.Add(SubNodeIndex);

			const FNodeState SubNodeState = 
			{
				.EntityDescIndex = ChildEntityDescIndex,
				.EntityNodeIndex = SubNodeIndex,
				.ParentGlobalTransform = GlobalTransform,
				.EntityStreamingPolicy = ChildEntityStreamingPolicy,
				.ChildrenStreamingPolicy = ChildrenStreamingPolicy,
				.StreamingDistance = ChildEntityStreamingDistance,
				.bIsContainerNode = false
			};

			GenerateNodesInternal(SubNodeState);
			EntityNode.bIsSpatial &= CellNodes[SubNodeIndex].bIsSpatial;
			EntityNode.Bounds += CellNodes[SubNodeIndex].Bounds;
		}
		else if (ChildrenStreamingPolicy == EChildrenStreamingPolicy::Atomic || ChildEntityStreamingPolicy == EEntityStreamingPolicy::NonSpatial/* || !ChildEntityDesc.LocalBounds.IsSet()*/)
		{
			if (InParentState.bIsContainerNode)
			{
				const int32 SubNodeIndex = CellNodes.AddElement(
				{
					.bIsSpatial = false,
					.StreamingDistance = ChildEntityStreamingDistance,
					.Entities = { { ChildEntityDesc.EntityPackage, ChildEntityDesc.EntityPath, ChildEntityDesc.Assets, ChildEntityStreamingDistance, ChildEntityDesc.Filters, ChildEntityDesc.EntityClass } },
					.Prerequisites = { InParentState.EntityNodeIndex }
				});

				EntityNode.Dependents.Add(SubNodeIndex);

				const FNodeState SubNodeState = 
				{
					.EntityDescIndex = ChildEntityDescIndex,
					.EntityNodeIndex = SubNodeIndex,
					.ParentGlobalTransform = GlobalTransform,
					.EntityStreamingPolicy = ChildEntityStreamingPolicy,
					.ChildrenStreamingPolicy = ChildrenStreamingPolicy,
					.StreamingDistance = ChildEntityStreamingDistance,
					.bIsContainerNode = false
				};

				GenerateNodesInternal(SubNodeState);
				EntityNode.bIsSpatial &= CellNodes[SubNodeIndex].bIsSpatial;
				EntityNode.Bounds += CellNodes[SubNodeIndex].Bounds;
			}
			else
			{
				// The child streams as part of this node, unless it has filters of its own: FProcSplitFilters then gives it its own cell.
				EntityNode.InnerEntities.Add({ ChildEntityDesc.EntityPackage, ChildEntityDesc.EntityPath, ChildEntityDesc.Assets, ChildEntityStreamingDistance, ChildEntityDesc.Filters, ChildEntityDesc.EntityClass });

				const FNodeState SubNodeState = 
				{
					.EntityDescIndex = ChildEntityDescIndex,
					.EntityNodeIndex = InParentState.EntityNodeIndex,
					.ParentGlobalTransform = GlobalTransform,
					.EntityStreamingPolicy = ChildEntityStreamingPolicy,
					.ChildrenStreamingPolicy = ChildrenStreamingPolicy,
					.StreamingDistance = ChildEntityStreamingDistance,
					.bIsContainerNode = false
				};

				GenerateNodesInternal(SubNodeState);
			}
		}
		else if (ChildrenStreamingPolicy == EChildrenStreamingPolicy::Discrete)
		{
			if (ChildEntityStreamingPolicy == EEntityStreamingPolicy::Spatial)
			{
				const int32 SubNodeIndex = CellNodes.AddElement(
				{
					.bIsSpatial = true,
					.StreamingDistance = ChildEntityStreamingDistance,
					.Entities = { { ChildEntityDesc.EntityPackage, ChildEntityDesc.EntityPath, ChildEntityDesc.Assets, ChildEntityStreamingDistance, ChildEntityDesc.Filters, ChildEntityDesc.EntityClass } },
					.Prerequisites = { InParentState.EntityNodeIndex }
				});

				EntityNode.Dependents.Add(SubNodeIndex);

				const FNodeState SubNodeState = 
				{
					.EntityDescIndex = ChildEntityDescIndex,
					.EntityNodeIndex = SubNodeIndex,
					.ParentGlobalTransform = GlobalTransform,
					.EntityStreamingPolicy = ChildEntityStreamingPolicy,
					.ChildrenStreamingPolicy = ChildrenStreamingPolicy,
					.StreamingDistance = ChildEntityStreamingDistance,
					.bIsContainerNode = false
				};

				GenerateNodesInternal(SubNodeState);
				EntityNode.bIsSpatial &= CellNodes[SubNodeIndex].bIsSpatial;
				EntityNode.Bounds += CellNodes[SubNodeIndex].Bounds;
			}
			else
			{
				checkNoEntry();
			}
		}
		else
		{
			checkNoEntry();
		}
	}
}

#endif // WITH_EDITOR
