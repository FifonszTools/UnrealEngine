// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "Mass/CommandBuffer.h"
#include "Mass/RelationManager.h"
#include "MassEntityTestTypes.h"

#define LOCTEXT_NAMESPACE "MassTest"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::Test::RelationDestroyCommand
{
	using namespace UE::Mass;

	struct FRelationDestroyCommandTestBase : FEntityTestBase
	{
		/**
		 * Registers a fresh relation type using a fabricated relation tag struct.
		 * Neither role declares an Element, so every role-destruction observer of the type watches the relation tag.
		 * @param TypeName Base for the fabricated struct's name, unique per call within a test run.
		 * @param SubjectPolicy Destruction policy for the Subject role.
		 * @param ObjectPolicy Destruction policy for the Object role.
		 * @return Handle of the registered relation type.
		 */
		FTypeHandle RegisterRelationType(const FName TypeName, const ERemovalPolicy SubjectPolicy, const ERemovalPolicy ObjectPolicy)
		{
			UScriptStruct* NewStruct = NewObject<UScriptStruct>(GetTransientPackageAsObject()
				, FName(*FString::Printf(TEXT("Relation_%s"), *TypeName.ToString())), RF_Public);
			NewStruct->SetSuperStruct(FMassRelation::StaticStruct());
			// Nothing links a fabricated struct for us: this computes size and alignment and marks the C++ struct
			// ops as resolved, which UScriptStruct's accessors assert on.
			NewStruct->StaticLink(/*bRelinkExistingProperties=*/true);

			FRelationTypeTraits RelationTraits(NewStruct);
			RelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].DestructionPolicy = SubjectPolicy;
			RelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].bExclusive = false;
			RelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].DestructionPolicy = ObjectPolicy;
			RelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].bExclusive = false;
			return EntityManager->GetTypeManager().RegisterType(MoveTemp(RelationTraits));
		}
	};

	struct FDestroyPolicyWithoutTargets : FRelationDestroyCommandTestBase
	{
		virtual bool InstantTest() override
		{
			struct FConfig
			{
				FName TypeName;
				ERemovalPolicy ObjectPolicy;
			};
			// mismatched policies install the per-role Subject Destroy and Object CleanUp observers, matching ones the both-role Destroy observer
			const FConfig TestedConfigs[] = {
				{ TEXT("DestroyCommandPerRole"), ERemovalPolicy::CleanUp }
				, { TEXT("DestroyCommandBothRoles"), ERemovalPolicy::Destroy }
			};

			for (const FConfig& Config : TestedConfigs)
			{
				const FTypeHandle RelationTypeHandle = RegisterRelationType(Config.TypeName, ERemovalPolicy::Destroy, Config.ObjectPolicy);
				AITEST_TRUE("Relation type has been registered", RelationTypeHandle.IsValid());

				// hand-tagging leaves the entity without a RoleMap entry, so every observer watching the tag finds nothing to destroy
				const FMassEntityHandle TaggedEntity = EntityManager->CreateEntity(IntsArchetype);
				EntityManager->AddElementToEntity(TaggedEntity, RelationTypeHandle.GetScriptStruct());
				AITEST_FALSE("Hand-tagged entity has no RoleMap entry"
					, EntityManager->GetRelationManager().GetRelationDataChecked(RelationTypeHandle).RoleMap.Contains(TaggedEntity));
				const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
				const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
				const FMassEntityHandle RelationEntity = EntityManager->GetRelationManager().CreateRelationInstance(RelationTypeHandle
					, SubjectEntity, ObjectEntity);
				EntityManager->FlushCommands();
				AITEST_TRUE("Relation instance has been created", RelationEntity.IsValid());
				AITEST_FALSE("No commands are pending before the destruction", EntityManager->Defer().HasPendingCommands());

				EntityManager->DestroyEntity(TaggedEntity);
				AITEST_FALSE("Destroying a tagged entity the role observers have no targets for pushes no command"
					, EntityManager->Defer().HasPendingCommands());
				EntityManager->FlushCommands();

				// control: the same probe sees the command when the policy has targets
				EntityManager->DestroyEntity(SubjectEntity);
				AITEST_TRUE("Destroying a subject with a relation instance pushes the cascade", EntityManager->Defer().HasPendingCommands());
				EntityManager->FlushCommands();
				AITEST_FALSE("Relation entity has been destroyed", EntityManager->IsEntityValid(RelationEntity));
				AITEST_FALSE("Object has been destroyed by the cascade", EntityManager->IsEntityValid(ObjectEntity));
			}

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FDestroyPolicyWithoutTargets, "System.Mass.Relations.DestroyCommand.DestroyPolicyWithoutTargets");

	struct FCleanUpPolicyWithoutTargets : FRelationDestroyCommandTestBase
	{
		virtual bool InstantTest() override
		{
			// Custom installs no Object-role observer, so the per-role Subject CleanUp observer is the only one watching the tag
			const FTypeHandle RelationTypeHandle = RegisterRelationType(TEXT("DestroyCommandCleanUp"), ERemovalPolicy::CleanUp
				, ERemovalPolicy::Custom);
			AITEST_TRUE("Relation type has been registered", RelationTypeHandle.IsValid());

			FRelationManager& RelationManager = EntityManager->GetRelationManager();
			const FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);

			const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
			const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
			const FMassEntityHandle RelationEntity = RelationManager.CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);
			EntityManager->FlushCommands();
			AITEST_TRUE("Relation instance has been created", RelationEntity.IsValid());
			AITEST_TRUE("Object has a RoleMap entry", RelationData.RoleMap.Contains(ObjectEntity));
			AITEST_FALSE("No commands are pending before the destruction", EntityManager->Defer().HasPendingCommands());

			// an object's entry fills only its Subject container, and the Subject-role observer drains the Object container
			EntityManager->DestroyEntity(ObjectEntity);
			AITEST_FALSE("Destroying a role entity whose drained container is empty pushes no command"
				, EntityManager->Defer().HasPendingCommands());
			EntityManager->FlushCommands();
			AITEST_TRUE("Relation entity outlives the object under the Custom object policy", EntityManager->IsEntityValid(RelationEntity));

			// control: the same probe sees the command when the policy has targets
			EntityManager->DestroyEntity(SubjectEntity);
			AITEST_TRUE("Destroying a subject with a relation instance pushes the clean-up", EntityManager->Defer().HasPendingCommands());
			EntityManager->FlushCommands();
			AITEST_FALSE("Relation entity has been destroyed", EntityManager->IsEntityValid(RelationEntity));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FCleanUpPolicyWithoutTargets, "System.Mass.Relations.DestroyCommand.CleanUpPolicyWithoutTargets");

	struct FBothRoleCleanUpWithoutTargets : FRelationDestroyCommandTestBase
	{
		virtual bool InstantTest() override
		{
			// matching CleanUp policies install the both-role CleanUp observer as the only one watching the tag
			const FTypeHandle RelationTypeHandle = RegisterRelationType(TEXT("DestroyCommandBothRolesCleanUp"), ERemovalPolicy::CleanUp
				, ERemovalPolicy::CleanUp);
			AITEST_TRUE("Relation type has been registered", RelationTypeHandle.IsValid());

			FRelationManager& RelationManager = EntityManager->GetRelationManager();
			const FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);

			const FMassEntityHandle TaggedEntity = EntityManager->CreateEntity(IntsArchetype);
			EntityManager->AddElementToEntity(TaggedEntity, RelationTypeHandle.GetScriptStruct());
			const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
			const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
			const FMassEntityHandle RelationEntity = RelationManager.CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);
			EntityManager->FlushCommands();
			AITEST_TRUE("Relation instance has been created", RelationEntity.IsValid());
			AITEST_FALSE("Hand-tagged entity has no RoleMap entry", RelationData.RoleMap.Contains(TaggedEntity));
			AITEST_FALSE("No commands are pending before the destruction", EntityManager->Defer().HasPendingCommands());

			EntityManager->DestroyEntity(TaggedEntity);
			AITEST_FALSE("Destroying a tagged entity the CleanUp observer has no targets for pushes no command"
				, EntityManager->Defer().HasPendingCommands());
			EntityManager->FlushCommands();

			// control: the same probe sees the command when the policy has targets
			EntityManager->DestroyEntity(SubjectEntity);
			AITEST_TRUE("Destroying a subject with a relation instance pushes the clean-up", EntityManager->Defer().HasPendingCommands());
			EntityManager->FlushCommands();
			AITEST_FALSE("Relation entity has been destroyed", EntityManager->IsEntityValid(RelationEntity));
			AITEST_TRUE("Object outlives the clean-up", EntityManager->IsEntityValid(ObjectEntity));

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBothRoleCleanUpWithoutTargets, "System.Mass.Relations.DestroyCommand.BothRoleCleanUpWithoutTargets");

} // namespace UE::Mass::Test::RelationDestroyCommand

UE_ENABLE_OPTIMIZATION_SHIP

#undef LOCTEXT_NAMESPACE
