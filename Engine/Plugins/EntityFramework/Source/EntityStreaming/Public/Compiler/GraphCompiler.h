// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Math/Box.h"
#include "Misc/Guid.h"
#include "UObject/SoftObjectPath.h"
#include "EntityStreamingFwd.h"
#include "Streaming/EntityStreamingAssetUserData.h"

class UEntityStreamingAssetUserData;

#if WITH_EDITOR
/**
 * Scene Graph Compiler
 * 
 * The process involves a compiler pipeline with three main phases with sub-steps
 *:
 *	- Front End:
 *		- Graph Parser:
 *			Load entities and builds an Intermediate Graph Tree (IGT), which is a generic representation of the tree
 *			for streaming, where each node represents a streaming unit which can contain one or more entities.
 *
 *		- Static Analyser:
 *			Analyse the IGT and perform consistency checks, which can result in warnings and fatal errors.
 * 
 *		- Dynamic Analyser:
 *			Once the IGT is consistent, this step will perform various checks to make sure that the data conforms to
 *			streaming standards. Checks done here will not fail the compile process, as they will be fixed up temporarily
 *			and reported, until the users fixes the data.
 *
 *		- Optimizer:
 *			This step takes the conformed IGT and perform various implementation-agnostic optimizations to the content,
 *			such as packaging several nodes together, packing into cells, etc.
 * 
 *  - Back End:
 *		- Optimizer:
 *			This step takes the conformed and optimized IGT as input and will perform various implementation-specific 
 *			optimizations to the content, such as better packaging for the target streaming implementation, etc.
 *
 *		- Packager:
 *			This step will generate the list of packages to generate for streaming.
 *
 *		- Linker:
 *			This step writes the packages to disk if required (cooking) and completly skipped if not (PIE).
 */
class FGraphCompiler
{
public:
	struct FCellNode
	{
		FBox Bounds;
		bool bIsSpatial;
		double StreamingDistance;

		struct FEntity
		{
			FName Package;
			FSoftObjectPath Path;
			TArray<FTopLevelAssetPath> Assets;
			double StreamingDistance;

			/**
			 * The streaming filters of this entity: the group of filters its streaming_component lists, and the groups of
			 * the entities above it, in canonical form (see ParseEntity). Empty when nothing filters it.
			 */
			TArray<FEntityStreamingFilterGroup> Filters;

			/** Class path of this entity (used by incremental cook generation hashing to detect class changes on exports and imported outers). */
			FTopLevelAssetPath Class;
		};

		/**
		 * The set of root entities for this cell.
		 */
		TArray<FEntity> Entities;

		/**
		 * The set of inner entities for this cell.
		 */
		TArray<FEntity> InnerEntities;

		/**
		 * The set of assets that needs to be loaded prior to load the cell.
		 */
		TArray<FTopLevelAssetPath> Assets;

		/**
		 * The streaming filter groups of this cell. Set by FProcSplitFilters, which makes sure every entity of a cell
		 * has the same.
		 */
		TArray<FEntityStreamingFilterGroup> Filters;

		/** 
		 * Dependant cells can't be loaded until this cell is fully loaded.
		 * Also, this cell can't be unloaded until all dependant cells are unloaded.
		 */
		TArray<int32> Dependents;

		/**
		 * This node can't be loaded until all its prerequisite nodes are loaded.
		 */
		TArray<int32> Prerequisites;
	};

	struct FCompiledCellNode : public FCellNode
	{
		FGuid Guid;
	};

	using FIntermediateGraphTree = TArray<FCellNode>;
	using FCompiledGraphTree = TArray<FCompiledCellNode>;

	struct FIGTParserProfile
	{
		using TNodeType = int32;

		FIGTParserProfile(FGraphCompiler::FIntermediateGraphTree& InIGT)
			: IGT(InIGT)
		{}

		int32 GetNumChildren(int32 InNodeIndex)
		{
			return IGT[InNodeIndex].Dependents.Num();
		}

		int32 GetChild(int32 InNodeIndex, int32 InChildNodeIndex)
		{
			return IGT[InNodeIndex].Dependents[InChildNodeIndex];
		}
	
		FGraphCompiler::FIntermediateGraphTree& IGT;
	};

	class IProcessor
	{
	public:
		virtual ~IProcessor() = default;

		virtual bool Execute(const FGraphCompiler& InCompiler, FIntermediateGraphTree& InOutIGT) = 0;
	};

	class ILinker
	{
	public:
		virtual UEntityStreamingAssetUserData* Link(const FCompiledGraphTree& InCompiledGraphTree, EStreamingGenerationType InType) = 0;
	};

	struct FParams
	{
		EStreamingGenerationType Type;
		TArray<IProcessor*> Processors;
	};
	
	FGraphCompiler(FTopLevelAssetPath InWorld, const FParams& InParams);

	bool Compile();

	const FCompiledGraphTree& GetCompiledGraphTree() const;

	/**
	 * Computes the canonical, order-independent Guid of a cell from its root entities (FCellNode::Entities).
	 * Called automatically once all processors have completed.
	 */
	ENTITYSTREAMING_API static FGuid ComputeCellGuid(const FCellNode& InCellNode);

	TUniquePtr<FArchive> CreateLogFileArchive(const FString& LogName, const FString& LogExtension) const;

	/**
	 * Returns the indices of the nodes without prerequisites. There is one per entity container, each one the root of
	 * an independent subtree. Processors must visit the graph from all of them, not only from node 0.
	 */
	template <typename TCellNode>
	static TArray<int32> GetRootNodeIndices(const TArray<TCellNode>& InGraphTree)
	{
		TArray<int32> RootNodeIndices;
		for (int32 NodeIndex = 0; NodeIndex < InGraphTree.Num(); NodeIndex++)
		{
			if (InGraphTree[NodeIndex].Prerequisites.IsEmpty())
			{
				RootNodeIndices.Add(NodeIndex);
			}
		}
		return RootNodeIndices;
	}

	/**
	 * Adds the group of filters an entity lists to the groups it got from the entities above it, and keeps them in
	 * canonical form: no empty group, no group made redundant by another one, groups and filters sorted by class path.
	 */
	ENTITYSTREAMING_API static void AddFilterGroup(TArray<FEntityStreamingFilterGroup>& InOutGroups, TConstArrayView<UClass*> InFilters);

private:
	friend struct FGraphCompilerTestAccess;

	/** Runs the processors on the IGT produced by the front end, then validates the result. */
	bool ProcessIntermediateGraphTree();

	struct FEntityDesc
	{
		FName EntityPackage;
		FSoftObjectPath EntityPath;
		int32 ParentDescIndex;
		TArray<int32> ChildDescIndices;
		TArray<int32> EntityReferences;
		TArray<FTopLevelAssetPath> Assets;
		FTransform LocalTransform;
		TOptional<FBox> LocalBounds;
		TOptional<EEntityStreamingPolicy> EntityStreamingPolicy;
		TOptional<EChildrenStreamingPolicy> ChildrenStreamingPolicy;
		TOptional<double> StreamingDistance;

		/** The streaming filter groups of this entity and of every entity above it, in canonical form. */
		TArray<FEntityStreamingFilterGroup> Filters;

		FTopLevelAssetPath EntityClass;
	};

	struct FNodeState
	{
		const int32 EntityDescIndex;
		const int32 EntityNodeIndex;
		const FTransform ParentGlobalTransform;
		const EEntityStreamingPolicy EntityStreamingPolicy;
		const EChildrenStreamingPolicy ChildrenStreamingPolicy;
		const double StreamingDistance;
		const bool bIsContainerNode;
	};

	class FFrontEnd
	{
	public:
		bool ParseGraph(FTopLevelAssetPath InWorld, const FParams& InParams);

		/**
		 * Builds the IGT from already gathered entity descriptors instead of loaded entities. Descriptors with no parent
		 * are entity containers. Child and parent indices refer to positions in the passed array.
		 */
		void ParseEntityDescs(TArray<FEntityDesc>&& InEntityDescs);

		FIntermediateGraphTree GetIntermediateGraphTree();

	private:
		int32 ParseEntity(verse::entity* InEntity, int32 InParentDescIndex);
	
		void GenerateNodes();
		void GenerateNodesInternal(const FNodeState& InParentState);

		TArray<int32> EntityContainerDescs;

		TMap<const verse::entity*, int32> EntityIndexMap;
		TMap<int32, TArray<const verse::entity*>> EntityReferencesUnresolvedMap;

		TChunkedArray<FEntityDesc> EntityDescs;
		TChunkedArray<FCellNode> CellNodes;
	};

	FDateTime Timestamp;
	FTopLevelAssetPath World;
	const FParams Params;

	FIntermediateGraphTree IGT;
	FCompiledGraphTree CompiledGraphTree;
};
#endif // WITH_EDITOR
