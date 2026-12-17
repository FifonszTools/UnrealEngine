// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"

#include "Mass/EntityBuilder.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"


UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

/**
 * Tests to be added:
 * - test observers triggering as expected, i.e. respecting the construction context
 * - entity grouping
 */

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::SimpleBuild", "[Mass][EntityBuilder]")
{
#if WITH_MASSENTITY_DEBUG
	int32 EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	int32 SomeCounter = 1;
	int32 EntitiesCreatedThisStep = 0;

	{
		FEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false)
			.Add_GetRef<FTestFragment_Int>(SomeCounter++);
		EntityBuilder.Commit();
		EntitiesCreatedThisStep = 1;
	}
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with basic use");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	{
		FEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false);

		ON_SCOPE_EXIT
		{
			EntityBuilder.Commit();
		};

		EntityBuilder.Add_GetRef<FTestFragment_Int>(SomeCounter++);
	}
	EntitiesCreatedThisStep = 1;
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with ON_SCOPE_EXIT");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	{
		FScopedEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false)
			.Add_GetRef<FTestFragment_Int>(SomeCounter++);
	}
	EntitiesCreatedThisStep = 1;
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with scoped builder");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	{
		FScopedEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false)
			.Add_GetRef<FTestFragment_Int>(SomeCounter++);

		FEntityBuilder EntityBuilder2 = EntityBuilder;
		EntityBuilder2.Commit();
	}
	EntitiesCreatedThisStep = 2;
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with with a scoped builder and its regular copy");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	{
		FEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false)
			.Add_GetRef<FTestFragment_Int>(SomeCounter++);
		EntityBuilder.Commit();

		FEntityBuilder EntityBuilder2 = EntityBuilder;
	}
	EntitiesCreatedThisStep = 1;
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with Commit and an abandoned copy of a builder");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
	{
		FEntityBuilder EntityBuilder(*EntityManager.Get());
		EntityBuilder.SetForceDeferredCommit(false)
			.Add_GetRef<FTestFragment_Int>(SomeCounter++);

		FEntityBuilder EntityBuilder2 = EntityBuilder;
		EntityBuilder2.Commit();

		EntityBuilder.Reset();
	}
	EntitiesCreatedThisStep = 1;
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities created with committed copy and abandoned original builder");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated == EntitiesCreatedThisStep);
	EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::Abort", "[Mass][EntityBuilder]")
{
	{
		FEntityBuilder Builder(EntityManager.ToSharedRef());
		Builder.Add<FTestFragment_Int>();
		FMassEntityHandle ReservedEntityHandle = Builder.GetOrReserveEntityHandle();
		{
			const bool bValid = EntityManager->IsEntityValid(ReservedEntityHandle);
			INFO("Before committing the entity handle is reserved");
			CHECK(bValid);
			const bool bIsBuilt = EntityManager->IsEntityActive(ReservedEntityHandle);
			INFO("Before committing the entity is already created");
			CHECK_FALSE(bIsBuilt);
		}
		Builder.Reset();
		{
			const bool bValid = EntityManager->IsEntityValid(ReservedEntityHandle);
			INFO("After resetting the entity handle is still valid");
			CHECK_FALSE(bValid);
		}
	}
	FMassEntityHandle AbandonedEntityHandle;
	{
		FEntityBuilder Builder(EntityManager.ToSharedRef());
		Builder.Add<FTestFragment_Int>();
		AbandonedEntityHandle = Builder.GetOrReserveEntityHandle();
	}
	{
		const bool bValid = EntityManager->IsEntityValid(AbandonedEntityHandle);
		INFO("After builder's destruction without committing the entity handle is still valid");
		CHECK_FALSE(bValid);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::OneLiner", "[Mass][EntityBuilder]")
{
	int32 TotalCountCreated = 0;
	{
		FMassEntityHandle CreatedEntity = EntityManager->MakeEntityBuilder()
			.SetForceDeferredCommit(false)
			.Add<FTestFragment_Int>().Commit();
		++TotalCountCreated;

		const bool bIsBuilt = EntityManager->IsEntityActive(CreatedEntity);
		INFO("The entity has been created");
		CHECK(bIsBuilt);
#if WITH_MASSENTITY_DEBUG
		INFO("Only a single entity has been created");
		CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == TotalCountCreated);
#endif // WITH_MASSENTITY_DEBUG
	}
	{
		FEntityBuilder EntityBuilder = EntityManager->MakeEntityBuilder()
			.SetForceDeferredCommit(false)
			.Add<FTestFragment_Int>();
		EntityBuilder.Commit();
		++TotalCountCreated;
	}
#if WITH_MASSENTITY_DEBUG
	INFO("The number of entities created matches expectations");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == TotalCountCreated);
#endif // WITH_MASSENTITY_DEBUG
	{
		// we're not committing so this builder won't create an entity.
		EntityManager->MakeEntityBuilder().Add<FTestFragment_Int>();

		// similarly here, even reserving the entity won't result in building that entity without manual `Commit` call.
		FMassEntityHandle ReservedEntity = EntityManager->MakeEntityBuilder().Add<FTestFragment_Int>().GetOrReserveEntityHandle();
	}
#if WITH_MASSENTITY_DEBUG
	INFO("The number of entities created after not committing builders");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == TotalCountCreated);
#endif // WITH_MASSENTITY_DEBUG
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::Copy", "[Mass][EntityBuilder]")
{
	const int32 ValueA = 1;
	FEntityBuilder BuilderA(*EntityManager.Get());
	BuilderA.SetForceDeferredCommit(false);
	BuilderA.Add<FTestFragment_Int>(ValueA);

	const int32 ValueB = ValueA + 1;
	FEntityBuilder BuilderB = EntityManager->MakeEntityBuilder();
	BuilderB.SetForceDeferredCommit(false);
	BuilderB.Add<FTestFragment_Int>(ValueB);

	// a different way of setting the value
	FEntityBuilder BuilderC = BuilderA;
	BuilderC.GetOrCreate<FTestFragment_Int>().Value = ValueB;

	BuilderA.Commit();
	BuilderB.Commit();
	BuilderC.Commit();

	FTestFragment_Int* FragmentA = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(BuilderA.GetOrReserveEntityHandle());
	INFO("The original entity has the expected fragment");
	REQUIRE(FragmentA != nullptr);
	INFO("The value of the original entity's fragment matches expectations");
	CHECK(FragmentA->Value == ValueA);

	FTestFragment_Int* FragmentB = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(BuilderB.GetOrReserveEntityHandle());
	INFO("The copied entity has the expected fragment");
	REQUIRE(FragmentB != nullptr);
	INFO("The value of the copied entity's fragment matches expectations");
	CHECK(FragmentB->Value == ValueB);

	FTestFragment_Int* FragmentC = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(BuilderC.GetOrReserveEntityHandle());
	INFO("The other copied entity has the expected fragment");
	REQUIRE(FragmentC != nullptr);
	INFO("The value of the other copied entity's fragment matches expectations");
	CHECK(FragmentC->Value == FragmentB->Value);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::Override", "[Mass][EntityBuilder]")
{
	FEntityBuilder BuilderA(*EntityManager.Get());
	BuilderA.Add<FTestFragment_Int>();

	FEntityBuilder BuilderB(*EntityManager.Get());
	BuilderB.Add<FTestFragment_Float>();

	FEntityBuilder BuilderC = BuilderB;

	FMassEntityHandle EntityA = BuilderA.GetOrReserveEntityHandle();
	FMassEntityHandle EntityB = BuilderB.GetOrReserveEntityHandle();
	FMassEntityHandle EntityC = BuilderC.GetOrReserveEntityHandle();

	INFO("Entities reserved by different builders, A|B");
	CHECK_FALSE(EntityA == EntityB);
	INFO("Entities reserved by different builders, A|C");
	CHECK_FALSE(EntityA == EntityC);
	INFO("Entities reserved by different builders, B|C");
	CHECK_FALSE(EntityB == EntityC);

	// the following operation is expected to stomp the settings of the target builder, but not the entity
	BuilderB = BuilderA;
	FMassEntityHandle EntityB2 = BuilderB.GetOrReserveEntityHandle();
	INFO("The uncommitted (i.e. reserved) entity handle does not change with builder's config override");
	CHECK(EntityB == EntityB2);

	// overriding a committed builder results in creation of a new handle.
	BuilderC.Commit();
	BuilderC = BuilderA;
	FMassEntityHandle EntityC2 = BuilderC.GetOrReserveEntityHandle();
	INFO("The committed entity handle differs from the new one");
	CHECK(EntityC != EntityC2);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::PassOver", "[Mass][EntityBuilder]")
{
	{
		FEntityBuilder BuilderA(*EntityManager.Get());
		BuilderA.Add<FTestFragment_Int>();
		// forces handle reservation
		FMassEntityHandle EntityA = BuilderA.GetOrReserveEntityHandle();

		FMassEntityHandle EntityB;
		{
			FEntityBuilder BuilderB(*EntityManager.Get());
			BuilderB.Add<FTestFragment_Float>();
			EntityB = BuilderB.GetOrReserveEntityHandle();
			BuilderA = MoveTemp(BuilderB);
		}

		// at this point EntityB should be valid while the original EntityA not
		INFO("The original entity is invalid");
		CHECK(EntityManager->IsEntityValid(EntityA) == false);
		INFO("The passed-over entity entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityB));
	}

	{
		FEntityBuilder BuilderA(*EntityManager.Get());
		BuilderA.SetForceDeferredCommit(false);
		BuilderA.Add<FTestFragment_Int>();
		// forces handle reservation
		FMassEntityHandle EntityA = BuilderA.Commit();

		FMassEntityHandle EntityB;
		{
			FEntityBuilder BuilderB(*EntityManager.Get());
			BuilderB.Add<FTestFragment_Float>();
			EntityB = BuilderB.GetOrReserveEntityHandle();
			BuilderA = MoveTemp(BuilderB);
		}

		// at this point both EntityA and EntityB should be valid
		INFO("The original entity is valid, since it was committed");
		CHECK(EntityManager->IsEntityValid(EntityA));
		INFO("The original entity is active");
		CHECK(EntityManager->IsEntityActive(EntityA));
		INFO("The passed-over entity entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityB));
	}

	{
		FEntityBuilder BuilderA(*EntityManager.Get());
		BuilderA.Add<FTestFragment_Int>();
		// forces handle reservation
		FMassEntityHandle EntityA = BuilderA.GetOrReserveEntityHandle();

		FMassEntityHandle EntityB;
		{
			FEntityBuilder BuilderB(*EntityManager.Get());
			BuilderB.SetForceDeferredCommit(false);
			BuilderB.Add<FTestFragment_Float>();
			EntityB = BuilderB.Commit();
			BuilderA = MoveTemp(BuilderB);
		}

		// at this point both EntityA and EntityB should be valid, but only EntityB should be active (commited).
		INFO("The original entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityA));
		INFO("The original entity is NOT active");
		CHECK(EntityManager->IsEntityActive(EntityA) == false);
		INFO("The secondary entity entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityB));
		INFO("The secondary entity is active");
		CHECK(EntityManager->IsEntityActive(EntityB));
	}

	{
		FEntityBuilder BuilderA(*EntityManager.Get());
		BuilderA.SetForceDeferredCommit(false)
			.Add<FTestFragment_Int>();
		// forces handle reservation
		FMassEntityHandle EntityA = BuilderA.Commit();

		FMassEntityHandle EntityB;
		{
			FEntityBuilder BuilderB(*EntityManager.Get());
			BuilderB.SetForceDeferredCommit(false)
				.Add<FTestFragment_Float>();
			EntityB = BuilderB.Commit();
			BuilderA = MoveTemp(BuilderB);
		}

		// at this point both EntityA and EntityB should be valid and active (commited).
		INFO("The original entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityA));
		INFO("The original entity is active");
		CHECK(EntityManager->IsEntityActive(EntityA));
		INFO("The secondary entity entity is valid");
		CHECK(EntityManager->IsEntityValid(EntityB));
		INFO("The secondary entity is active");
		CHECK(EntityManager->IsEntityActive(EntityB));

		// ensureMsgf at MassEntityBuilder.cpp:278 fires only once per process (one-time guard).
		// SyncBuildingAsyncSubmission test typically consumes it first. Use FEnsureScope to catch if it does fire.
		{
			FEnsureScope EnsureScope;
			BuilderA.Commit();
		}

		FMassEntityHandle EntityA2 = BuilderA.GetOrReserveEntityHandle();
		INFO("The entity handle is the same as the builder's that has been moved");
		CHECK(EntityA2 == EntityB);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::Reuse", "[Mass][EntityBuilder]")
{
	FEntityBuilder Builder = EntityManager->MakeEntityBuilder();
	Builder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Int>();

	auto TestBuilder = [this, &Builder](const FMassArchetypeHandle& ExpectedArchetype)
	{
		TArray<const FMassEntityHandle> Entities = {
			Builder.CommitAndReprepare()
			, Builder.CommitAndReprepare()
		};

		const FMassArchetypeHandle LocalArchetype = Builder.GetArchetypeHandle();
		INFO("Two entities created sequentially");
		CHECK_FALSE(Entities[0] == Entities[1]);
		INFO("Entities' archetype");
		CHECK(EntityManager->GetArchetypeForEntity(Entities[0]) == EntityManager->GetArchetypeForEntity(Entities[1]));
		INFO("Builders archetype and entities' archetype");
		CHECK(Builder.GetArchetypeHandle() == EntityManager->GetArchetypeForEntity(Entities[0]));
		INFO("Archetype matches expectations");
		CHECK(EntityManager->GetArchetypeForEntity(Entities[0]) == ExpectedArchetype);
	};

	TestBuilder(IntsArchetype);
	Builder.Add<FTestFragment_Float>();
	TestBuilder(FloatsIntsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::DuringProcessing", "[Mass][EntityBuilder]")
{
	constexpr int32 NumIterations = 5;
	// creating a single entity to enforce the execution function of the processor we're going to use to execute
	// exactly once
	EntityManager->CreateEntity(IntsArchetype);

	TArray<FMassEntityHandle> EntityHandles;

	constexpr int32 InitialValueToSet = 100;
	int32 ValueToSet = InitialValueToSet;
	UMassLLTProcessorBase* Processor = NewTestProcessor<UMassLLTProcessorBase>(EntityManager);
	Processor->ForEachEntityChunkExecutionFunction = [&ValueToSet, &EntityHandles](FMassExecutionContext& Context)
	{
		FEntityBuilder AsyncBuilder = Context.GetEntityManagerChecked().MakeEntityBuilder();
		AsyncBuilder.Add<FTestFragment_Int>(ValueToSet++);
		EntityHandles.Add(AsyncBuilder.Commit());
	};
	Processor->EntityQuery.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);

	FMassProcessingContext ProcessingContext(EntityManager, /*DeltaSeconds=*/0.f, /*bFlushCommandBuffer=*/false);

	for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
	{
		Executor::RunProcessorsView(MakeArrayView(reinterpret_cast<UMassProcessor**>(&Processor), 1), ProcessingContext);
		INFO("Number of entities after iteration " << Iteration);
		REQUIRE(EntityHandles.Num() == Iteration + 1);
	}

	for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
	{
		INFO("(NOT) Entity " << Iteration << " is `created`");
		CHECK_FALSE(EntityManager->IsEntityBuilt(EntityHandles[Iteration]));
	}

	EntityManager->FlushCommands();

	for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
	{
		INFO("Entity " << Iteration << " is `created`");
		CHECK(EntityManager->IsEntityBuilt(EntityHandles[Iteration]));
		INFO("Entity " << Iteration << " has the right archetype");
		CHECK(EntityManager->GetArchetypeForEntity(EntityHandles[Iteration]) == IntsArchetype);
		if (Iteration + 1 < NumIterations)
		{
			INFO("(NOT) Entity handles are the same " << Iteration);
			CHECK_FALSE(EntityHandles[Iteration] == EntityHandles[Iteration + 1]);
		}
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::SyncBuildingAsyncSubmission", "[Mass][EntityBuilder]")
{
	// creating a single entity to enforce the execution function of the processor we're going to use to execute
	// exactly once
	EntityManager->CreateEntity(IntsArchetype);

	FEntityBuilder SyncBuilder = EntityManager->MakeEntityBuilder();
	SyncBuilder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Int>();

	const FMassEntityHandle ReservedHandle = SyncBuilder.GetOrReserveEntityHandle();

	int32 ProcessedEntitiesCount = 0;
	UMassLLTProcessorBase* Processor = NewTestProcessor<UMassLLTProcessorBase>(EntityManager);
	Processor->ForEachEntityChunkExecutionFunction = [&SyncBuilder, &ProcessedEntitiesCount](FMassExecutionContext& Context)
	{
		SyncBuilder.Commit();
		ProcessedEntitiesCount += Context.GetNumEntities();
	};
	Processor->EntityQuery.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);

	FMassProcessingContext ProcessingContext(EntityManager, /*DeltaSeconds=*/0.f, /*bFlushCommandBuffer=*/false);
	Executor::RunProcessorsView(MakeArrayView(reinterpret_cast<UMassProcessor**>(&Processor), 1), ProcessingContext);

	INFO("Number of fully-formed entities expected");
	CHECK(ProcessedEntitiesCount == 1);
	INFO("The entity handle before and after async commit");
	CHECK(ReservedHandle == SyncBuilder.GetOrReserveEntityHandle());
	INFO("The Builder is in `Committed` state");
	CHECK(SyncBuilder.IsCommitted());
	// since the commands are not flushed yet, due to ProcessingContext's values, we expect the entity to not be created yet
	INFO("(NOT) the entity has been created");
	CHECK_FALSE(EntityManager->IsEntityBuilt(ReservedHandle));

	// Second execution of the processor shouldn't change a thing - the commit triggers an ensure
	// because it's trying to commit an already-committed builder.
	// Note: ensureMsgf at MassEntityBuilder.cpp:278 fires only once per process. PassOver test may
	// have consumed it first. Use FEnsureScope to absorb if it does fire.
	{
		FEnsureScope EnsureScope;
		Executor::RunProcessorsView(MakeArrayView(reinterpret_cast<UMassProcessor**>(&Processor), 1), ProcessingContext);
	}

	INFO("Run 2: The entity handle before and after async commit");
	CHECK(ReservedHandle == SyncBuilder.GetOrReserveEntityHandle());
	INFO("Run 2: The Builder is in `Committed` state");
	CHECK(SyncBuilder.IsCommitted());
	// since the commands are not flushed yet, due to ProcessingContext's values, we expect the entity to not be created yet
	INFO("(NOT) Run 2: the entity has been created");
	CHECK_FALSE(EntityManager->IsEntityBuilt(ReservedHandle));

	EntityManager->FlushCommands();
#if WITH_MASSENTITY_DEBUG
	INFO("Number of entities in the target archetype, after flushing");
	CHECK(EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == 2);
#endif // WITH_MASSENTITY_DEBUG
	INFO("the entity has been created");
	CHECK(EntityManager->IsEntityBuilt(ReservedHandle));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::AllElements", "[Mass][EntityBuilder]")
{
	const int32 TestIntValue = 17;
	const float TestFloatValue = 3.1415f;
	const float TestSharedFloatValue = 2.71828f;
	const int32 TestSharedIntValue = 1009;

	// quick builder just to create an entity with known properties
	FEntityBuilder Builder(EntityManager.ToSharedRef());
	Builder.SetForceDeferredCommit(false);
	Builder.Add<FTestFragment_Int>(TestIntValue);
	Builder.Add<FTestFragment_Float>(TestFloatValue);
	Builder.Add<FTestTag_B>();
	Builder.Add<FTestSharedFragment_Float>(TestSharedFloatValue);
	Builder.Add<FTestConstSharedFragment_Int>(TestSharedIntValue);

	FMassEntityHandle OriginalEntity = Builder.Commit();

	FMassArchetypeCompositionDescriptor PredictedComposition;
	PredictedComposition.Add<FTestFragment_Int>();
	PredictedComposition.Add<FTestFragment_Float>();
	PredictedComposition.Add<FTestTag_B>();
	PredictedComposition.Add<FTestSharedFragment_Float>();
	PredictedComposition.Add<FTestConstSharedFragment_Int>();

	// testing composition
	const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(OriginalEntity);
	const FMassArchetypeCompositionDescriptor& ArchetypeComposition = EntityManager->GetArchetypeComposition(ArchetypeHandle);
	INFO("Resulting archetype composition matches prediction");
	CHECK(ArchetypeComposition.IsEquivalent(PredictedComposition));

	// test entity fragment values
	{
		FTestFragment_Int* IntFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(OriginalEntity);
		INFO("Created entity has the int fragment");
		REQUIRE(IntFragmentInstance != nullptr);
		INFO("Resulting Int fragment value");
		CHECK(IntFragmentInstance->Value == TestIntValue);
	}
	{
		FTestFragment_Float* FloatFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(OriginalEntity);
		INFO("Created entity has the float fragment");
		REQUIRE(FloatFragmentInstance != nullptr);
		INFO("Resulting Float fragment value");
		CHECK(FloatFragmentInstance->Value == TestFloatValue);
	}
	{
		FTestSharedFragment_Float* SharedFragmentInstance = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(OriginalEntity);
		INFO("Created entity has the shared float fragment");
		REQUIRE(SharedFragmentInstance != nullptr);
		INFO("Resulting shared Float fragment value");
		CHECK(SharedFragmentInstance->Value == TestSharedFloatValue);
	}
	{
		FTestConstSharedFragment_Int* ConstSharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(OriginalEntity);
		INFO("Created entity has the const shared int fragment");
		REQUIRE(ConstSharedFragmentInstance != nullptr);
		INFO("Resulting const shared Int fragment value");
		CHECK(ConstSharedFragmentInstance->Value == TestSharedIntValue);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::CopyEntity", "[Mass][EntityBuilder]")
{
	const int32 TestIntValue = 17;
	const float TestFloatValue = 3.1415f;
	const float TestSharedFloatValue = 2.71828f;
	const int32 TestSharedIntValue = 1009;

	// quick builder just to create an entity with known properties
	FEntityBuilder SetupBuilder(EntityManager.ToSharedRef());
	SetupBuilder.SetForceDeferredCommit(false);
	SetupBuilder.Add<FTestFragment_Int>(TestIntValue);
	SetupBuilder.Add<FTestFragment_Float>(TestFloatValue);
	SetupBuilder.Add<FTestTag_B>();
	SetupBuilder.Add<FTestSharedFragment_Float>(TestSharedFloatValue);
	SetupBuilder.Add<FTestConstSharedFragment_Int>(TestSharedIntValue);

	FMassEntityHandle OriginalEntity = SetupBuilder.Commit();

	// now copy the entity
	FEntityBuilder Builder(EntityManager.ToSharedRef());
	Builder.SetForceDeferredCommit(false);
	Builder.CopyDataFromEntity(OriginalEntity);

	const FMassEntityHandle NewEntityHandle = Builder.Commit();

	INFO("Source and target entities are in the same archetype");
	CHECK(EntityManager->GetArchetypeForEntity(OriginalEntity) == EntityManager->GetArchetypeForEntity(NewEntityHandle));

	// test entity fragment values on the copy
	{
		FTestFragment_Int* IntFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(NewEntityHandle);
		INFO("Copied entity has the int fragment");
		REQUIRE(IntFragmentInstance != nullptr);
		INFO("Resulting Int fragment value");
		CHECK(IntFragmentInstance->Value == TestIntValue);
	}
	{
		FTestFragment_Float* FloatFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(NewEntityHandle);
		INFO("Copied entity has the float fragment");
		REQUIRE(FloatFragmentInstance != nullptr);
		INFO("Resulting Float fragment value");
		CHECK(FloatFragmentInstance->Value == TestFloatValue);
	}
	{
		FTestSharedFragment_Float* SharedFragmentInstance = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(NewEntityHandle);
		INFO("Copied entity has the shared float fragment");
		REQUIRE(SharedFragmentInstance != nullptr);
		INFO("Resulting shared Float fragment value");
		CHECK(SharedFragmentInstance->Value == TestSharedFloatValue);
	}
	{
		FTestConstSharedFragment_Int* ConstSharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(NewEntityHandle);
		INFO("Copied entity has the const shared int fragment");
		REQUIRE(ConstSharedFragmentInstance != nullptr);
		INFO("Resulting const shared Int fragment value");
		CHECK(ConstSharedFragmentInstance->Value == TestSharedIntValue);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::Append", "[Mass][EntityBuilder]")
{
	const int32 TestIntValue = 17;
	const float TestFloatValue = 3.1415f;
	const float TestSharedFloatValue = 2.71828f;
	const int32 TestSharedIntValue = 1009;

	// quick builder just to create an entity with known properties
	FEntityBuilder SetupBuilder(EntityManager.ToSharedRef());
	SetupBuilder.SetForceDeferredCommit(false);
	SetupBuilder.Add<FTestFragment_Int>(TestIntValue);
	SetupBuilder.Add<FTestFragment_Float>(TestFloatValue);
	SetupBuilder.Add<FTestTag_B>();
	SetupBuilder.Add<FTestSharedFragment_Float>(TestSharedFloatValue);
	SetupBuilder.Add<FTestConstSharedFragment_Int>(TestSharedIntValue);

	FMassEntityHandle OriginalEntity = SetupBuilder.Commit();

	// now append from the entity
	FEntityBuilder Builder(EntityManager.ToSharedRef());
	// adding something the appending won't add, just to remove it later and test the result
	Builder.Add<FTestTag_A>();
	Builder.AppendDataFromEntity(OriginalEntity);

	const FMassEntityHandle NewEntityHandle = Builder.SetForceDeferredCommit(false).Commit();

	EntityManager->RemoveTagFromEntity(NewEntityHandle, FTestTag_A::StaticStruct());

	INFO("Source and target entities are in the same archetype");
	CHECK(EntityManager->GetArchetypeForEntity(OriginalEntity) == EntityManager->GetArchetypeForEntity(NewEntityHandle));

	// test entity fragment values on the appended entity
	{
		FTestFragment_Int* IntFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(NewEntityHandle);
		INFO("Appended entity has the int fragment");
		REQUIRE(IntFragmentInstance != nullptr);
		INFO("Resulting Int fragment value");
		CHECK(IntFragmentInstance->Value == TestIntValue);
	}
	{
		FTestFragment_Float* FloatFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(NewEntityHandle);
		INFO("Appended entity has the float fragment");
		REQUIRE(FloatFragmentInstance != nullptr);
		INFO("Resulting Float fragment value");
		CHECK(FloatFragmentInstance->Value == TestFloatValue);
	}
	{
		FTestSharedFragment_Float* SharedFragmentInstance = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(NewEntityHandle);
		INFO("Appended entity has the shared float fragment");
		REQUIRE(SharedFragmentInstance != nullptr);
		INFO("Resulting shared Float fragment value");
		CHECK(SharedFragmentInstance->Value == TestSharedFloatValue);
	}
	{
		FTestConstSharedFragment_Int* ConstSharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(NewEntityHandle);
		INFO("Appended entity has the const shared int fragment");
		REQUIRE(ConstSharedFragmentInstance != nullptr);
		INFO("Resulting const shared Int fragment value");
		CHECK(ConstSharedFragmentInstance->Value == TestSharedIntValue);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::WithInstancedStructs", "[Mass][EntityBuilder]")
{
	const int32 TestIntValue = 17;
	const float TestFloatValue = 3.1415f;
	const float TestSharedFloatValue = 2.71828f;
	const int32 TestSharedIntValue = 1009;

	// quick builder just to create an entity with known properties
	FEntityBuilder Builder(EntityManager.ToSharedRef());
	Builder.SetForceDeferredCommit(false);

	FInstancedStruct ElementInstance;

	// adding "wrong value" first to verify that the last "add" will hold
	ElementInstance.InitializeAs<FTestFragment_Int>();
	Builder.Add(ElementInstance);
	ElementInstance.InitializeAs<FTestFragment_Int>(TestIntValue);
	Builder.Add(ElementInstance);

	ElementInstance.InitializeAs<FTestFragment_Float>();
	Builder.Add(MoveTemp(ElementInstance));
	ElementInstance.InitializeAs<FTestFragment_Float>(TestFloatValue);
	Builder.Add(MoveTemp(ElementInstance));

	ElementInstance.InitializeAs<FTestSharedFragment_Float>();
	Builder.Add(MoveTemp(ElementInstance));
	ElementInstance.InitializeAs<FTestSharedFragment_Float>(TestSharedFloatValue);
	Builder.Add(MoveTemp(ElementInstance));

	ElementInstance.InitializeAs<FTestConstSharedFragment_Int>();
	Builder.Add(ElementInstance);
	ElementInstance.InitializeAs<FTestConstSharedFragment_Int>(TestSharedIntValue);
	Builder.Add(ElementInstance);

	// tags cannot be added as instanced structs
	Builder.Add<FTestTag_B>();

	FMassEntityHandle OriginalEntity = Builder.Commit();

	FMassArchetypeCompositionDescriptor PredictedComposition;
	PredictedComposition.Add<FTestFragment_Int>();
	PredictedComposition.Add<FTestFragment_Float>();
	PredictedComposition.Add<FTestTag_B>();
	PredictedComposition.Add<FTestSharedFragment_Float>();
	PredictedComposition.Add<FTestConstSharedFragment_Int>();

	// testing composition
	const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(OriginalEntity);
	const FMassArchetypeCompositionDescriptor& ArchetypeComposition = EntityManager->GetArchetypeComposition(ArchetypeHandle);
	INFO("Resulting archetype composition matches prediction");
	CHECK(ArchetypeComposition.IsEquivalent(PredictedComposition));

	// test entity fragment values
	{
		FTestFragment_Int* IntFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(OriginalEntity);
		INFO("Created entity has the int fragment");
		REQUIRE(IntFragmentInstance != nullptr);
		INFO("Resulting Int fragment value");
		CHECK(IntFragmentInstance->Value == TestIntValue);
	}
	{
		FTestFragment_Float* FloatFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(OriginalEntity);
		INFO("Created entity has the float fragment");
		REQUIRE(FloatFragmentInstance != nullptr);
		INFO("Resulting Float fragment value");
		CHECK(FloatFragmentInstance->Value == TestFloatValue);
	}
	{
		FTestSharedFragment_Float* SharedFragmentInstance = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(OriginalEntity);
		INFO("Created entity has the shared float fragment");
		REQUIRE(SharedFragmentInstance != nullptr);
		INFO("Resulting shared Float fragment value");
		CHECK(SharedFragmentInstance->Value == TestSharedFloatValue);
	}
	{
		FTestConstSharedFragment_Int* ConstSharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(OriginalEntity);
		INFO("Created entity has the const shared int fragment");
		REQUIRE(ConstSharedFragmentInstance != nullptr);
		INFO("Resulting const shared Int fragment value");
		CHECK(ConstSharedFragmentInstance->Value == TestSharedIntValue);
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MoveAssignComposition", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FEntityBuilder SourceBuilder(*EntityManager.Get());
	SourceBuilder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Float>();

	FEntityBuilder TargetBuilder(*EntityManager.Get());
	TargetBuilder.Add<FTestFragment_Int>();
	// forcing the target's archetype cache so the move has to refresh it, not just the composition
	(void)TargetBuilder.GetArchetypeHandle();

	TargetBuilder = MoveTemp(SourceBuilder);
	INFO("The moved-from builder is invalid");
	CHECK_FALSE(SourceBuilder.IsValid());

	const FMassEntityHandle CreatedEntity = TargetBuilder.Commit();
	INFO("The moved-into builder committed successfully");
	CHECK(EntityManager->IsEntityActive(CreatedEntity));
	INFO("The created entity's archetype matches the source builder's composition");
	CHECK(EntityManager->GetArchetypeForEntity(CreatedEntity) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MoveConstructReservedEntity", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FEntityBuilder SourceBuilder(*EntityManager.Get());
	SourceBuilder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Float>();
	const FMassEntityHandle ReservedEntity = SourceBuilder.GetOrReserveEntityHandle();

	FEntityBuilder TargetBuilder(MoveTemp(SourceBuilder));
	INFO("The moved-from builder is invalid");
	CHECK_FALSE(SourceBuilder.IsValid());
	INFO("The move-constructed builder holds a reserved entity");
	CHECK(TargetBuilder.HasReservedEntityHandle());
	INFO("The move-constructed builder holds the entity the source reserved");
	CHECK(TargetBuilder.GetOrReserveEntityHandle() == ReservedEntity);

	const FMassEntityHandle CreatedEntity = TargetBuilder.Commit();
	INFO("The move-constructed builder commits the entity the source reserved");
	CHECK(CreatedEntity == ReservedEntity);
	INFO("The committed entity is active");
	CHECK(EntityManager->IsEntityActive(CreatedEntity));
	INFO("The created entity's archetype matches the source builder's composition");
	CHECK(EntityManager->GetArchetypeForEntity(CreatedEntity) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MutateAfterCommitThenDestroy", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FMassEntityHandle CommittedEntity;
	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>();
		CommittedEntity = Builder.Commit();

		Builder.Add<FTestFragment_Int>();
		INFO("A builder added to after Commit does not hold the committed entity");
		REQUIRE_FALSE(Builder.HasReservedEntityHandle());
	}
	INFO("The committed entity outlives the builder");
	CHECK(EntityManager->IsEntityActive(CommittedEntity));
	INFO("The committed entity keeps its archetype");
	CHECK(EntityManager->GetArchetypeForEntity(CommittedEntity) == FloatsArchetype);

	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>();
		CommittedEntity = Builder.Commit();

		Builder.Reset(/*bReleaseEntityHandleIfReserved=*/false);
		INFO("A builder reset after Commit does not hold the committed entity");
		REQUIRE_FALSE(Builder.HasReservedEntityHandle());
	}
	INFO("The committed entity outlives the reset builder");
	CHECK(EntityManager->IsEntityActive(CommittedEntity));

	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>();
		CommittedEntity = Builder.Commit();

		// the relation is never committed, so its type and the other entity do not need to be valid
		Builder.AddRelation(FTypeHandle(), FMassEntityHandle());
		INFO("A builder given a relation after Commit does not hold the committed entity");
		REQUIRE_FALSE(Builder.GetOrReserveEntityHandle() == CommittedEntity);
	}
	INFO("The committed entity outlives the builder given a relation");
	CHECK(EntityManager->IsEntityActive(CommittedEntity));
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MutateAfterCommitThenCommit", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	const FMassEntityHandle SourceEntity = EntityManager->CreateEntity(IntsArchetype);

	auto CommitsNewEntity = [this](TFunctionRef<void(FEntityBuilder&)> Mutate)
	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>();
		const FMassEntityHandle FirstEntity = Builder.Commit();

		Mutate(Builder);
		INFO("The mutated builder does not hold the committed entity");
		REQUIRE_FALSE(Builder.GetOrReserveEntityHandle() == FirstEntity);

		const FMassEntityHandle SecondEntity = Builder.Commit();
		INFO("The second Commit creates a new entity");
		CHECK_FALSE(SecondEntity == FirstEntity);
		INFO("The second entity is active");
		CHECK(EntityManager->IsEntityActive(SecondEntity));
		INFO("The first entity is still active");
		CHECK(EntityManager->IsEntityActive(FirstEntity));
		INFO("The first entity keeps its archetype");
		CHECK(EntityManager->GetArchetypeForEntity(FirstEntity) == FloatsArchetype);
	};

	SECTION("Adding a tag after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestTag_A>(); });
	}
	SECTION("Adding a chunk fragment after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestChunkFragment_Int>(); });
	}
	SECTION("Adding a fragment after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestFragment_Int>(); });
	}
	SECTION("GetOrCreate after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.GetOrCreate<FTestFragment_Float>(); });
	}
	SECTION("Adding a fragment instance after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add(FInstancedStruct::Make<FTestFragment_Int>()); });
	}
	SECTION("Adding a fragment type after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add(FTestFragment_Int::StaticStruct()); });
	}
	SECTION("AppendDataFromEntity after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.AppendDataFromEntity(SourceEntity); });
	}
	SECTION("CopyDataFromEntity after Commit starts a new entity")
	{
		CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.CopyDataFromEntity(SourceEntity); });
	}
	SECTION("SetReservedEntityHandle after Commit commits the entity handed in")
	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Float>();
		const FMassEntityHandle FirstEntity = Builder.Commit();
		const FMassEntityHandle ReservedEntity = EntityManager->ReserveEntity();
		INFO("A committed builder accepts a reserved entity");
		REQUIRE(Builder.SetReservedEntityHandle(ReservedEntity));
		const FMassEntityHandle SecondEntity = Builder.Commit();
		INFO("The second Commit uses the entity handed in");
		CHECK(SecondEntity == ReservedEntity);
		INFO("The entity handed in is active");
		CHECK(EntityManager->IsEntityActive(ReservedEntity));
		INFO("The first entity is still active after the handed in one is committed");
		CHECK(EntityManager->IsEntityActive(FirstEntity));
	}
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MutateAfterDeferredCommit", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FEntityBuilder Builder(*EntityManager.Get());
	Builder.SetForceDeferredCommit(true)
		.Add<FTestFragment_Float>();
	const FMassEntityHandle FirstEntity = Builder.Commit();

	{
		FReArmedEnsureScope EnsureScope(EnsureMessageContains(TEXT("the entity this builder has already committed")));
		INFO("A builder refuses the entity whose deferred creation it has committed");
		CHECK_FALSE(Builder.SetReservedEntityHandle(FirstEntity));
		INFO("The refusal is reported once");
		CHECK(EnsureScope.GetCount() == 1);
	}

	Builder.Add<FTestFragment_Int>();
	const FMassEntityHandle SecondEntity = Builder.Commit();
	INFO("Adding after a deferred Commit starts a new entity");
	REQUIRE_FALSE(SecondEntity == FirstEntity);

	const FMassEntityHandle ReservedEntity = EntityManager->ReserveEntity();
	INFO("A builder with a deferred Commit accepts a reserved entity");
	REQUIRE(Builder.SetReservedEntityHandle(ReservedEntity));
	const FMassEntityHandle ThirdEntity = Builder.Commit();
	INFO("The third Commit uses the entity handed in");
	CHECK(ThirdEntity == ReservedEntity);

	EntityManager->FlushCommands();

	INFO("The first entity is built");
	CHECK(EntityManager->IsEntityBuilt(FirstEntity));
	INFO("The second entity is built");
	CHECK(EntityManager->IsEntityBuilt(SecondEntity));
	INFO("The third entity is built");
	CHECK(EntityManager->IsEntityBuilt(ThirdEntity));
	INFO("The first entity has the composition of the first Commit");
	CHECK(EntityManager->GetArchetypeForEntity(FirstEntity) == FloatsArchetype);
	INFO("The second entity has the composition of the second Commit");
	CHECK(EntityManager->GetArchetypeForEntity(SecondEntity) == FloatsIntsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MutateAfterDeferredCommitThenDestroy", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FMassEntityHandle CommittedEntity;
	{
		FEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(true)
			.Add<FTestFragment_Float>();
		CommittedEntity = Builder.Commit();

		Builder.Add<FTestFragment_Int>();
	}
	EntityManager->FlushCommands();

	INFO("The entity of a deferred Commit is built after its builder was changed and destroyed");
	REQUIRE(EntityManager->IsEntityBuilt(CommittedEntity));
	INFO("The entity has the composition of the Commit");
	CHECK(EntityManager->GetArchetypeForEntity(CommittedEntity) == FloatsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MutateAfterCommitSharedValues", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	const float FirstSharedValue = 1.f;
	const float SecondSharedValue = 2.f;
	const int32 FirstConstSharedValue = 3;
	const int32 SecondConstSharedValue = 4;

	FEntityBuilder Builder(*EntityManager.Get());
	Builder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Float>();
	FTestSharedFragment_Float& SharedFragment = Builder.Add_GetRef<FTestSharedFragment_Float>(FirstSharedValue);
	FTestConstSharedFragment_Int& ConstSharedFragment = Builder.Add_GetRef<FTestConstSharedFragment_Int>(FirstConstSharedValue);
	const FMassEntityHandle FirstEntity = Builder.Commit();

	SharedFragment.Value = SecondSharedValue;
	ConstSharedFragment.Value = SecondConstSharedValue;
	Builder.Add<FTestFragment_Int>();
	const FMassEntityHandle SecondEntity = Builder.Commit();

	const FTestSharedFragment_Float* FirstShared = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(FirstEntity);
	const FTestSharedFragment_Float* SecondShared = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(SecondEntity);
	REQUIRE(FirstShared != nullptr);
	REQUIRE(SecondShared != nullptr);
	INFO("The first entity keeps the shared value of its Commit");
	CHECK(FirstShared->Value == FirstSharedValue);
	INFO("The second entity gets the shared value written after the first Commit");
	CHECK(SecondShared->Value == SecondSharedValue);

	const FTestConstSharedFragment_Int* FirstConstShared = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(FirstEntity);
	const FTestConstSharedFragment_Int* SecondConstShared = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(SecondEntity);
	REQUIRE(FirstConstShared != nullptr);
	REQUIRE(SecondConstShared != nullptr);
	INFO("The first entity keeps the const shared value of its Commit");
	CHECK(FirstConstShared->Value == FirstConstSharedValue);
	INFO("The second entity gets the const shared value written after the first Commit");
	CHECK(SecondConstShared->Value == SecondConstSharedValue);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::MakeThenReset", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	const FMassArchetypeCompositionDescriptor& FloatsComposition = EntityManager->GetArchetypeComposition(FloatsArchetype);

	FEntityBuilder ViewBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), FloatsComposition);
	ViewBuilder.Reset();
	const FMassEntityHandle ViewEntity = ViewBuilder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Int>()
		.Commit();
	INFO("Reset discards the composition Make was given as views");
	CHECK(EntityManager->GetArchetypeForEntity(ViewEntity) == IntsArchetype);

	FEntityBuilder ArrayBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), FloatsComposition
		, TArray<FInstancedStruct>(), TArray<FConstSharedStruct>(), TArray<FSharedStruct>());
	ArrayBuilder.Reset();
	const FMassEntityHandle ArrayEntity = ArrayBuilder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Int>()
		.Commit();
	INFO("Reset discards the composition Make was given as arrays");
	CHECK(EntityManager->GetArchetypeForEntity(ArrayEntity) == IntsArchetype);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::TypeAddedWithoutValue", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FReArmedEnsureScope EnsureScope;

	FEntityBuilder Builder(*EntityManager.Get());
	Builder.SetForceDeferredCommit(false)
		.Add(FTestFragment_Int::StaticStruct());
	INFO("Find returns no value for a type added without one");
	CHECK(Builder.Find<FTestFragment_Int>() == nullptr);

	Builder.GetOrCreate<FTestFragment_Int>(7);
	const FTestFragment_Int* FoundFragment = Builder.Find<FTestFragment_Int>();
	INFO("GetOrCreate stores a value for a type added without one");
	REQUIRE(FoundFragment != nullptr);
	INFO("GetOrCreate stores the given value");
	CHECK(FoundFragment->Value == 7);

	Builder.Add(FTestFragment_Float::StaticStruct());
	Builder.Add_GetRef<FTestFragment_Float>().Value = 3.f;
	const FTestFragment_Float* FoundFloat = Builder.Find<FTestFragment_Float>();
	INFO("Add_GetRef stores a value for a type added without one");
	REQUIRE(FoundFloat != nullptr);
	INFO("Add_GetRef reports no ensure for a type added without a value");
	CHECK(EnsureScope.GetCount() == 0);

	const FMassEntityHandle CreatedEntity = Builder.Commit();
	INFO("The entity has the types added");
	REQUIRE(EntityManager->GetArchetypeForEntity(CreatedEntity) == FloatsIntsArchetype);
	INFO("The entity has the Int value");
	CHECK(EntityManager->GetFragmentDataChecked<FTestFragment_Int>(CreatedEntity).Value == 7);
	INFO("The entity has the Float value");
	CHECK(EntityManager->GetFragmentDataChecked<FTestFragment_Float>(CreatedEntity).Value == 3.f);

	FEntityBuilder MadeBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), EntityManager->GetArchetypeComposition(IntsArchetype));
	INFO("Find returns no value for a type Make was given without one");
	CHECK(MadeBuilder.Find<FTestFragment_Int>() == nullptr);
}

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::AddTagAndChunkFragmentInstances", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	const FInstancedStruct TagInstance = FInstancedStruct::Make<FTestTag_B>();
	const FInstancedStruct ChunkFragmentInstance = FInstancedStruct::Make<FTestChunkFragment_Float>();

	FEntityBuilder Builder(*EntityManager.Get());
	const FMassEntityHandle CreatedEntity = Builder.SetForceDeferredCommit(false)
		.Add<FTestFragment_Int>()
		.Add(FInstancedStruct::Make<FTestTag_A>())
		.Add(TagInstance)
		.Add(FInstancedStruct::Make<FTestChunkFragment_Int>())
		.Add(ChunkFragmentInstance)
		.Commit();

	const FMassArchetypeHandle Archetype = EntityManager->GetArchetypeForEntity(CreatedEntity);
	const FMassArchetypeCompositionDescriptor Composition = EntityManager->GetArchetypeComposition(Archetype);
	const FMassElementBitSet& Elements = Composition.GetElementsBitSet();
	INFO("A tag added as a temporary instance is part of the entity");
	CHECK(Elements.Contains<FTestTag_A>());
	INFO("A tag added as a named instance is part of the entity");
	CHECK(Elements.Contains<FTestTag_B>());
	INFO("A chunk fragment added as a temporary instance is part of the entity");
	CHECK(Elements.Contains<FTestChunkFragment_Int>());
	INFO("A chunk fragment added as a named instance is part of the entity");
	CHECK(Elements.Contains<FTestChunkFragment_Float>());
}

static_assert(std::is_constructible_v<FScopedEntityBuilder, FMassEntityManager&>, "A scoped builder is constructible from an entity manager");
static_assert(!std::is_constructible_v<FScopedEntityBuilder, FScopedEntityBuilder&>, "A scoped builder is not copyable from a non-const lvalue");
static_assert(!std::is_constructible_v<FScopedEntityBuilder, const FScopedEntityBuilder&>, "A scoped builder is not copyable from a const lvalue");
static_assert(!std::is_constructible_v<FScopedEntityBuilder, FScopedEntityBuilder&&>, "A scoped builder is not movable");

TEST_CASE_METHOD(FMassLLTEntityFixture, "Mass::EntityBuilder::ScopedBuilderExplicitCommit", "[Mass][EntityBuilder]")
{
	REQUIRE(EntityManager);

	FReArmedEnsureScope EnsureScope;

	FMassEntityHandle CreatedEntity;
	{
		FScopedEntityBuilder Builder(*EntityManager.Get());
		Builder.SetForceDeferredCommit(false)
			.Add<FTestFragment_Int>();
		CreatedEntity = Builder.Commit();
	}
	INFO("A scoped builder committed explicitly does not commit again at scope exit");
	CHECK(EnsureScope.GetCount() == 0);
	INFO("The explicitly committed entity is active");
	CHECK(EntityManager->IsEntityActive(CreatedEntity));
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
