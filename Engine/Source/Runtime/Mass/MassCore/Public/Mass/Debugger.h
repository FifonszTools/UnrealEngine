// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/ProcessingTypes.h"
#include "Mass/EntityTrace.h"
#if WITH_MASSENTITY_DEBUG
#include "Containers/ArrayView.h"
#include "Containers/ContainersFwd.h"
#include "Mass/DebuggerBreakpoints.h"
#include "Mass/ElementStats.h"
#include "Mass/SharedFragmentStats.h"
#include "Mass/EntityQuery.h"
#include "Mass/EntityRelations.h"
#include "Mass/Processor.h"
#include "Async/TransactionallySafeMutex.h"
#include "Logging/TokenizedMessage.h"
#include "UObject/ObjectKey.h"

class FOutputDevice;
class FStructOnScope;
class UMassProcessor;
class UWorld;
struct FMassEntityQuery;
struct FMassEntityManager;
struct FMassArchetypeHandle;
struct FMassArchetypeChunk;
struct FMassFragmentRequirements;
struct FMassFragmentRequirementDescription;
struct FMassExecutionContext;
enum class EMassFragmentAccess : uint8;
enum class EMassFragmentPresence : uint8;
#endif // WITH_MASSENTITY_DEBUG
#include "Debugger.generated.h"

#define UE_API MASSCORE_API

namespace UE::Mass::Debug
{
	struct FArchetypeStats
	{
		/** Number of active entities of the archetype. */
		int32 EntitiesCount = 0;
		/** Number of entities that fit per chunk. */
		int32 EntitiesCountPerChunk = 0;
		/** Number of allocated chunks. */
		int32 ChunksCount = 0;
		/** Subset of ChunksCount that holds an allocated buffer, so the chunks that actually cost memory. */
		int32 NonEmptyChunksCount = 0;
		/** Size in bytes of a single chunk. Sanitized by Mass, so it can differ from the size that was requested. */
		SIZE_T ChunkMemorySize = 0;
		/** Total amount of memory taken by this archetype. Includes SparseElementsBookkeepingSize. */
		SIZE_T AllocatedSize = 0;
		/** How much memory allocated for entities is being unused */
		SIZE_T WastedEntityMemory = 0;
		/** Total amount of memory needed by a single entity */
		SIZE_T BytesPerEntity = 0;
		/**
		 * Memory used by per-chunk sparse element bookkeeping (FChunkSparseElements). Reported as a subset
		 * of AllocatedSize so it can be displayed separately. Will be zero for archetypes whose chunks
		 * carry no sparse elements.
		 */
		SIZE_T SparseElementsBookkeepingSize = 0;
		/** Everything in AllocatedSize except the chunk buffers. Includes SparseElementsBookkeepingSize. */
		SIZE_T BookkeepingSize = 0;
		/** Highest number of entities the archetype has hosted at once. */
		int32 PeakEntitiesCount = 0;
		/** Highest number of chunks the archetype has had at once. */
		int32 PeakChunksCount = 0;
		/** Number of times the archetype went from hosting entities to hosting none. */
		int32 DrainCount = 0;
		/** Number of times the archetype released its slack after draining. */
		int32 ReclaimCount = 0;
	};

	/**
	 * Memory held by the entity storage of an entity manager. The storage figures come from a single locked read, so they agree with
	 * each other. CreatedEntitiesCount is summed over the archetypes afterwards without a lock, so like any other archetype read the
	 * call can't overlap entities being created or destroyed.
	 */
	struct FEntityStorageStats
	{
		/** Total memory held by the entity storage, being its entity slots plus its own bookkeeping. */
		SIZE_T AllocatedSize = 0;
		/** Size in bytes of a single entity slot. */
		SIZE_T BytesPerEntity = 0;
		/**
		 * Number of allocated entity slots, whether in use or free. Includes the slot reserved for the invalid entity index, which is
		 * never on the free list and never handed out as an entity, so once any slot is allocated this is
		 * EntitiesCount + FreeSlotsCount + 1.
		 */
		int32 SlotsCount = 0;
		/** Subset of SlotsCount that is free to be reserved. */
		int32 FreeSlotsCount = 0;
		/** Number of entities that are reserved or created. */
		int32 EntitiesCount = 0;
		/** Subset of EntitiesCount that is assigned to an archetype, summed over every archetype of the entity manager. */
		int32 CreatedEntitiesCount = 0;
		/** Subset of EntitiesCount that is reserved but not assigned to an archetype yet. */
		int32 ReservedEntitiesCount = 0;
		/**
		 * Everything in AllocatedSize except the slots of entities and the free slots. That is the free list, the slot reserved for the
		 * invalid entity index and the array of page pointers in the concurrent storage or chunk pointers in the single-threaded one.
		 */
		SIZE_T BookkeepingSize = 0;
	};

	using FProcessorProviderFunction = TFunction<void(TArray<const UMassProcessor*>&)>;
} // namespace UE::Mass::Debug

USTRUCT()
struct FMassGenericDebugEvent
{
	GENERATED_BODY()
	explicit FMassGenericDebugEvent(const UObject* InContext = nullptr)
#if WITH_EDITORONLY_DATA
		: Context(InContext)
#endif // WITH_EDITORONLY_DATA
	{
	}

#if WITH_EDITORONLY_DATA
	// note that it's not a uproperty since these events are only intended to be used instantly, never stored
	const UObject* Context = nullptr;
#endif // WITH_EDITORONLY_DATA
};

#if WITH_MASSENTITY_DEBUG

namespace UE::Mass::Debug
{
	extern UE_API bool bAllowProceduralDebuggedEntitySelection;
	extern UE_API bool bAllowBreakOnDebuggedEntity;
	extern UE_API bool bTestSelectedEntityAgainstProcessorQueries;
	using FArchetypeFunction = TFunction<void(FMassArchetypeHandle)>;
} // namespace UE::Mass::Debug

#define MASS_IF_ENTITY_DEBUGGED(Manager, EntityHandle) (FMassDebugger::GetSelectedEntity(Manager) == EntityHandle)
#define MASS_BREAK_IF_ENTITY_DEBUGGED(Manager, EntityHandle) { if (UE::Mass::Debug::bAllowBreakOnDebuggedEntity && MASS_IF_ENTITY_DEBUGGED(Manager, EntityHandle)) { PLATFORM_BREAK();} }
#define MASS_BREAK_IF_ENTITY_INDEX(EntityHandle, InIndex) { if (UE::Mass::Debug::bAllowBreakOnDebuggedEntity && EntityHandle.Index == InIndex) { PLATFORM_BREAK();} }
#define MASS_SET_ENTITY_DEBUGGED(Manager, EntityHandle) { if (UE::Mass::Debug::bAllowProceduralDebuggedEntitySelection) {FMassDebugger::SelectEntity(Manager, EntityHandle); }}

enum class EMassDebugMessageSeverity : uint8
{
	Error,
	Warning,
	Info,
	// the following two need to remain last
	Default,
	MAX = Default
};

namespace UE::Mass::Debug
{
	struct FQueryRequirementsView
	{
		TConstArrayView<FMassFragmentRequirementDescription> FragmentRequirements;
		TConstArrayView<FMassFragmentRequirementDescription> ChunkRequirements;
		TConstArrayView<FMassFragmentRequirementDescription> ConstSharedRequirements;
		TConstArrayView<FMassFragmentRequirementDescription> SharedRequirements;
		const FMassTagBitSet& RequiredAllTags;
		const FMassTagBitSet& RequiredAnyTags;
		const FMassTagBitSet& RequiredNoneTags;
		const FMassTagBitSet& RequiredOptionalTags;
		const FMassSystemBitSet& RequiredConstSystems;
		const FMassSystemBitSet& RequiredMutableSystems;

		//--- DEPRECATED aliases (kept one release for source back-compat; bound by the constructor below) ---
PRAGMA_DISABLE_DEPRECATION_WARNINGS
		UE_DEPRECATED(5.8, "Renamed to RequiredConstSystems.")
		const FMassSystemBitSet& RequiredConstSubsystems;
		UE_DEPRECATED(5.8, "Renamed to RequiredMutableSystems.")
		const FMassSystemBitSet& RequiredMutableSubsystems;

		// Defined inside the suppressed region so binding the deprecated alias members produces no deprecation
		// warning. Callers (e.g. FMassDebugger::GetQueryRequirements) construct through this and never name a
		// deprecated member, so the deprecation surface stays contained to this one place.
		FQueryRequirementsView(
			TConstArrayView<FMassFragmentRequirementDescription> InFragmentRequirements,
			TConstArrayView<FMassFragmentRequirementDescription> InChunkRequirements,
			TConstArrayView<FMassFragmentRequirementDescription> InConstSharedRequirements,
			TConstArrayView<FMassFragmentRequirementDescription> InSharedRequirements,
			const FMassTagBitSet& InRequiredAllTags,
			const FMassTagBitSet& InRequiredAnyTags,
			const FMassTagBitSet& InRequiredNoneTags,
			const FMassTagBitSet& InRequiredOptionalTags,
			const FMassSystemBitSet& InRequiredConstSystems,
			const FMassSystemBitSet& InRequiredMutableSystems)
			: FragmentRequirements(InFragmentRequirements)
			, ChunkRequirements(InChunkRequirements)
			, ConstSharedRequirements(InConstSharedRequirements)
			, SharedRequirements(InSharedRequirements)
			, RequiredAllTags(InRequiredAllTags)
			, RequiredAnyTags(InRequiredAnyTags)
			, RequiredNoneTags(InRequiredNoneTags)
			, RequiredOptionalTags(InRequiredOptionalTags)
			, RequiredConstSystems(InRequiredConstSystems)
			, RequiredMutableSystems(InRequiredMutableSystems)
			, RequiredConstSubsystems(InRequiredConstSystems)
			, RequiredMutableSubsystems(InRequiredMutableSystems)
		{
		}

		// Defaulted here (inside the suppressed region) so the member-wise copy/move of the deprecated alias
		// members - needed when the view is returned by value - is generated here rather than implicitly at the
		// call site, where it would surface a deprecation warning.
		FQueryRequirementsView(const FQueryRequirementsView&) = default;
		FQueryRequirementsView(FQueryRequirementsView&&) = default;
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	};

	FString DebugGetFragmentAccessString(EMassFragmentAccess Access);
	UE_API extern void DebugOutputDescription(TConstArrayView<UMassProcessor*> Processors, FOutputDevice& Ar);

	UE_API extern bool HasDebugEntities();
	UE_API extern bool IsDebuggingSingleEntity();

	/**
	 * Populates OutBegin and OutEnd with entity index ranges as set by mass.debug.SetDebugEntityRange or
	 * mass.debug.DebugEntity console commands.
	 * @return whether any range has been configured.
	 */
	UE_API extern bool GetDebugEntitiesRange(int32& OutBegin, int32& OutEnd);
	/** Sets the range of entity indices considered "debugged"; INDEX_NONE for both bounds clears the selection. */
	UE_API extern void SetDebugEntityRange(const int32 InDebugEntityBegin, const int32 InDebugEntityEnd);
	UE_API extern bool IsDebuggingEntity(FMassEntityHandle Entity, FColor* OutEntityColor = nullptr);
	UE_API extern FColor GetEntityDebugColor(FMassEntityHandle Entity);

	inline EMessageSeverity::Type MassSeverityToMessageSeverity(EMessageSeverity::Type OriginalSeverity, EMassDebugMessageSeverity MassSeverity)
	{
		static constexpr EMessageSeverity::Type ConversionMap[static_cast<int32>(EMassDebugMessageSeverity::MAX)] =
		{
			/*EMassDebugMessageSeverity::Error=*/EMessageSeverity::Error,
			/*EMassDebugMessageSeverity::Warning=*/EMessageSeverity::Warning,
			/*EMassDebugMessageSeverity::Info=*/EMessageSeverity::Info
		};
		return MassSeverity == EMassDebugMessageSeverity::Default
			? OriginalSeverity
			: ConversionMap[static_cast<int32>(MassSeverity)];
	}
} // namespace UE::Mass::Debug

namespace UE::Mass::Debug
{
	/** One relation type an entity takes part in. @see FMassDebugger::GetEntityRelations */
	struct FRelationParticipation
	{
		/** FRelationTypeTraits::GetRelationTagType(). Identifies the relation type. */
		const UScriptStruct* RelationTag = nullptr;
		/** FRelationTypeTraits::RelationName, or the tag struct's name when that is None. */
		FName RelationName;
		/** Links where the entity is the subject: RoleMap[Entity][Object].Num(). */
		int32 NumAsSubject = 0;
		/** Links where the entity is the object: RoleMap[Entity][Subject].Num(). */
		int32 NumAsObject = 0;
	};
} // namespace UE::Mass::Debug

struct FMassDebugger
{
	struct FEnvironment
	{
		TWeakPtr<const FMassEntityManager> EntityManager;
		TWeakPtr<FMassEntityManager> MutableEntityManager;
		TMap<FName, UE::Mass::Debug::FProcessorProviderFunction> ProcessorProviders;
		FMassEntityHandle SelectedEntity;
		FMassEntityHandle HighlightedEntity;

		bool bHasBreakpoint = false;

		TArray<UE::Mass::Debug::FBreakpoint> Breakpoints;

		UE_API UE::Mass::Debug::FBreakpoint* FindBreakpointByHandle(UE::Mass::Debug::FBreakpointHandle Handle);

		/** quick lookup to skip processors and fragments with no breakpoints set */
		TSet<TObjectKey<const UMassProcessor>> ProcessorsWithBreakpoints;
		TSet<TObjectKey<const UScriptStruct>> FragmentsWithBreakpoints;

#if UE_MASS_TRACE_ENABLED
		FDelegateHandle TraceStartedDelegateHandle;
#endif

		explicit FEnvironment(FMassEntityManager& InEntityManager);
		~FEnvironment();

		bool IsValid() const
		{
			return EntityManager.IsValid();
		}

		void ClearBreakpoints();
	};

	DECLARE_TS_MULTICAST_DELEGATE(FOnBreakpointsChanged);
	DECLARE_TS_MULTICAST_DELEGATE_TwoParams(FOnEntitySelected, const FMassEntityManager&, const FMassEntityHandle);
	DECLARE_TS_MULTICAST_DELEGATE_OneParam(FOnMassEntityManagerEvent, const FMassEntityManager&);
	DECLARE_TS_MULTICAST_DELEGATE_OneParam(FOnEnvironmentEvent, const FEnvironment&);
	DECLARE_TS_MULTICAST_DELEGATE_ThreeParams(FOnDebugEvent, const FName /*EventName*/, FConstStructView /*Payload*/, const EMassDebugMessageSeverity /*SeverityOverride*/);

	static UE_API TConstArrayView<FMassEntityQuery*> GetProcessorQueries(const UMassProcessor& Processor);
	/** fetches all queries registered for given Processor. Note that in order to get up to date information
	 *  FMassEntityQuery::CacheArchetypes will be called on each query */
	static UE_API TConstArrayView<FMassEntityQuery*> GetUpToDateProcessorQueries(const FMassEntityManager& EntityManager, UMassProcessor& Processor);

	static UE_API UE::Mass::Debug::FQueryRequirementsView GetQueryRequirements(const FMassEntityQuery& Query);
	static UE_API void GetQueryExecutionRequirements(const FMassEntityQuery& Query, FMassExecutionRequirements& OutExecutionRequirements);
	static UE_API TArray<FMassEntityHandle> GetEntitiesMatchingQuery(const FMassEntityManager& EntityManager, const FMassEntityQuery& Query);

	static UE_API void ForEachArchetype(const FMassEntityManager& EntityManager, const UE::Mass::Debug::FArchetypeFunction& Function);
	static UE_API TArray<FMassArchetypeHandle> GetAllArchetypes(const FMassEntityManager& EntityManager);
	static UE_API FMassArchetypeCompositionDescriptor GetArchetypeComposition(const FMassArchetypeHandle& ArchetypeHandle);
	static UE_API FMassElementBitSet GetArchetypeSparseElementsBitset(const FMassArchetypeHandle& ArchetypeHandle);

	static UE_API uint64 GetArchetypeTraceID(const FMassArchetypeData& ArchetypeData);
	static UE_API uint64 GetArchetypeTraceID(const FMassArchetypeHandle& ArchetypeHandle);

	static UE_API TConstArrayView<FMassEntityHandle> GetEntitiesViewOfArchetype(
		const FMassArchetypeData& ArchetypeData,
		const FMassArchetypeChunk& Chunk);

	static UE_API const FMassArchetypeData* GetArchetypeData(const FMassArchetypeHandle& ArchetypeHandle);
	static UE_API void EnumerateChunks(const FMassArchetypeData& Archetype, TFunctionRef<void(const FMassArchetypeChunk&)> Fn);

	static UE_API void GetArchetypeEntityStats(const FMassArchetypeHandle& ArchetypeHandle, UE::Mass::Debug::FArchetypeStats& OutStats);
	/**
	 * Fills OutStats for the entity storage of EntityManager. Takes the storage lock for the storage figures and then walks every
	 * archetype to count the created entities, so it's not meant for hot paths. FEntityStorageStats says how consistent they are.
	 */
	static UE_API void GetEntityStorageStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FEntityStorageStats& OutStats);

	/**
	 * Aggregates, per element type, the statistics EntityManager's archetypes recorded since they were created or last reset.
	 * Walks every archetype and every chunk holding sparse elements, so it is not meant for hot paths.
	 * @param EntityManager The entity manager whose archetypes are read.
	 * @param OutStats Replaced with the aggregated statistics, or with empty statistics when the call is refused.
	 * @return False when the call is refused because EntityManager.IsProcessing(), true otherwise.
	 */
	static UE_API bool GetElementStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FElementStats& OutStats);

	/**
	 * Logs what GetElementStats gathers for EntityManager, one row per element type.
	 * A sparse element type's row is followed by one row per archetype holding or churning it.
	 * @param EntityManager The entity manager whose statistics are logged.
	 * @param Ar The output device receiving the rows, or a single line saying the manager was skipped when the call is refused.
	 * @return False when the call is refused because EntityManager.IsProcessing(), true otherwise.
	 */
	static UE_API bool PrintElementStats(const FMassEntityManager& EntityManager, FOutputDevice& Ar);

	/**
	 * Clears the element statistics of every archetype of EntityManager and restarts their frame count.
	 * @param EntityManager The entity manager whose archetypes are reset.
	 * @return False when the call is refused because EntityManager.IsProcessing(), true otherwise.
	 */
	static UE_API bool ResetElementStats(FMassEntityManager& EntityManager);

	/**
	 * Gathers per-shared-value usage, container footprint, and archetype chunk-occupancy statistics across EntityManager.
	 * Walks both shared-fragment containers and every non-retired archetype carrying shared fragments, so it is not meant for hot paths.
	 * @param EntityManager The entity manager whose shared-fragment containers and archetypes are read.
	 * @param OutStats Replaced with the gathered statistics, or with empty statistics when the call is refused.
	 * @return False when the call is refused because EntityManager.IsProcessing(), true otherwise.
	 */
	static UE_API bool GetSharedFragmentStats(const FMassEntityManager& EntityManager, UE::Mass::Debug::FSharedFragmentStats& OutStats);

	/**
	 * Gathers shared-fragment chunk occupancy, values-group count, and per-fragment distinct-value cardinalities for one archetype.
	 * Produces zeroed stats with empty cardinalities when ArchetypeHandle has no shared fragments or no non-empty chunks.
	 */
	static UE_API void GetArchetypeSharedFragmentStats(const FMassArchetypeHandle& ArchetypeHandle, UE::Mass::Debug::FSharedFragmentArchetypeStats& OutStats);

	/**
	 * Logs what GetSharedFragmentStats gathers for EntityManager: container memory, per-type usage and flags, and archetype occupancy.
	 * @param EntityManager The entity manager whose statistics are logged.
	 * @param Ar The output device receiving the rows, or a single line saying the manager was skipped when the call is refused.
	 * @return False when the call is refused because EntityManager.IsProcessing(), true otherwise.
	 */
	static UE_API bool PrintSharedFragmentStats(const FMassEntityManager& EntityManager, FOutputDevice& Ar);
	static UE_API const TConstArrayView<FName> GetArchetypeDebugNames(const FMassArchetypeHandle& ArchetypeHandle);
	static UE_API TArray<FMassEntityHandle> GetEntitiesOfArchetype(const FMassArchetypeHandle& ArchetypeHandle);

	/**
	 * Lists the relation types Entity takes part in. Never allocates or locks, so a debugger can call it in a stopped process.
	 * Reads without synchronization: if the process stopped inside a change to the relation maps, the call can read stale or
	 * half-built data and fault, which a debugger expression unwinds.
	 * Fills OutRelations in RelationsDataMap order with every type where Entity has a RoleMap entry with at least one non-empty role array.
	 * @return the total number of such types, which can exceed OutRelations.Num()
	 */
	static UE_API int32 GetEntityRelations(const FMassEntityManager& EntityManager, FMassEntityHandle Entity,
		TArrayView<UE::Mass::Debug::FRelationParticipation> OutRelations);

	/**
	 * Copies the relation links of Entity for one relation type. Never allocates, locks or writes outside OutLinks, so a debugger
	 * can call it in a stopped process. Looks the type up by hash rather than walking every registered relation type.
	 * Reads without synchronization: if the process stopped inside a change to the relation maps or a role array, the call can
	 * copy a link that isn't written yet, or read half-built data and fault, which a debugger expression unwinds.
	 * RelationTag must be nullptr or a live UScriptStruct, such as an FRelationParticipation::RelationTag: building the hash key
	 * reads the object, so any other pointer can fault.
	 * Reads the array of the role opposite EntityRole, so EntityRole == Subject gives the objects.
	 * Copies [First, First + OutLinks.Num()) clipped to the array. To size a buffer, call with an empty OutLinks, allocate the
	 * returned count, then call again.
	 * @return the length of the role array, which can exceed OutLinks.Num(), or 0 when Entity has no entry for the type.
	 *	INDEX_NONE when RelationTag isn't a registered relation type, EntityRole is MAX or First < 0.
	 */
	static UE_API int32 GetEntityRelationLinks(const FMassEntityManager& EntityManager, FMassEntityHandle Entity,
		const UScriptStruct* RelationTag, UE::Mass::Relations::ERelationRole EntityRole,
		TArrayView<FMassRelationRoleInstanceHandle> OutLinks, int32 First = 0);

	static UE_API TConstArrayView<UMassCompositeProcessor::FDependencyNode> GetProcessingGraph(const UMassCompositeProcessor& GraphOwner);
	static UE_API TConstArrayView<TObjectPtr<UMassProcessor>> GetHostedProcessors(const UMassCompositeProcessor& GraphOwner);

	static UE_API FString GetSingleRequirementDescription(const FMassFragmentRequirementDescription& Requirement);
	static UE_API FString GetRequirementsDescription(const FMassFragmentRequirements& Requirements);
	static UE_API FString GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements& Requirements, const FMassArchetypeHandle& ArchetypeHandle);
	static UE_API FString GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements& Requirements, const FMassElementBitSet& ArchetypeCompositionBitSet);
	static FString GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements& Requirements, const FMassArchetypeCompositionDescriptor& ArchetypeComposition)
	{
		return GetArchetypeRequirementCompatibilityDescription(Requirements, ArchetypeComposition.GetElementsBitSet());
	}

	static UE_API void OutputArchetypeDescription(FOutputDevice& Ar, const FMassArchetypeHandle& Archetype);
	static UE_API void OutputEntityDescription(FOutputDevice& Ar, const FMassEntityManager& EntityManager, const int32 EntityIndex, const TCHAR* InPrefix = TEXT(""));
	static UE_API void OutputEntityDescription(FOutputDevice& Ar, const FMassEntityManager& EntityManager, const FMassEntityHandle Entity, const TCHAR* InPrefix = TEXT(""));

	static UE_API void SelectEntity(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle);
	static UE_API FMassEntityHandle GetSelectedEntity(const FMassEntityManager& EntityManager);

	static UE_API void HighlightEntity(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle);
	static UE_API FMassEntityHandle GetHighlightedEntity(const FMassEntityManager& EntityManager);

	static UE_API FOnBreakpointsChanged OnBreakpointsChangedDelegate;
	static UE_API FOnEntitySelected OnEntitySelectedDelegate;

	static UE_API FOnMassEntityManagerEvent OnEntityManagerInitialized;
	static UE_API FOnMassEntityManagerEvent OnEntityManagerDeinitialized;
	static UE_API FOnEnvironmentEvent OnProcessorProviderRegistered;

	static UE_API FOnDebugEvent OnDebugEvent;

	static void DebugEvent(const FName EventName, FConstStructView Payload, const EMassDebugMessageSeverity SeverityOverride = EMassDebugMessageSeverity::Default)
	{
		OnDebugEvent.Broadcast(EventName, Payload, SeverityOverride);
	}

	template<typename TMessage, typename... TArgs>
	static void DebugEvent(TArgs&&... InArgs)
	{
		DebugEvent(TMessage::StaticStruct()->GetFName()
			, FConstStructView::Make(TMessage(Forward<TArgs>(InArgs)...)));
	}

	/**
	 * Registers given EntityManager with the debugger, creating a new entry in ActiveEnvironments.
	 * @return the index of newly created environment
	 */
	static UE_API int32 RegisterEntityManager(FMassEntityManager& EntityManager);
	static UE_API void UnregisterEntityManager(FMassEntityManager& EntityManager);

	/**
	 * Confirms that the initialization state of the EntityManager is Initialized.
	 * @return true if EntityManager is initialized, false otherwise
	 */
	static UE_API bool IsEntityManagerInitialized(const FMassEntityManager& EntityManager);

	/**
	 * Registers the given ProviderFunction with the existing FEnvironment associated with the provided EntityManager.
	 * If one doesn't exist yet, it will be created, and RegisterEntityManager() reuses it once the manager initializes. Until
	 * then the manager is not returned by GetActiveEntityManagers().
	 * The function will be called during data collection for the given FEnvironment.
	 * NOTE: there's no UnregisterProcessorDataProvider, the registered providers will automatically get removed along with
	 * the rest of the data associated with the relevant EntityManager as part of UnregisterEntityManager call.
	 */
	static UE_API void RegisterProcessorDataProvider(FName ProviderName, const TSharedRef<FMassEntityManager>& EntityManager, const UE::Mass::Debug::FProcessorProviderFunction& ProviderFunction);

	/**
	 * Every initialized entity manager still alive, in no particular order, pinned while the manager registry is locked.
	 * Managers known to the debugger only through RegisterProcessorDataProvider are left out.
	 * Prefer this to GetEnvironments() unless the caller needs an FEnvironment's own state: the returned handles
	 * outlive any concurrent registration, whereas the view does not.
	 */
	static UE_API TArray<TSharedPtr<const FMassEntityManager>> GetActiveEntityManagers();

	/**
	 * Direct view of the registration array.
	 * RegisterEntityManager and UnregisterEntityManager can reallocate it from the registering manager's own
	 * constructor or destructor, so iterating this off the registering thread reads freed storage.
	 * Callers needing only the managers should use GetActiveEntityManagers().
	 */
	static TConstArrayView<FEnvironment> GetEnvironments()
	{
		return ActiveEnvironments;
	}
	static UE_API FEnvironment* FindEnvironmentForEntityManager(const FMassEntityManager& EntityManager);

	/**
	 * Determines whether given Archetype matches given Requirements. In case of a mismatch description of failed conditions will be added to OutputDevice.
	 */
	static UE_API bool DoesArchetypeMatchRequirements(const FMassArchetypeHandle& ArchetypeHandle, const FMassFragmentRequirements& Requirements, FOutputDevice& OutputDevice);

	/**
	 * Checks if a processor should break on execute for a given entity. Returns the Id for the breakpoint if one is found, or 0.
	 */
	static UE_API UE::Mass::Debug::FBreakpointHandle ShouldProcessorBreak(const FMassEntityManager& EntityManager, const UMassProcessor* Processor, FMassEntityHandle Entity);

	/**
	 * Checks if a processor has any breakpoints set for any entity.
	 */
	static UE_API bool HasAnyProcessorBreakpoints(const FMassEntityManager& EntityManager, const UMassProcessor* Processor);

	/**
	 * Checks if a break should be triggered for a processor that's about to write a given fragment on an entity. Returns the Id for the breakpoint if one is found (Invalid otherwise).
	 */
	static UE_API UE::Mass::Debug::FBreakpointHandle ShouldBreakOnFragmentWrite(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity);

	/**
	 * Find a breakpoint by Handle. Returns the pointer to the Breakpoint, or nullptr if none found.
	 */
	static UE_API UE::Mass::Debug::FBreakpoint* FindBreakpoint(const FMassEntityManager& EntityManager, UE::Mass::Debug::FBreakpointHandle Handle);

	/**
	 * Get all the breakpoints for a given environment.
	 */
	static UE_API TArray<UE::Mass::Debug::FBreakpoint>& GetBreakpoints(const FMassEntityManager& EntityManager);

	/**
	 * Refresh breakpoint flags after changes to breakpoint instances.
	 */
	static UE_API void RefreshBreakpoints();

	/**
	 * Checks if there are any breakpoints set for writing a fragment for any entity
	 * Use FragmentType = nullptr (default) to check for ANY fragment types.
	 */
	static UE_API bool HasAnyFragmentWriteBreakpoints(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType = nullptr);

	/**
	 * Create a default-constructed breakpoint
	 */
	static UE_API UE::Mass::Debug::FBreakpoint& CreateBreakpoint(const FMassEntityManager& EntityManager);

	/**
	 * Sets a break to be triggered on processor execute for an entity.
	 */
	static UE_API void SetProcessorBreakpoint(const FMassEntityManager& EntityManager, TNotNull<const UMassProcessor*>, FMassEntityHandle Entity);

	/**
	 * Sets a break to be triggered for a processor that's about to write a given fragment on an entity.
	 */
	static UE_API void SetFragmentWriteBreakpoint(const FMassEntityManager& EntityManager, TNotNull<const UScriptStruct*> FragmentType, FMassEntityHandle Entity);

	/**
	 * Sets or removes a break before a write to a given fragment on whichever entity is selected at the time.
	 */
	static UE_API void SetFragmentWriteBreakForSelectedEntity(const FMassEntityManager& EntityManager, TNotNull<const UScriptStruct*> FragmentType);

	/**
	 * Enable or Disable a breakpoint with a given Id.
	 */
	static UE_API void SetBreakpointEnabled(UE::Mass::Debug::FBreakpointHandle Handle, bool bEnable);

	/**
	 * Clears a breakpoint triggered on processor execute for an entity.
	 */
	static UE_API void ClearProcessorBreakpoint(const FMassEntityManager& EntityManager, const UMassProcessor* Processor, FMassEntityHandle Entity);

	/**
	 * Clears all breakpoints set for a given processor.
	 */
	static UE_API void ClearAllProcessorBreakpoints(const FMassEntityManager& EntityManager, const UMassProcessor* Processor);

	/**
	 * Clears a fragment write breakpoint for a given fragment type and entity.
	 */
	static UE_API void ClearFragmentWriteBreak(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity);

	/**
	 * Clears all write breakpoints set for a given fragment type.
	 */
	static UE_API void ClearAllFragmentWriteBreak(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType);

	/**
	 * Clears all breakpoints set for a given entity.
	 */
	static UE_API void ClearAllEntityBreakpoints(const FMassEntityManager& EntityManager, FMassEntityHandle Entity);

	/**
	 * Sets a write breakpoint for the specified fragment on the selcected entity
	 * @see SelectEntity
	 */
	static UE_API void BreakOnFragmentWriteForSelectedEntity(FName FragmentName);

	/**
	 * Gets the UScriptStruct type for fragment of the specified name.
	 */
	static UE_API const UScriptStruct* GetFragmentTypeFromName(FName FragmentName);

	/**
	 * Finds the fragment data of the specified type in the entity data. Returns nullptr if not found.
	 */
	static UE_API TSharedPtr<FStructOnScope> GetFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity);

	/**
	 * Finds the fragment data of the specified type in the entity data. Returns false if not found.
	 */
	static UE_API bool GetFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData);

	/**
	 * Get the shared fragment value container for this entity
	 */
	static UE_API const FMassArchetypeSharedFragmentValues& GetSharedFragmentValues(const FMassEntityManager& EntityManager, FMassEntityHandle Entity);

	/**
	 * Finds the shared fragment data of the specified type in the entity data. Returns nullptr if not found.
	 */
	static UE_API TSharedPtr<FStructOnScope> GetSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity);

	/**
	 * Finds the shared fragment data of the specified type in the entity data. Returns nullptr if not found.
	 */
	static UE_API bool GetSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData);

	/**
	 * Finds the const shared fragment data of the specified type in the entity data. Returns nullptr if not found.
	 */
	static UE_API TSharedPtr<FStructOnScope> GetConstSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity);

	/**
	 * Finds the const shared fragment data of the specified type in the entity data. Returns nullptr if not found.
	 */
	static UE_API bool GetConstSharedFragmentData(const FMassEntityManager& EntityManager, const UScriptStruct* FragmentType, FMassEntityHandle Entity, TSharedPtr<FStructOnScope>& OutStructData);

	/**
	 * Clears all breakpoints in all environments.
	 */
	static UE_API void ClearAllBreakpoints();

	/**
	 * Remove a single breakpoint by Id
	 */
	static UE_API void RemoveBreakpoint(UE::Mass::Debug::FBreakpointHandle Handle);

	/**
	 * Destroy all debug environments and shutdown cleanly.
	 */
	static UE_API void ShutdownDebugger();

private:
	// @todo: contain static data in an instanced struct and setup/teardown in startup/shutdown module
	static UE_API TArray<FEnvironment> ActiveEnvironments;
	static UE_API UE::FTransactionallySafeMutex EntityManagerRegistrationLock;
	static UE_API TMap<FName, const UScriptStruct*> FragmentsByName;
	static UE_API TArray<FName> CommandNames;

	static UE_API FEnvironment& GetActiveEnvironmentChecked(const FMassEntityManager& EntityManager);
	static UE_API FEnvironment* GetActiveEnvironment(const FMassEntityManager& EntityManager);
};

#else

struct FMassArchetypeHandle;
struct FMassFragmentRequirements;
struct FMassFragmentRequirementDescription;
struct FMassArchetypeCompositionDescriptor;
struct FMassExecutionContext;

struct FMassDebugger
{
	static FString GetSingleRequirementDescription(const FMassFragmentRequirementDescription&)
	{
		return TEXT("[no debug information]");
	}
	static FString GetRequirementsDescription(const FMassFragmentRequirements&)
	{
		return TEXT("[no debug information]");
	}
	static FString GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements&, const FMassArchetypeHandle&)
	{
		return TEXT("[no debug information]");
	}
	static FString GetArchetypeRequirementCompatibilityDescription(const FMassFragmentRequirements&, const FMassArchetypeCompositionDescriptor&)
	{
		return TEXT("[no debug information]");
	}
};

#define MASS_IF_ENTITY_DEBUGGED(a, b) false
#define MASS_BREAK_IF_ENTITY_DEBUGGED(a, b)
#define MASS_BREAK_IF_ENTITY_INDEX(a, b)
#define MASS_SET_ENTITY_DEBUGGED(a, b)

#endif // WITH_MASSENTITY_DEBUG

#undef UE_API
