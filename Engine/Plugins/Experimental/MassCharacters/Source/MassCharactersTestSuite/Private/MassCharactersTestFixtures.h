// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "AITestsCommon.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Engine/EngineBaseTypes.h"
#include "Mass/ArchetypeCompositionTypes.h"
#include "Mass/EntityHandle.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "MassEntityTestWorld.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Casts.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPtr.h"

class UClass;
class UMassCharacterSubsystem;
class UMassEntityConfigAsset;
class UMassNetClientSubsystem;
class UMassNetGenericProxy;
class UMassNetServerSubsystem;
class UMassProcessor;
class UScriptStruct;
class USkeletalMesh;
class UWorld;
struct FMassInstancedSkinnedMeshComponentSharedData;
struct FPrimitiveInstanceId;
struct FSkinnedMeshInstanceVisualizationDescHandle;

namespace UE::MassCharacters::Tests
{

/** Flags for tests built on FCharacterTestBase, whose world setup is editor only. */
constexpr EAutomationTestFlags WorldTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

/** The FMassRepresentationLODFragment default, inside the LOD range of every test desc. */
constexpr float VisibleLODSignificance = 0.f;

/** The bone MakeTransientMeshWithBone meshes are given by attachment tests, which attach to it. */
extern const FName AttachBoneName;

/** Empties UMassCharacterSettings::CharacterEntityConfigsToRegister for its lifetime, so project content stays out of test worlds. */
struct FScopedCharacterEntityConfigsCleared
{
	FScopedCharacterEntityConfigsCleared();
	~FScopedCharacterEntityConfigsCleared();

	FScopedCharacterEntityConfigsCleared(const FScopedCharacterEntityConfigsCleared&) = delete;
	FScopedCharacterEntityConfigsCleared& operator=(const FScopedCharacterEntityConfigsCleared&) = delete;

private:
	TArray<TSoftObjectPtr<UMassEntityConfigAsset>> SavedConfigs;
};

/**
 * Owns a PIE world per test, with its entity manager and the character and net subsystems, and destroys it in TearDown.
 * The world is never ticked: tests run processors, advance world time and broadcast subsystem delegates themselves.
 */
struct FCharacterTestBase : FAITestBase
{
	virtual bool SetUp() override;
	virtual void TearDown() override;

	virtual UWorld& GetWorld() const override;

protected:
	/**
	 * Creates one entity of Types plus the types of InitialFragments. InitialFragments are written before the creation
	 * notification goes out, so observers see the test's values.
	 */
	FMassEntityHandle CreateEntity(TConstArrayView<const UScriptStruct*> Types = {}, TConstArrayView<FInstancedStruct> InitialFragments = {}
		, const FMassArchetypeSharedFragmentValues& SharedFragments = FMassArchetypeSharedFragmentValues());

	/** A proxy outered to the client net subsystem, as received proxies are. Null, with a test error, outside client worlds. */
	UMassNetGenericProxy* MakeClientProxy(FMassEntityHandle ClientEntity);

	/** A proxy outered to the server net subsystem, as pooled proxies are. Null, with a test error, outside server worlds. */
	UMassNetGenericProxy* MakeServerProxy();

	/**
	 * Raises the event a client raises when a proxy's object references land in its entity. A null Proxy is broadcast as is.
	 * False, with a test error, outside client worlds.
	 */
	bool BroadcastObjectRefsApplied(UMassNetGenericProxy* Proxy);

	/** Runs Processor once with DeltaSeconds, then flushes the commands it deferred. False, with a test error, for a null Processor. */
	bool RunProcessor(UMassProcessor* Processor, float DeltaSeconds = 0.f);

	/** One instance per class per test, initialized against the test world's entity manager. Null, with a test error, on failure. */
	template <typename TProcessor>
	TProcessor* GetProcessor()
	{
		TProcessor* const Processor = Cast<TProcessor>(GetOrCreateProcessor(TProcessor::StaticClass()));
		if (Processor == nullptr)
		{
			GetTestRunner().AddError(FString::Printf(TEXT("Could not create processor %s"), *TProcessor::StaticClass()->GetName()));
		}
		return Processor;
	}

	/** GetProcessor for a class known only at run time. */
	UMassProcessor* GetProcessor(UClass* ProcessorClass);

	template <typename TProcessor>
	bool RunProcessor(const float DeltaSeconds = 0.f)
	{
		return RunProcessor(GetProcessor<TProcessor>(), DeltaSeconds);
	}

	/** Moves the world clock processors read through UWorld::GetTimeSeconds. */
	void AdvanceWorldTime(double Seconds);

	void FlushCommands();
	bool HasPendingCommands() const;

	/** False, with a test error, for an invalid entity. */
	template <typename TTag>
	bool AddTag(const FMassEntityHandle Entity)
	{
		if (!CheckEntityValid(Entity))
		{
			return false;
		}
		EntityManager->AddTagToEntity(Entity, TTag::StaticStruct());
		return true;
	}

	/** False, with a test error, for an invalid entity. */
	template <typename TTag>
	bool HasTag(const FMassEntityHandle Entity) const
	{
		return CheckEntityValid(Entity) && FMassEntityView(*EntityManager, Entity).HasTag<TTag>();
	}

	/**
	 * Null, with a test error, for an invalid entity or one without TFragment. Reads through the untyped accessor, which also
	 * accepts fragments holding object pointers.
	 */
	template <typename TFragment>
	TFragment* GetFragment(const FMassEntityHandle Entity) const
	{
		if (!CheckEntityValid(Entity))
		{
			return nullptr;
		}
		TFragment* const Fragment = EntityManager->GetFragmentDataStruct(Entity, TFragment::StaticStruct()).template GetPtr<TFragment>();
		if (Fragment == nullptr)
		{
			GetTestRunner().AddError(FString::Printf(TEXT("Entity %d has no %s"), Entity.Index, *TFragment::StaticStruct()->GetName()));
		}
		return Fragment;
	}

	/** False, with a test error, for an entity the test world's entity manager does not hold. */
	bool CheckEntityValid(FMassEntityHandle Entity) const;

	/** A transient mesh whose reference skeleton holds one root bone, BoneName. */
	USkeletalMesh* MakeTransientMeshWithBone(FName BoneName);

	/** The shared data of mesh MeshIndex of Handle's desc on the character subsystem. Null until the desc's components are built. */
	FMassInstancedSkinnedMeshComponentSharedData* FindDescMeshSharedData(FSkinnedMeshInstanceVisualizationDescHandle Handle, int32 MeshIndex) const;

	/** Entity's instance of mesh MeshIndex of Handle's desc. Invalid when Entity has none. */
	FPrimitiveInstanceId FindInstanceId(FSkinnedMeshInstanceVisualizationDescHandle Handle, int32 MeshIndex, FMassEntityHandle Entity) const;

	/** Whether the test world gets a physics scene. Defaults to server net modes, whose engine subsystems need one at begin play. */
	virtual bool NeedsPhysicsScene() const;

	/** Set from a derived constructor to run in another net mode. */
	ENetMode WorldNetMode = NM_Client;

	UWorld* World = nullptr;
	TSharedPtr<FMassEntityManager> EntityManager;
	UMassCharacterSubsystem* CharacterSubsystem = nullptr;

	/** Null outside NM_Client and NM_ListenServer. */
	UMassNetClientSubsystem* ClientSubsystem = nullptr;

	/** Null outside NM_DedicatedServer and NM_ListenServer. */
	UMassNetServerSubsystem* ServerSubsystem = nullptr;

private:
	UMassProcessor* GetOrCreateProcessor(UClass* ProcessorClass);

	TOptional<FScopedCharacterEntityConfigsCleared> EntityConfigsGuard;
	TOptional<UE::Mass::Testing::FScopedTestWorld> TestWorld;
	TArray<UMassProcessor*> Processors;
};

} // namespace UE::MassCharacters::Tests

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
