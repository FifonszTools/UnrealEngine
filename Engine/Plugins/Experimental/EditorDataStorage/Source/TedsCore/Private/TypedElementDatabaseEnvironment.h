// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/TransactionallySafeMutex.h"
#include "DynamicColumnGenerator.h"
#include "Mass/EntityManager.h"
#include "MassProcessingPhaseManager.h"
#include "TableManager.h"
#include "Templates/SharedPointer.h"
#include "TypedElementDatabaseCommandBuffer.h"
#include "TypedElementDatabaseScratchBuffer.h"
#include "TypedElementDatabaseIndexTable.h"
#include "Hierarchy/EditorDataStorageHierarchyImplementation.h"
#include "Relations/EditorDataStorageRelationsImplementation.h"
#include "Memento/TypedElementMementoSystem.h"
#include "Queries/StagedColumnRegistry.h"
#include "Queries/TypedElementExtendedQueryStore.h"
#include "Scope/TypedElementScopeSystem.h"

class UEditorDataStorage;
struct FMassCommandBuffer;

namespace UE::Editor::DataStorage
{
	class FEnvironment final
	{
	public:
		FEnvironment(UEditorDataStorage& InDataStorage,
			FMassEntityManager& InMassEntityManager, FMassProcessingPhaseManager& InMassPhaseManager);

		~FEnvironment();

		Legacy::FCommandBuffer& GetDirectDeferredCommands();
		const Legacy::FCommandBuffer& GetDirectDeferredCommands() const;

		FMappingTable& GetMappingTable();
		const FMappingTable& GetMappingTable() const;

		FScratchBuffer& GetScratchBuffer();
		const FScratchBuffer& GetScratchBuffer() const;

		FExtendedQueryStore& GetQueryStore();
		const FExtendedQueryStore& GetQueryStore() const;

		Queries::FStagedColumnRegistry& GetStagedColumnRegistry();
		const Queries::FStagedColumnRegistry& GetStagedColumnRegistry() const;

		FMementoSystem& GetMementoSystem();
		const FMementoSystem& GetMementoSystem() const;

		FScopeSystem& GetScopeSystem();
		const FScopeSystem& GetScopeSystem() const;

		FMassEntityManager& GetMassEntityManager();
		const FMassEntityManager& GetMassEntityManager() const;

		FTedsHierarchyRegistrar& GetHierarchyRegistrar();
		const FTedsHierarchyRegistrar& GetHierarchyRegistrar() const;

		FTedsRelationAdapter& GetRelationAdapter();
		const FTedsRelationAdapter& GetRelationAdapter() const;

		FTedsHierarchicalRelationManager& GetHierarchicalRelationManager();
		const FTedsHierarchicalRelationManager& GetHierarchicalRelationManager() const;

		FMassProcessingPhaseManager& GetMassPhaseManager();
		const FMassProcessingPhaseManager& GetMassPhaseManager() const;

		TSharedPtr<FMassCommandBuffer> GetSharedMassCommandBuffer();
		TSharedPtr<const FMassCommandBuffer> GetSharedMassCommandBuffer() const;

		FTableManager& GetTableManager();
		const FTableManager& GetTableManager() const;


		FDynamicColumnGenerator& GetDynamicColumnGenerator();
		const FDynamicColumnGenerator& GetDynamicColumnGenerator() const;

		// Creates or Finds the column type associated with the value tag
		const UScriptStruct* GenerateColumnType(const FValueTag& Tag);

		// Creates an instance of a value tag
		FConstSharedStruct GenerateValueTag(const FValueTag& Tag, const FName& Value);

		void NextUpdateCycle();
		uint64 GetUpdateCycleId() const;
		
		struct FEnvironmentCommand
		{
			void (*CommandFunction)(void*);
			// If this is not static data or null, it should be a pointer into the scratch buffer
			void* CommandData = nullptr;
			// The name the command is shown under in profiling captures. Has to outlive the command.
			const TCHAR* DebugName = nullptr;
		};

		// Deferred work is automatically flushed on NextUpdateCycle or when explicitly flushed with `FlushDeferred`.
		void PushCommands(TConstArrayView<const FEnvironmentCommand> Commands);
		void FlushDeferred();

	private:
		Legacy::FCommandBuffer DirectDeferredCommands;
		FDynamicColumnGenerator DynamicColumnGenerator;
		FTableManager TableManager;
		FMappingTable MappingTable;
		FScratchBuffer ScratchBuffer;
		FExtendedQueryStore Queries;
		Queries::FStagedColumnRegistry StagedColumnRegistry;
		FMementoSystem MementoSystem;
		FScopeSystem ScopeSystem;
		FValueTagManager ValueTagManager;
		FTedsHierarchyRegistrar HierarchyInterface;
		FTedsRelationAdapter RelationAdapter;
		FTedsHierarchicalRelationManager HierarchicalRelationManager;

		// Transactionally safe because TEDS calls, and the flush they trigger, can run inside AutoRTFM transactions.
		FTransactionallySafeMutex CommandQueueMutex;
		TArray<FEnvironmentCommand> CommandQueues[2];
		TArray<FEnvironmentCommand>* ActiveCommandQueue;
		
		FMassEntityManager& MassEntityManager;
		FMassProcessingPhaseManager& MassPhaseManager;
		TSharedPtr<FMassCommandBuffer> SharedMassCommandBuffer;

		uint64 UpdateCycleId = 0;
		bool bIsFlushingCommands = false;
	};

	struct FEmptyEnvironmentRetrievalBase {};

	template<typename Base = FEmptyEnvironmentRetrievalBase>
	class IQueryEnvironmentRetrieval : public Base
	{
	public:
		virtual ~IQueryEnvironmentRetrieval() = default;

	protected:
		virtual FEnvironment& GetEnvironment() = 0;
		virtual const FEnvironment& GetEnvironment() const = 0;
	};

	using QueryEnvironmentRetrieval = IQueryEnvironmentRetrieval<>;
} // namespace UE::Editor::DataStorage
