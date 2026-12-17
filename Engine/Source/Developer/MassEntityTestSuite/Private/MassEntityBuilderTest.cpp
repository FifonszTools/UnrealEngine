// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassEntityTestTypes.h"
#include "Mass/EntityBuilder.h"
#include "Mass/EntityManager.h"
#include "Mass/ExecutionContext.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"


#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

/**
 * Tests to be added:
 * - test observers triggering as expected, i.e. respecting the construction context
 * - entity grouping
 */

namespace UE::Mass::Test::EntityBuilder
{
	struct FSimpleBuild : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
#if  WITH_MASSENTITY_DEBUG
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
			AITEST_EQUAL("Number of entities created with basic use", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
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
			AITEST_EQUAL("Number of entities created with ON_SCOPE_EXIT", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
			EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
			{
				FScopedEntityBuilder EntityBuilder(*EntityManager.Get());
				EntityBuilder.SetForceDeferredCommit(false)
					.Add_GetRef<FTestFragment_Int>(SomeCounter++);
			}
			EntitiesCreatedThisStep = 1;
#if WITH_MASSENTITY_DEBUG
			AITEST_EQUAL("Number of entities created with scoped builder", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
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
			AITEST_EQUAL("Number of entities created with with a scoped builder and its regular copy", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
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
			AITEST_EQUAL("Number of entities created with Commit and an abandoned copy of a builder", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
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
			AITEST_EQUAL("Number of entities created with committed copy and abandoned original builder", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) - EntitiesCreated, EntitiesCreatedThisStep);
			EntitiesCreated = EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype);
#endif // WITH_MASSENTITY_DEBUG
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSimpleBuild, "System.Mass.EntityBuilder.SimpleBuild");

	struct FAbort: FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			{
				FEntityBuilder Builder(EntityManager.ToSharedRef());
				Builder.Add<FTestFragment_Int>();
				FMassEntityHandle ReservedEntityHandle = Builder.GetOrReserveEntityHandle();
				{
					const bool bValid = EntityManager->IsEntityValid(ReservedEntityHandle);
					AITEST_TRUE("Before committing the entity handle is reserved", bValid);
					const bool bIsBuilt = EntityManager->IsEntityActive(ReservedEntityHandle);
					AITEST_FALSE("Before committing the entity is already created", bIsBuilt);
				}
				Builder.Reset();
				{
					const bool bValid = EntityManager->IsEntityValid(ReservedEntityHandle);
					AITEST_FALSE("After resetting the entity handle is still valid", bValid);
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
				AITEST_FALSE("After builder's destruction without committing the entity handle is still valid", bValid);
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FAbort, "System.Mass.EntityBuilder.Abort");

	struct FOneliner: FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			int32 TotalCountCreated = 0;
			{
				FMassEntityHandle CreatedEntity = EntityManager->MakeEntityBuilder()
					.SetForceDeferredCommit(false)
					.Add<FTestFragment_Int>().Commit();
				++TotalCountCreated;

				const bool bIsBuilt = EntityManager->IsEntityActive(CreatedEntity);
				AITEST_TRUE("The entity has been created", bIsBuilt);
#if WITH_MASSENTITY_DEBUG
				AITEST_TRUE("Only a single entity has been created", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == TotalCountCreated);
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
			AITEST_TRUE("The number of entities created matches expectations", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype) == TotalCountCreated);
#endif // WITH_MASSENTITY_DEBUG
			{
				// we're not committing so this builder won't create an entity.
				EntityManager->MakeEntityBuilder().Add<FTestFragment_Int>();

				// similarly here, even reserving the entity won't result in building that entity without manual `Commit` call.
				FMassEntityHandle ReservedEntity = EntityManager->MakeEntityBuilder().Add<FTestFragment_Int>().GetOrReserveEntityHandle();
			}
#if WITH_MASSENTITY_DEBUG
			AITEST_EQUAL("The number of entities created after not committing builders", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype), TotalCountCreated);
#endif // WITH_MASSENTITY_DEBUG

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FOneliner, "System.Mass.EntityBuilder.OneLiner");

	struct FCopyBuilder : FEntityTestBase
	{
		virtual bool InstantTest() override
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
			AITEST_NOT_NULL("The original entity has the expected fragment", FragmentA);
			AITEST_EQUAL("The value of the original entity's fragment matches expectations", FragmentA->Value, ValueA);

			FTestFragment_Int* FragmentB = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(BuilderB.GetOrReserveEntityHandle());
			AITEST_NOT_NULL("The copied entity has the expected fragment", FragmentB);
			AITEST_EQUAL("The value of the copied entity's fragment matches expectations", FragmentB->Value, ValueB);

			FTestFragment_Int* FragmentC = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(BuilderC.GetOrReserveEntityHandle());
			AITEST_NOT_NULL("The other copied entity has the expected fragment", FragmentC);
			AITEST_EQUAL("The value of the other copied entity's fragment matches expectations", FragmentC->Value, FragmentB->Value);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FCopyBuilder, "System.Mass.EntityBuilder.Copy");

	struct FOverride : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder BuilderA(*EntityManager.Get());
			BuilderA.Add<FTestFragment_Int>();

			FEntityBuilder BuilderB(*EntityManager.Get());
			BuilderB.Add<FTestFragment_Float>();

			FEntityBuilder BuilderC = BuilderB;
			
			FMassEntityHandle EntityA = BuilderA.GetOrReserveEntityHandle();
			FMassEntityHandle EntityB = BuilderB.GetOrReserveEntityHandle();
			FMassEntityHandle EntityC = BuilderC.GetOrReserveEntityHandle();

			AITEST_NOT_EQUAL("Entities reserved by different builders, A|B", EntityA, EntityB);
			AITEST_NOT_EQUAL("Entities reserved by different builders, A|C", EntityA, EntityC);
			AITEST_NOT_EQUAL("Entities reserved by different builders, B|C", EntityB, EntityC);

			// the following operation is expected to stomp the settings of the target builder, but not the entity
			BuilderB = BuilderA;
			FMassEntityHandle EntityB2 = BuilderB.GetOrReserveEntityHandle();
			AITEST_TRUE("The uncommitted (i.e. reserved) entity handle does not change with builder's config override", EntityB == EntityB2);

			// overriding a committed builder results in creation of a new handle.
			BuilderC.Commit();
			BuilderC = BuilderA;
			FMassEntityHandle EntityC2 = BuilderC.GetOrReserveEntityHandle();
			AITEST_TRUE("The committed entity handle differs from the new one", EntityC != EntityC2);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FOverride, "System.Mass.EntityBuilder.Override");

	struct FPassOver : FEntityTestBase
	{
		virtual bool InstantTest() override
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
				AITEST_TRUE("The original entity is invalid", EntityManager->IsEntityValid(EntityA) == false);
				AITEST_TRUE("The passed-over entity entity is valid", EntityManager->IsEntityValid(EntityB));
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
				AITEST_TRUE("The original entity is valid, since it was committed", EntityManager->IsEntityValid(EntityA));
				AITEST_TRUE("The original entity is active", EntityManager->IsEntityActive(EntityA));
				AITEST_TRUE("The passed-over entity entity is valid", EntityManager->IsEntityValid(EntityB));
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
				AITEST_TRUE("The original entity is valid", EntityManager->IsEntityValid(EntityA));
				AITEST_TRUE("The original entity is NOT active", EntityManager->IsEntityActive(EntityA) == false);
				AITEST_TRUE("The secondary entity entity is valid", EntityManager->IsEntityValid(EntityB));
				AITEST_TRUE("The secondary entity is active", EntityManager->IsEntityActive(EntityB));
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
				AITEST_TRUE("The original entity is valid", EntityManager->IsEntityValid(EntityA));
				AITEST_TRUE("The original entity is active", EntityManager->IsEntityActive(EntityA));
				AITEST_TRUE("The secondary entity entity is valid", EntityManager->IsEntityValid(EntityB));
				AITEST_TRUE("The secondary entity is active", EntityManager->IsEntityActive(EntityB));

				{
					MASS_SCOPED_ENSURE_TEST("Trying to commit an already committed", 1);
					BuilderA.Commit();
				}
				FMassEntityHandle EntityA2 = BuilderA.GetOrReserveEntityHandle();
				AITEST_TRUE("The entity handle is the same as the builder's that has been moved", EntityA2 == EntityB);
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FPassOver, "System.Mass.EntityBuilder.PassOver");

	struct FMoveAssignComposition : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder SourceBuilder(*EntityManager.Get());
			SourceBuilder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Float>();

			FEntityBuilder TargetBuilder(*EntityManager.Get());
			TargetBuilder.Add<FTestFragment_Int>();
			// forcing the target's archetype cache so the move has to refresh it, not just the composition
			(void)TargetBuilder.GetArchetypeHandle();

			TargetBuilder = MoveTemp(SourceBuilder);
			AITEST_FALSE("The moved-from builder is invalid", SourceBuilder.IsValid());

			const FMassEntityHandle CreatedEntity = TargetBuilder.Commit();
			AITEST_TRUE("The moved-into builder committed successfully", EntityManager->IsEntityActive(CreatedEntity));
			AITEST_EQUAL("The created entity's archetype matches the source builder's composition"
				, EntityManager->GetArchetypeForEntity(CreatedEntity), FloatsArchetype);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMoveAssignComposition, "System.Mass.EntityBuilder.MoveAssignComposition");

	struct FMoveConstructReservedEntity : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder SourceBuilder(*EntityManager.Get());
			SourceBuilder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Float>();
			const FMassEntityHandle ReservedEntity = SourceBuilder.GetOrReserveEntityHandle();

			FEntityBuilder TargetBuilder(MoveTemp(SourceBuilder));
			AITEST_FALSE("The moved-from builder is invalid", SourceBuilder.IsValid());
			AITEST_TRUE("The move-constructed builder holds a reserved entity", TargetBuilder.HasReservedEntityHandle());
			AITEST_EQUAL("The move-constructed builder holds the entity the source reserved", TargetBuilder.GetOrReserveEntityHandle(), ReservedEntity);

			const FMassEntityHandle CreatedEntity = TargetBuilder.Commit();
			AITEST_EQUAL("The move-constructed builder commits the entity the source reserved", CreatedEntity, ReservedEntity);
			AITEST_TRUE("The committed entity is active", EntityManager->IsEntityActive(CreatedEntity));
			AITEST_EQUAL("The created entity's archetype matches the source builder's composition"
				, EntityManager->GetArchetypeForEntity(CreatedEntity), FloatsArchetype);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMoveConstructReservedEntity, "System.Mass.EntityBuilder.MoveConstructReservedEntity");

	struct FMutateAfterCommitThenDestroy : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FMassEntityHandle CommittedEntity;
			{
				FEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(false)
					.Add<FTestFragment_Float>();
				CommittedEntity = Builder.Commit();

				Builder.Add<FTestFragment_Int>();
				AITEST_FALSE("A builder added to after Commit does not hold the committed entity", Builder.HasReservedEntityHandle());
			}
			AITEST_TRUE("The committed entity outlives the builder", EntityManager->IsEntityActive(CommittedEntity));
			AITEST_EQUAL("The committed entity keeps its archetype", EntityManager->GetArchetypeForEntity(CommittedEntity), FloatsArchetype);

			{
				FEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(false)
					.Add<FTestFragment_Float>();
				CommittedEntity = Builder.Commit();

				Builder.Reset(/*bReleaseEntityHandleIfReserved=*/false);
				AITEST_FALSE("A builder reset after Commit does not hold the committed entity", Builder.HasReservedEntityHandle());
			}
			AITEST_TRUE("The committed entity outlives the reset builder", EntityManager->IsEntityActive(CommittedEntity));

			{
				FEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(false)
					.Add<FTestFragment_Float>();
				CommittedEntity = Builder.Commit();

				// the relation is never committed, so its type and the other entity do not need to be valid
				Builder.AddRelation(FTypeHandle(), FMassEntityHandle());
				AITEST_NOT_EQUAL("A builder given a relation after Commit does not hold the committed entity"
					, Builder.GetOrReserveEntityHandle(), CommittedEntity);
			}
			AITEST_TRUE("The committed entity outlives the builder given a relation", EntityManager->IsEntityActive(CommittedEntity));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMutateAfterCommitThenDestroy, "System.Mass.EntityBuilder.MutateAfterCommitThenDestroy");

	struct FMutateAfterCommitThenCommit : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			const FMassEntityHandle SourceEntity = EntityManager->CreateEntity(IntsArchetype);

			auto CommitsNewEntity = [this](TFunctionRef<void(FEntityBuilder&)> Mutate) -> bool
			{
				FEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(false)
					.Add<FTestFragment_Float>();
				const FMassEntityHandle FirstEntity = Builder.Commit();

				Mutate(Builder);
				AITEST_NOT_EQUAL("The mutated builder does not hold the committed entity", Builder.GetOrReserveEntityHandle(), FirstEntity);

				const FMassEntityHandle SecondEntity = Builder.Commit();
				AITEST_NOT_EQUAL("The second Commit creates a new entity", SecondEntity, FirstEntity);
				AITEST_TRUE("The second entity is active", EntityManager->IsEntityActive(SecondEntity));
				AITEST_TRUE("The first entity is still active", EntityManager->IsEntityActive(FirstEntity));
				AITEST_EQUAL("The first entity keeps its archetype", EntityManager->GetArchetypeForEntity(FirstEntity), FloatsArchetype);
				return true;
			};

			AITEST_TRUE("Adding a tag after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestTag_A>(); }));
			AITEST_TRUE("Adding a chunk fragment after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestChunkFragment_Int>(); }));
			AITEST_TRUE("Adding a fragment after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add<FTestFragment_Int>(); }));
			AITEST_TRUE("GetOrCreate after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.GetOrCreate<FTestFragment_Float>(); }));
			AITEST_TRUE("Adding a fragment instance after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add(FInstancedStruct::Make<FTestFragment_Int>()); }));
			AITEST_TRUE("Adding a fragment type after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.Add(FTestFragment_Int::StaticStruct()); }));
			AITEST_TRUE("AppendDataFromEntity after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.AppendDataFromEntity(SourceEntity); }));
			AITEST_TRUE("CopyDataFromEntity after Commit starts a new entity"
				, CommitsNewEntity([&](FEntityBuilder& Builder) { Builder.CopyDataFromEntity(SourceEntity); }));

			FEntityBuilder Builder(*EntityManager.Get());
			Builder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Float>();
			const FMassEntityHandle FirstEntity = Builder.Commit();
			const FMassEntityHandle ReservedEntity = EntityManager->ReserveEntity();
			AITEST_TRUE("A committed builder accepts a reserved entity", Builder.SetReservedEntityHandle(ReservedEntity));
			const FMassEntityHandle SecondEntity = Builder.Commit();
			AITEST_EQUAL("The second Commit uses the entity handed in", SecondEntity, ReservedEntity);
			AITEST_TRUE("The entity handed in is active", EntityManager->IsEntityActive(ReservedEntity));
			AITEST_TRUE("The first entity is still active after the handed in one is committed", EntityManager->IsEntityActive(FirstEntity));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMutateAfterCommitThenCommit, "System.Mass.EntityBuilder.MutateAfterCommitThenCommit");

	struct FMutateAfterDeferredCommit : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder Builder(*EntityManager.Get());
			Builder.SetForceDeferredCommit(true)
				.Add<FTestFragment_Float>();
			const FMassEntityHandle FirstEntity = Builder.Commit();

			{
				MASS_SCOPED_ENSURE_TEST("the entity this builder has already committed", 1);
				AITEST_FALSE("A builder refuses the entity whose deferred creation it has committed", Builder.SetReservedEntityHandle(FirstEntity));
			}

			Builder.Add<FTestFragment_Int>();
			const FMassEntityHandle SecondEntity = Builder.Commit();
			AITEST_NOT_EQUAL("Adding after a deferred Commit starts a new entity", SecondEntity, FirstEntity);

			const FMassEntityHandle ReservedEntity = EntityManager->ReserveEntity();
			AITEST_TRUE("A builder with a deferred Commit accepts a reserved entity", Builder.SetReservedEntityHandle(ReservedEntity));
			const FMassEntityHandle ThirdEntity = Builder.Commit();
			AITEST_EQUAL("The third Commit uses the entity handed in", ThirdEntity, ReservedEntity);

			EntityManager->FlushCommands();

			AITEST_TRUE("The first entity is built", EntityManager->IsEntityBuilt(FirstEntity));
			AITEST_TRUE("The second entity is built", EntityManager->IsEntityBuilt(SecondEntity));
			AITEST_TRUE("The third entity is built", EntityManager->IsEntityBuilt(ThirdEntity));
			AITEST_EQUAL("The first entity has the composition of the first Commit"
				, EntityManager->GetArchetypeForEntity(FirstEntity), FloatsArchetype);
			AITEST_EQUAL("The second entity has the composition of the second Commit"
				, EntityManager->GetArchetypeForEntity(SecondEntity), FloatsIntsArchetype);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMutateAfterDeferredCommit, "System.Mass.EntityBuilder.MutateAfterDeferredCommit");

	struct FMutateAfterDeferredCommitThenDestroy : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FMassEntityHandle CommittedEntity;
			{
				FEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(true)
					.Add<FTestFragment_Float>();
				CommittedEntity = Builder.Commit();

				Builder.Add<FTestFragment_Int>();
			}
			EntityManager->FlushCommands();

			AITEST_TRUE("The entity of a deferred Commit is built after its builder was changed and destroyed"
				, EntityManager->IsEntityBuilt(CommittedEntity));
			AITEST_EQUAL("The entity has the composition of the Commit", EntityManager->GetArchetypeForEntity(CommittedEntity), FloatsArchetype);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMutateAfterDeferredCommitThenDestroy, "System.Mass.EntityBuilder.MutateAfterDeferredCommitThenDestroy");

	struct FMutateAfterCommitSharedValues : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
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
			AITEST_NOT_NULL("The first entity has the shared fragment", FirstShared);
			AITEST_NOT_NULL("The second entity has the shared fragment", SecondShared);
			AITEST_EQUAL("The first entity keeps the shared value of its Commit", FirstShared->Value, FirstSharedValue);
			AITEST_EQUAL("The second entity gets the shared value written after the first Commit", SecondShared->Value, SecondSharedValue);

			const FTestConstSharedFragment_Int* FirstConstShared
				= EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(FirstEntity);
			const FTestConstSharedFragment_Int* SecondConstShared
				= EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(SecondEntity);
			AITEST_NOT_NULL("The first entity has the const shared fragment", FirstConstShared);
			AITEST_NOT_NULL("The second entity has the const shared fragment", SecondConstShared);
			AITEST_EQUAL("The first entity keeps the const shared value of its Commit", FirstConstShared->Value, FirstConstSharedValue);
			AITEST_EQUAL("The second entity gets the const shared value written after the first Commit"
				, SecondConstShared->Value, SecondConstSharedValue);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMutateAfterCommitSharedValues, "System.Mass.EntityBuilder.MutateAfterCommitSharedValues");

	struct FMakeThenReset : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			const FMassArchetypeCompositionDescriptor& FloatsComposition = EntityManager->GetArchetypeComposition(FloatsArchetype);

			FEntityBuilder ViewBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), FloatsComposition);
			ViewBuilder.Reset();
			const FMassEntityHandle ViewEntity = ViewBuilder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Int>()
				.Commit();
			AITEST_EQUAL("Reset discards the composition Make was given as views", EntityManager->GetArchetypeForEntity(ViewEntity), IntsArchetype);

			FEntityBuilder ArrayBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), FloatsComposition
				, TArray<FInstancedStruct>(), TArray<FConstSharedStruct>(), TArray<FSharedStruct>());
			ArrayBuilder.Reset();
			const FMassEntityHandle ArrayEntity = ArrayBuilder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Int>()
				.Commit();
			AITEST_EQUAL("Reset discards the composition Make was given as arrays", EntityManager->GetArchetypeForEntity(ArrayEntity), IntsArchetype);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMakeThenReset, "System.Mass.EntityBuilder.MakeThenReset");

	struct FTypeAddedWithoutValue : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder Builder(*EntityManager.Get());
			Builder.SetForceDeferredCommit(false)
				.Add(FTestFragment_Int::StaticStruct());
			AITEST_NULL("Find returns no value for a type added without one", Builder.Find<FTestFragment_Int>());

			Builder.GetOrCreate<FTestFragment_Int>(7);
			const FTestFragment_Int* FoundFragment = Builder.Find<FTestFragment_Int>();
			AITEST_NOT_NULL("GetOrCreate stores a value for a type added without one", FoundFragment);
			AITEST_EQUAL("GetOrCreate stores the given value", FoundFragment->Value, 7);

			Builder.Add(FTestFragment_Float::StaticStruct());
			Builder.Add_GetRef<FTestFragment_Float>().Value = 3.f;
			const FTestFragment_Float* FoundFloat = Builder.Find<FTestFragment_Float>();
			AITEST_NOT_NULL("Add_GetRef stores a value for a type added without one", FoundFloat);

			const FMassEntityHandle CreatedEntity = Builder.Commit();
			AITEST_EQUAL("The entity has the types added", EntityManager->GetArchetypeForEntity(CreatedEntity), FloatsIntsArchetype);
			AITEST_EQUAL("The entity has the Int value", EntityManager->GetFragmentDataChecked<FTestFragment_Int>(CreatedEntity).Value, 7);
			AITEST_EQUAL("The entity has the Float value", EntityManager->GetFragmentDataChecked<FTestFragment_Float>(CreatedEntity).Value, 3.f);

			FEntityBuilder MadeBuilder = FEntityBuilder::Make(EntityManager.ToSharedRef(), EntityManager->GetArchetypeComposition(IntsArchetype));
			AITEST_NULL("Find returns no value for a type Make was given without one", MadeBuilder.Find<FTestFragment_Int>());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FTypeAddedWithoutValue, "System.Mass.EntityBuilder.TypeAddedWithoutValue");

	struct FAddTagAndChunkFragmentInstances : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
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
			AITEST_TRUE("A tag added as a temporary instance is part of the entity", Elements.Contains<FTestTag_A>());
			AITEST_TRUE("A tag added as a named instance is part of the entity", Elements.Contains<FTestTag_B>());
			AITEST_TRUE("A chunk fragment added as a temporary instance is part of the entity", Elements.Contains<FTestChunkFragment_Int>());
			AITEST_TRUE("A chunk fragment added as a named instance is part of the entity", Elements.Contains<FTestChunkFragment_Float>());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FAddTagAndChunkFragmentInstances, "System.Mass.EntityBuilder.AddTagAndChunkFragmentInstances");

	static_assert(std::is_constructible_v<FScopedEntityBuilder, FMassEntityManager&>, "A scoped builder is constructible from an entity manager");
	static_assert(!std::is_constructible_v<FScopedEntityBuilder, FScopedEntityBuilder&>
		, "A scoped builder is not copyable from a non-const lvalue");
	static_assert(!std::is_constructible_v<FScopedEntityBuilder, const FScopedEntityBuilder&>
		, "A scoped builder is not copyable from a const lvalue");
	static_assert(!std::is_constructible_v<FScopedEntityBuilder, FScopedEntityBuilder&&>, "A scoped builder is not movable");

	/** Counts the log lines a commit of an already committed builder emits while alive. */
	struct FCommittedBuilderCommitCounter : public FOutputDevice
	{
		FCommittedBuilderCommitCounter()
		{
			GLog->AddOutputDevice(this);
		}

		virtual ~FCommittedBuilderCommitCounter() override
		{
			GLog->RemoveOutputDevice(this);
		}

		virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (FCString::Strstr(Message, TEXT("Trying to commit an already committed")) != nullptr)
			{
				++Count;
			}
		}

		/** GLog buffers game-thread lines until a flush, so the count is only current after one. */
		int32 GetCount()
		{
			GLog->FlushThreadedLogs();
			return Count.load();
		}

	private:
		/** The device is serialized by GLog on the thread that flushes it. */
		std::atomic<int32> Count = 0;
	};

	struct FScopedBuilderExplicitCommit : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			// under this scope a commit of a committed builder is logged every time it happens
			UE::Mass::Test::FInProgressTestScope TestScope;
			FCommittedBuilderCommitCounter CommitCounter;

			FMassEntityHandle CreatedEntity;
			{
				FScopedEntityBuilder Builder(*EntityManager.Get());
				Builder.SetForceDeferredCommit(false)
					.Add<FTestFragment_Int>();
				CreatedEntity = Builder.Commit();
			}
			AITEST_EQUAL("A scoped builder committed explicitly does not commit again at scope exit", CommitCounter.GetCount(), 0);
			AITEST_TRUE("The explicitly committed entity is active", EntityManager->IsEntityActive(CreatedEntity));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FScopedBuilderExplicitCommit, "System.Mass.EntityBuilder.ScopedBuilderExplicitCommit");

	struct FBuilderReuse : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder Builder = EntityManager->MakeEntityBuilder();
			Builder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Int>();

			auto TestBuilder = [this, &Builder](const FMassArchetypeHandle& ExpectedArchetype)-> bool
			{
				TArray<const FMassEntityHandle> Entities = {
					Builder.CommitAndReprepare()
					, Builder.CommitAndReprepare()
				};

				const FMassArchetypeHandle LocalArchetype = Builder.GetArchetypeHandle();
				AITEST_NOT_EQUAL("Two entities created sequentially", Entities[0], Entities[1]);
				AITEST_EQUAL("Entities' archetype", EntityManager->GetArchetypeForEntity(Entities[0]), EntityManager->GetArchetypeForEntity(Entities[1]));
				AITEST_EQUAL("Builders archetype and entities' archetype", Builder.GetArchetypeHandle(), EntityManager->GetArchetypeForEntity(Entities[0]))
				AITEST_TRUE("Archetype matches expectations", EntityManager->GetArchetypeForEntity(Entities[0]) == ExpectedArchetype);
				return true;
			};

			if (TestBuilder(IntsArchetype))
			{
				Builder.Add<FTestFragment_Float>();
				return TestBuilder(FloatsIntsArchetype);
			}

			return false;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBuilderReuse, "System.Mass.EntityBuilder.Reuse");

	struct FDuringProcessing : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			constexpr int32 NumIterations = 5;
			// creating a single entity to enforce the execution function of the processor we're going to use to execute
			// exactly once
			EntityManager->CreateEntity(IntsArchetype);

			TArray<FMassEntityHandle> EntityHandles;

			constexpr int32 InitialValueToSet = 100;
			int32 ValueToSet = InitialValueToSet;
			UMassTestProcessorBase* Processor = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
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
				AITEST_EQUAL(FString::Printf(TEXT("Number of entities after iteration %d"), Iteration), EntityHandles.Num(), Iteration + 1);
			}

			for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
			{
				AITEST_FALSE(FString::Printf(TEXT("(NOT) Entity %d is `created`"), Iteration), EntityManager->IsEntityBuilt(EntityHandles[Iteration]));
			}

			EntityManager->FlushCommands();

			for (int32 Iteration = 0; Iteration < NumIterations; ++Iteration)
			{
				AITEST_TRUE(FString::Printf(TEXT("Entity %d is `created`"), Iteration), EntityManager->IsEntityBuilt(EntityHandles[Iteration]));
				AITEST_TRUE(FString::Printf(TEXT("Entity %d has the right archetype"), Iteration), EntityManager->GetArchetypeForEntity(EntityHandles[Iteration]) == IntsArchetype);
				if (Iteration + 1 < NumIterations)
				{
					AITEST_FALSE(FString::Printf(TEXT("(NOT) Entity handles are the same %d"), Iteration), EntityHandles[Iteration] == EntityHandles[Iteration + 1]);
				}
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FDuringProcessing, "System.Mass.EntityBuilder.DuringProcessing");

	struct FSyncBuildingAsyncSubmission : FEntityTestBase
	{
		virtual bool InstantTest() override
		{
			// creating a single entity to enforce the execution function of the processor we're going to use to execute
			// exactly once
			EntityManager->CreateEntity(IntsArchetype);

			FEntityBuilder SyncBuilder = EntityManager->MakeEntityBuilder();
			SyncBuilder.SetForceDeferredCommit(false)
				.Add<FTestFragment_Int>();

			const FMassEntityHandle ReservedHandle = SyncBuilder.GetOrReserveEntityHandle();

			int32 ProcessedEntitiesCount = 0;
			UMassTestProcessorBase* Processor = NewTestProcessor<UMassTestProcessorBase>(EntityManager);
			Processor->ForEachEntityChunkExecutionFunction = [&SyncBuilder, &ProcessedEntitiesCount](FMassExecutionContext& Context)
			{
				SyncBuilder.Commit();
				ProcessedEntitiesCount += Context.GetNumEntities();
			};
			Processor->EntityQuery.AddRequirement<FTestFragment_Int>(EMassFragmentAccess::ReadOnly);

			FMassProcessingContext ProcessingContext(EntityManager, /*DeltaSeconds=*/0.f, /*bFlushCommandBuffer=*/false);
			Executor::RunProcessorsView(MakeArrayView(reinterpret_cast<UMassProcessor**>(&Processor), 1), ProcessingContext);

			AITEST_EQUAL("Number of fully-formed entities expected", ProcessedEntitiesCount, 1);
			AITEST_EQUAL("The entity handle before and after async commit", ReservedHandle, SyncBuilder.GetOrReserveEntityHandle());
			AITEST_TRUE("The Builder is in `Committed` state", SyncBuilder.IsCommitted());
			// since the commands are not flushed yet, due to ProcessingContext's values, we expect the entity to not be created yet
			AITEST_FALSE("(NOT) the entity has been created", EntityManager->IsEntityBuilt(ReservedHandle));

			{
				MASS_SCOPED_ENSURE_TEST("Trying to commit an already committed", 1);
				AITEST_INFO("Second execution of the processor shouldn't change a thing.");
				Executor::RunProcessorsView(MakeArrayView(reinterpret_cast<UMassProcessor**>(&Processor), 1), ProcessingContext);
			}

			AITEST_EQUAL("Run 2: The entity handle before and after async commit", ReservedHandle, SyncBuilder.GetOrReserveEntityHandle());
			AITEST_TRUE("Run 2: The Builder is in `Committed` state", SyncBuilder.IsCommitted());
			// since the commands are not flushed yet, due to ProcessingContext's values, we expect the entity to not be created yet
			AITEST_FALSE("(NOT) Run 2: the entity has been created", EntityManager->IsEntityBuilt(ReservedHandle));

			EntityManager->FlushCommands();
#if WITH_MASSENTITY_DEBUG
			AITEST_EQUAL("Number of entities in the target archetype, after flushing", EntityManager->DebugGetArchetypeEntitiesCount(IntsArchetype), 2);
#endif // WITH_MASSENTITY_DEBUG
			AITEST_TRUE("the entity has been created", EntityManager->IsEntityBuilt(ReservedHandle));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FSyncBuildingAsyncSubmission, "System.Mass.EntityBuilder.SyncBuildingAsyncSubmission");

	struct FAllElementsUsed : FEntityTestBase
	{
		FMassEntityHandle OriginalEntity;
		const int32 TestIntValue = 17;
		const float TestFloatValue = 3.1415f;
		const float TestSharedFloatValue = 2.71828f;
		const int32 TestSharedIntValue = 1009;

		virtual bool SetUp() override
		{
			if (FEntityTestBase::SetUp())
			{
				// quick builder just to create an entity with known properties
				FEntityBuilder Builder(EntityManager.ToSharedRef());
				Builder.SetForceDeferredCommit(false);
				Builder.Add<FTestFragment_Int>(TestIntValue);
				Builder.Add<FTestFragment_Float>(TestFloatValue);
				Builder.Add<FTestTag_B>();
				Builder.Add<FTestSharedFragment_Float>(TestSharedFloatValue);
				Builder.Add<FTestConstSharedFragment_Int>(TestSharedIntValue);

				OriginalEntity = Builder.Commit();

				return true;
			}
			return false;
		}

		virtual bool InstantTest() override
		{
			FMassArchetypeCompositionDescriptor PredictedComposition;
			PredictedComposition.Add<FTestFragment_Int>();
			PredictedComposition.Add<FTestFragment_Float>();
			PredictedComposition.Add<FTestTag_B>();
			PredictedComposition.Add<FTestSharedFragment_Float>();
			PredictedComposition.Add<FTestConstSharedFragment_Int>();

			// testing composition
			const FMassArchetypeHandle ArchetypeHandle = EntityManager->GetArchetypeForEntity(OriginalEntity);
			const FMassArchetypeCompositionDescriptor& ArchetypeComposition = EntityManager->GetArchetypeComposition(ArchetypeHandle);
			AITEST_TRUE("Resulting archetype composition matches prediction", ArchetypeComposition.IsEquivalent(PredictedComposition));

			return TestEntity(OriginalEntity);
		}

		bool TestEntity(const FMassEntityHandle TestedEntity) const
		{
			{
				FTestFragment_Int* IntFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Int>(TestedEntity);
				AITEST_NOT_NULL("Created entity has the int fragment", IntFragmentInstance);
				AITEST_EQUAL("Resulting Int fragment value", IntFragmentInstance->Value, TestIntValue);
			}
			{
				FTestFragment_Float* FloatFragmentInstance = EntityManager->GetFragmentDataPtr<FTestFragment_Float>(TestedEntity);
				AITEST_NOT_NULL("Created entity has the int fragment", FloatFragmentInstance);
				AITEST_EQUAL("Resulting Int fragment value", FloatFragmentInstance->Value, TestFloatValue);
			}
			{
				FTestSharedFragment_Float* SharedFragmentInstance = EntityManager->GetSharedFragmentDataPtr<FTestSharedFragment_Float>(TestedEntity);
				AITEST_NOT_NULL("Created entity has the int fragment", SharedFragmentInstance);
				AITEST_EQUAL("Resulting Int fragment value", SharedFragmentInstance->Value, TestSharedFloatValue);
			}
			{
				FTestConstSharedFragment_Int* ConstSharedFragmentInstance = EntityManager->GetConstSharedFragmentDataPtr<FTestConstSharedFragment_Int>(TestedEntity);
				AITEST_NOT_NULL("Created entity has the int fragment", ConstSharedFragmentInstance);
				AITEST_EQUAL("Resulting Int fragment value", ConstSharedFragmentInstance->Value, TestSharedIntValue);
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FAllElementsUsed, "System.Mass.EntityBuilder.AllElements");

	struct FCopyEntity : FAllElementsUsed
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder Builder(EntityManager.ToSharedRef());
			Builder.SetForceDeferredCommit(false);
			Builder.CopyDataFromEntity(OriginalEntity);

			const FMassEntityHandle NewEntityHandle = Builder.Commit();

			AITEST_TRUE("Source and target entities are in the same archetype"
				, EntityManager->GetArchetypeForEntity(OriginalEntity) == EntityManager->GetArchetypeForEntity(NewEntityHandle));

			return TestEntity(NewEntityHandle);
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FCopyEntity, "System.Mass.EntityBuilder.CopyEntity");

	struct FAppendFromEntity : FAllElementsUsed
	{
		virtual bool InstantTest() override
		{
			FEntityBuilder Builder(EntityManager.ToSharedRef());
			// adding something the appending won't add, just to remove it later and test the result
			Builder.Add<FTestTag_A>();
			Builder.AppendDataFromEntity(OriginalEntity);

			const FMassEntityHandle NewEntityHandle = Builder.SetForceDeferredCommit(false).Commit();

			EntityManager->RemoveTagFromEntity(NewEntityHandle, FTestTag_A::StaticStruct());

			AITEST_TRUE("Source and target entities are in the same archetype"
				, EntityManager->GetArchetypeForEntity(OriginalEntity) == EntityManager->GetArchetypeForEntity(NewEntityHandle));

			return TestEntity(NewEntityHandle);
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FAppendFromEntity, "System.Mass.EntityBuilder.Append");

	struct FUsingInstancedStructs : FAllElementsUsed
	{
		virtual bool SetUp() override
		{
			// deliberately skipping FAllElementsUsed, we're doing a different setup here
			if (FEntityTestBase::SetUp())
			{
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

				OriginalEntity = Builder.Commit();

				return true;
			}
			return false;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FUsingInstancedStructs, "System.Mass.EntityBuilder.WithInstancedStructs");
} // UE::Mass::Test::EntityBuilder

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
