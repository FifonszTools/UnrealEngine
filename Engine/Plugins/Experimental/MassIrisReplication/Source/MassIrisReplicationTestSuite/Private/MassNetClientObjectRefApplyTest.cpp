// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "AITestsCommon.h"
#include "Engine/World.h"
#include "Mass/EntityManager.h"
#include "MassEntitySubsystem.h"
#include "MassEntityTestWorld.h"
#include "MassNetClientSubsystem.h"
#include "MassNetProfile.h"
#include "MassNetProfileBuilder.h"
#include "MassNetProxy.h"
#include "MassNetReplicatedOnceTestTypes.h"
#include "Misc/Optional.h"
#include "UObject/Package.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::MassIrisReplication::Tests::ObjectRefApply
{

constexpr EAutomationTestFlags WorldTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

// Arbitrary non-zero id. Zero is InvalidMassNetSchemaId.
constexpr FMassNetSchemaId TestSchemaId = 0xC3C3C3C3;
constexpr uint32 TestTemplateId = 0;
constexpr int32 ObjectSlot = 0;
constexpr int32 ClassSlot = 1;
constexpr int32 ExpectedOnce = 1;

const FName TestWorldName = TEXT("MassIrisReplicationTestWorld");

/**
 * A client world of its own per test, holding an entity with an object fragment and a class fragment, and a proxy whose
 * profile covers both, in that order.
 */
struct FObjectRefApplyTestBase : FAITestBase
{
	virtual bool SetUp() override
	{
		UE::Mass::Testing::FScopedTestWorld::FParams WorldParams;
		WorldParams.WorldName = TestWorldName;
		WorldParams.NetMode = NM_Client;
		TestWorld.Emplace(WorldParams);
		UWorld* const World = TestWorld->GetWorld();
		AITEST_TRUE("The test world is expected to run in the requested net mode", World->GetNetMode() == WorldParams.NetMode);

		UMassEntitySubsystem* const EntitySubsystem = World->GetSubsystem<UMassEntitySubsystem>();
		AITEST_NOT_NULL("The test world is expected to have an entity subsystem", EntitySubsystem);
		EntityManager = EntitySubsystem->GetMutableEntityManager().AsShared();
		ClientSubsystem = World->GetSubsystem<UMassNetClientSubsystem>();
		AITEST_NOT_NULL("The client test world is expected to have a client net subsystem", ClientSubsystem);

		const TSharedRef<FMassNetReplicationProfile> Profile = MakeShared<FMassNetReplicationProfile>();
		Profile->SchemaId = TestSchemaId;
		const FMassNetResolvedExclusions NoExclusions;
		Profile->Fragments.Add(FMassNetProfileBuilder::ScanFragment(*FObjectRefTestFragment_Object::StaticStruct(), NoExclusions));
		Profile->Fragments.Add(FMassNetProfileBuilder::ScanFragment(*FObjectRefTestFragment_PlainClass::StaticStruct(), NoExclusions));
		for (const FMassNetFragmentFieldDesc& FragmentDesc : Profile->Fragments)
		{
			Profile->NumObjectRefs += FragmentDesc.ObjectRefFields.Num();
		}

		const UScriptStruct* const FragmentTypes[] =
		{
			FObjectRefTestFragment_Object::StaticStruct(),
			FObjectRefTestFragment_PlainClass::StaticStruct()
		};
		Entity = EntityManager->CreateEntity(EntityManager->CreateArchetype(FragmentTypes));

		Proxy = NewAutoDestroyObject<UMassNetGenericProxy>(ClientSubsystem);
		Proxy->InitForSchema(Profile, TestTemplateId);
		Proxy->ClientEntityHandle = Entity;
		return true;
	}

	virtual void TearDown() override
	{
		ClientSubsystem = nullptr;
		EntityManager.Reset();
		TestWorld.Reset();
		FAITestBase::TearDown();
	}

protected:
	// The typed accessors reject these fragments, which hold object pointers.
	FObjectRefTestFragment_Object& GetObjectFragment() const
	{
		const UScriptStruct* const FragmentType = FObjectRefTestFragment_Object::StaticStruct();
		return EntityManager->GetFragmentDataStruct(Entity, FragmentType).Get<FObjectRefTestFragment_Object>();
	}

	FObjectRefTestFragment_PlainClass& GetClassFragment() const
	{
		const UScriptStruct* const FragmentType = FObjectRefTestFragment_PlainClass::StaticStruct();
		return EntityManager->GetFragmentDataStruct(Entity, FragmentType).Get<FObjectRefTestFragment_PlainClass>();
	}

	TOptional<UE::Mass::Testing::FScopedTestWorld> TestWorld;
	TSharedPtr<FMassEntityManager> EntityManager;
	UMassNetClientSubsystem* ClientSubsystem = nullptr;
	UMassNetGenericProxy* Proxy = nullptr;
	FMassEntityHandle Entity;
};


struct FObjectRefApplyWritesRefsIntoFragmentsTest : FObjectRefApplyTestBase
{
	virtual bool InstantTest() override
	{
		Proxy->ReplicatedObjectRefs[ObjectSlot] = GetTransientPackage();
		Proxy->ReplicatedObjectRefs[ClassSlot] = UMassNetGenericProxy::StaticClass();

		AITEST_TRUE("Matching references are expected to apply", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		AITEST_TRUE("The first slot is expected to land in the object fragment", GetObjectFragment().Object == GetTransientPackage());
		AITEST_TRUE("The second slot is expected to land in the class fragment", GetClassFragment().Class == UMassNetGenericProxy::StaticClass());

		Proxy->ReplicatedObjectRefs[ObjectSlot] = nullptr;
		AITEST_TRUE("A cleared reference is expected to apply", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		AITEST_NULL("A cleared slot is expected to clear its field", GetObjectFragment().Object.Get());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FObjectRefApplyWritesRefsIntoFragmentsTest
	, "System.Mass.IrisReplication.ObjectRefApply.WritesRefsIntoFragments", WorldTestFlags);


struct FObjectRefApplyClassMismatchWritesNullAndWarnsOnceTest : FObjectRefApplyTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("field expects Class"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		GetClassFragment().Class = UMassNetGenericProxy::StaticClass();
		Proxy->ReplicatedObjectRefs[ObjectSlot] = GetTransientPackage();
		Proxy->ReplicatedObjectRefs[ClassSlot] = GetTransientPackage();

		AITEST_TRUE("A class mismatch is expected to still apply", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		AITEST_NULL("A mismatched reference is expected to write null", GetClassFragment().Class.Get());
		AITEST_TRUE("A matching slot beside it is expected to apply", GetObjectFragment().Object == GetTransientPackage());

		AITEST_TRUE("A repeat mismatch is expected to apply", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		AITEST_NULL("A repeat mismatch is expected to write null", GetClassFragment().Class.Get());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FObjectRefApplyClassMismatchWritesNullAndWarnsOnceTest
	, "System.Mass.IrisReplication.ObjectRefApply.ClassMismatchWritesNullAndWarnsOnce", WorldTestFlags);


struct FObjectRefApplyLengthMismatchIsRefusedTest : FObjectRefApplyTestBase
{
	virtual bool InstantTest() override
	{
		GetTestRunner().AddExpectedErrorPlain(TEXT("Object reference array has"), EAutomationExpectedErrorFlags::Contains, ExpectedOnce);

		Proxy->ReplicatedObjectRefs.Add(GetTransientPackage());
		Proxy->ReplicatedObjectRefs[ObjectSlot] = GetTransientPackage();

		AITEST_FALSE("A length mismatch is expected to refuse the apply", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		AITEST_NULL("A refused apply is expected to write nothing", GetObjectFragment().Object.Get());
		AITEST_FALSE("A repeat mismatch is expected to be refused", ClientSubsystem->ApplyProxyObjectRefsToEntity(Proxy, Entity));
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FObjectRefApplyLengthMismatchIsRefusedTest
	, "System.Mass.IrisReplication.ObjectRefApply.LengthMismatchIsRefused", WorldTestFlags);


struct FObjectRefApplyTickBroadcastsAppliedRefsTest : FObjectRefApplyTestBase
{
	virtual bool InstantTest() override
	{
		const int32 ExpectedBroadcasts = 1;
		TArray<UMassNetGenericProxy*> AppliedProxies;
		const FDelegateHandle AppliedHandle = ClientSubsystem->OnClientProxyObjectRefsApplied.AddLambda(
			[&AppliedProxies](UMassNetGenericProxy* AppliedProxy)
			{
				AppliedProxies.Add(AppliedProxy);
			});

#if WITH_MASSENTITY_DEBUG
		const int32 EntityCountBefore = EntityManager->DebugGetEntityCount();
#endif
		// The proxy already has its entity, so registering only starts tracking it.
		ClientSubsystem->RegisterClientProxy(Proxy);
#if WITH_MASSENTITY_DEBUG
		const int32 EntityCountAfterRegister = EntityManager->DebugGetEntityCount();
#endif
		Proxy->ReplicatedObjectRefs[ObjectSlot] = GetTransientPackage();
		Proxy->bReplicatedObjectRefsDirty = true;

		ClientSubsystem->TickClientProxies();
		const int32 BroadcastsAfterApply = AppliedProxies.Num();
		const bool bAppliedProxyBroadcast = AppliedProxies.Contains(Proxy);
		const bool bDirtyAfterApply = Proxy->bReplicatedObjectRefsDirty;

		ClientSubsystem->TickClientProxies();
		const int32 BroadcastsAfterCleanTick = AppliedProxies.Num();

		ClientSubsystem->OnClientProxyObjectRefsApplied.Remove(AppliedHandle);
		ClientSubsystem->UnregisterClientProxy(Proxy);

#if WITH_MASSENTITY_DEBUG
		AITEST_EQUAL("Registering a proxy that has its entity is expected to create none", EntityCountAfterRegister, EntityCountBefore);
#else
		// The entity count check is skipped, since the entity manager only counts entities with WITH_MASSENTITY_DEBUG.
#endif
		AITEST_EQUAL("A dirty reference array is expected to broadcast once", BroadcastsAfterApply, ExpectedBroadcasts);
		AITEST_TRUE("The broadcast is expected to carry the applied proxy", bAppliedProxyBroadcast);
		AITEST_FALSE("A successful apply is expected to clear the dirty flag", bDirtyAfterApply);
		AITEST_TRUE("The reference is expected to be in the fragment by the broadcast", GetObjectFragment().Object == GetTransientPackage());
		AITEST_EQUAL("A clean reference array is expected to broadcast nothing", BroadcastsAfterCleanTick, BroadcastsAfterApply);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(FObjectRefApplyTickBroadcastsAppliedRefsTest
	, "System.Mass.IrisReplication.ObjectRefApply.TickBroadcastsAppliedRefs", WorldTestFlags);

} // namespace UE::MassIrisReplication::Tests::ObjectRefApply

UE_ENABLE_OPTIMIZATION_SHIP

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
