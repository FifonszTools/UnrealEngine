// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTTypes.h"
#include "Mass/CommandBuffer.h"
#include "Mass/RelationManager.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

using namespace UE::Mass;
using namespace UE::Mass::Relations;

struct FMassLLTRelationDestroyCommandFixture : FMassLLTEntityFixture
{
	/**
	 * Registers a fresh relation type using a fabricated relation tag struct.
	 * Neither role declares an Element, so every role-destruction observer of the type watches the relation tag.
	 * @param TypeName Base for the fabricated struct's name, unique per call within the process.
	 * @param SubjectPolicy Destruction policy for the Subject role.
	 * @param ObjectPolicy Destruction policy for the Object role.
	 * @return Handle of the registered relation type.
	 */
	FTypeHandle RegisterRelationType(const FName TypeName, const ERemovalPolicy SubjectPolicy, const ERemovalPolicy ObjectPolicy)
	{
		UScriptStruct* NewStruct = NewObject<UScriptStruct>(GetTransientPackageAsObject(),
			FName(*FString::Printf(TEXT("DestroyCommandRelation_%s"), *TypeName.ToString())), RF_Public);
		NewStruct->SetSuperStruct(FMassRelation::StaticStruct());
		// Nothing links a fabricated struct for us: this computes size and alignment and marks the C++ struct ops
		// as resolved, which UScriptStruct's accessors assert on.
		NewStruct->StaticLink(/*bRelinkExistingProperties=*/true);
		// Registering a type with the process-wide element tracker hands out an index that stays reachable from every
		// archetype composition that ever held it, so the type has to outlive any garbage collection in the process.
		NewStruct->AddToRoot();

		FRelationTypeTraits Traits(NewStruct);
		Traits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].DestructionPolicy = SubjectPolicy;
		Traits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].bExclusive = false;
		Traits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].DestructionPolicy = ObjectPolicy;
		Traits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].bExclusive = false;
		return EntityManager->GetTypeManager().RegisterType(MoveTemp(Traits));
	}
};

TEST_CASE_METHOD(FMassLLTRelationDestroyCommandFixture, "Mass::Relation::DestroyCommand::DestroyPolicyWithoutTargets", "[Mass][Relation]")
{
	// mismatched policies install the per-role Subject Destroy and Object CleanUp observers, matching ones the both-role Destroy observer
	const TPair<const TCHAR*, ERemovalPolicy> TestedConfigs[] = {
		{ TEXT("DestroyPerRole"), ERemovalPolicy::CleanUp }
		, { TEXT("DestroyBothRoles"), ERemovalPolicy::Destroy }
	};

	for (const TPair<const TCHAR*, ERemovalPolicy>& Config : TestedConfigs)
	{
		const FTypeHandle RelationTypeHandle = RegisterRelationType(Config.Key, ERemovalPolicy::Destroy, Config.Value);
		// the handle is dereferenced through GetScriptStruct and GetRelationDataChecked below
		REQUIRE(RelationTypeHandle.IsValid());

		// hand-tagging leaves the entity without a RoleMap entry, so every observer watching the tag finds nothing to destroy
		const FMassEntityHandle TaggedEntity = EntityManager->CreateEntity(IntsArchetype);
		EntityManager->AddElementToEntity(TaggedEntity, RelationTypeHandle.GetScriptStruct());
		CHECK_FALSE(EntityManager->GetRelationManager().GetRelationDataChecked(RelationTypeHandle).RoleMap.Contains(TaggedEntity));
		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
		const FMassEntityHandle RelationEntity = EntityManager->GetRelationManager().CreateRelationInstance(RelationTypeHandle
			, SubjectEntity, ObjectEntity);
		EntityManager->FlushCommands();
		CHECK(RelationEntity.IsValid());
		CHECK_FALSE(EntityManager->Defer().HasPendingCommands());

		EntityManager->DestroyEntity(TaggedEntity);
		CHECK_FALSE(EntityManager->Defer().HasPendingCommands());
		EntityManager->FlushCommands();

		// control: the same probe sees the command when the policy has targets
		EntityManager->DestroyEntity(SubjectEntity);
		CHECK(EntityManager->Defer().HasPendingCommands());
		EntityManager->FlushCommands();
		CHECK_FALSE(EntityManager->IsEntityValid(RelationEntity));
		CHECK_FALSE(EntityManager->IsEntityValid(ObjectEntity));
	}
}

TEST_CASE_METHOD(FMassLLTRelationDestroyCommandFixture, "Mass::Relation::DestroyCommand::CleanUpPolicyWithoutTargets", "[Mass][Relation]")
{
	// Custom installs no Object-role observer, so the per-role Subject CleanUp observer is the only one watching the tag
	const FTypeHandle RelationTypeHandle = RegisterRelationType(TEXT("CleanUpPerRole"), ERemovalPolicy::CleanUp, ERemovalPolicy::Custom);
	// the handle is dereferenced through GetRelationDataChecked below
	REQUIRE(RelationTypeHandle.IsValid());

	FRelationManager& RelationManager = EntityManager->GetRelationManager();
	const FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);

	const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
	const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
	const FMassEntityHandle RelationEntity = RelationManager.CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);
	EntityManager->FlushCommands();
	CHECK(RelationEntity.IsValid());
	CHECK(RelationData.RoleMap.Contains(ObjectEntity));
	CHECK_FALSE(EntityManager->Defer().HasPendingCommands());

	// an object's entry fills only its Subject container, and the Subject-role observer drains the Object container
	EntityManager->DestroyEntity(ObjectEntity);
	CHECK_FALSE(EntityManager->Defer().HasPendingCommands());
	EntityManager->FlushCommands();
	CHECK(EntityManager->IsEntityValid(RelationEntity));

	// control: the same probe sees the command when the policy has targets
	EntityManager->DestroyEntity(SubjectEntity);
	CHECK(EntityManager->Defer().HasPendingCommands());
	EntityManager->FlushCommands();
	CHECK_FALSE(EntityManager->IsEntityValid(RelationEntity));
}

TEST_CASE_METHOD(FMassLLTRelationDestroyCommandFixture, "Mass::Relation::DestroyCommand::BothRoleCleanUpWithoutTargets", "[Mass][Relation]")
{
	// matching CleanUp policies install the both-role CleanUp observer as the only one watching the tag
	const FTypeHandle RelationTypeHandle = RegisterRelationType(TEXT("BothRolesCleanUp"), ERemovalPolicy::CleanUp, ERemovalPolicy::CleanUp);
	// the handle is dereferenced through GetRelationDataChecked and GetScriptStruct below
	REQUIRE(RelationTypeHandle.IsValid());

	FRelationManager& RelationManager = EntityManager->GetRelationManager();
	const FRelationData& RelationData = RelationManager.GetRelationDataChecked(RelationTypeHandle);

	const FMassEntityHandle TaggedEntity = EntityManager->CreateEntity(IntsArchetype);
	EntityManager->AddElementToEntity(TaggedEntity, RelationTypeHandle.GetScriptStruct());
	const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(IntsArchetype);
	const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(IntsArchetype);
	const FMassEntityHandle RelationEntity = RelationManager.CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);
	EntityManager->FlushCommands();
	CHECK(RelationEntity.IsValid());
	CHECK_FALSE(RelationData.RoleMap.Contains(TaggedEntity));
	CHECK_FALSE(EntityManager->Defer().HasPendingCommands());

	EntityManager->DestroyEntity(TaggedEntity);
	CHECK_FALSE(EntityManager->Defer().HasPendingCommands());
	EntityManager->FlushCommands();

	// control: the same probe sees the command when the policy has targets
	EntityManager->DestroyEntity(SubjectEntity);
	CHECK(EntityManager->Defer().HasPendingCommands());
	EntityManager->FlushCommands();
	CHECK_FALSE(EntityManager->IsEntityValid(RelationEntity));
	CHECK(EntityManager->IsEntityValid(ObjectEntity));
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
