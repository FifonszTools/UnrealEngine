// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassEntityLLTFixture.h"
#include "MassEntityLLTProcessors.h"
#include "MassEntityLLTTypes.h"
#include "Mass/EntityBuilder.h"
#include "Mass/RelationManager.h"

#include "TestHarness.h"
#include "TestMacros/Assertions.h"


UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

using namespace UE::Mass;
using namespace UE::Mass::Relations;

//-----------------------------------------------------------------------------
// Relation test base - mirrors the original FRelationTestBase
//-----------------------------------------------------------------------------
struct FMassLLTRelationFixture : FMassLLTEntityFixture
{
	virtual ~FMassLLTRelationFixture() = default;

	UScriptStruct* MyRelationType = nullptr;
	const FRelationTypeTraits* RelationTraits = nullptr;
	FTypeHandle RelationTypeHandle;
	FRelationManager* RelationshipManagerPtr = nullptr;

	static TNotNull<UScriptStruct*> MakeRelationType(FName TypeName)
	{
		UScriptStruct* NewStruct = NewObject<UScriptStruct>(GetTransientPackageAsObject(), FName(*FString::Printf(TEXT("Relation_%s"), *TypeName.ToString())), RF_Public);
		NewStruct->SetSuperStruct(FMassRelation::StaticStruct());
		// Nothing links a fabricated struct for us: this computes size and alignment and marks the C++ struct ops
		// as resolved, which UScriptStruct's accessors assert on.
		NewStruct->StaticLink(/*bRelinkExistingProperties=*/true);
		// Registering a type with the process-wide element tracker hands out an index that stays reachable from every
		// archetype composition that ever held it, so the type has to outlive any garbage collection in the process.
		NewStruct->AddToRoot();
		return NewStruct;
	}

	template<UE::Mass::CElement TBase>
	static TNotNull<UScriptStruct*> MakeElementType(FName TypeName)
	{
		UScriptStruct* NewStruct = NewObject<UScriptStruct>(GetTransientPackageAsObject(), FName(*FString::Printf(TEXT("%s"), *TypeName.ToString())), RF_Public);
		NewStruct->SetSuperStruct(TBase::StaticStruct());
		NewStruct->StaticLink(/*bRelinkExistingProperties=*/true);
		// See MakeRelationType: element types registered with the process-wide tracker must survive collection.
		NewStruct->AddToRoot();
		return NewStruct;
	}

	static FRelationTypeTraits CreateRelationTypeDescription(const FName FragmentName)
	{
		UScriptStruct* FragmentType = MakeRelationType(FragmentName);
		return CreateRelationTypeDescription(FragmentType);
	}

	static FRelationTypeTraits CreateRelationTypeDescription(TNotNull<UScriptStruct*> RelationType)
	{
		FRelationTypeTraits LocalRelationTraits(RelationType);
		LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].DestructionPolicy = ERemovalPolicy::Destroy;
		LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].bExclusive = true;
		LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::CleanUp;
		LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].bExclusive = false;
		LocalRelationTraits.bHierarchical = true;
		return LocalRelationTraits;
	}

	FMassLLTRelationFixture()
	{
		MyRelationType = MakeRelationType("MyChildOfRelation");
		FRelationTypeTraits TempRelationTraits = CreateRelationTypeDescription("MyChildOfRelation");
		TweakRelation(TempRelationTraits);
		RelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(TempRelationTraits));
		RelationTraits = &EntityManager->GetTypeManager().GetRelationTypeChecked(RelationTypeHandle);
		RelationshipManagerPtr = &EntityManager->GetRelationManager();
	}

	virtual void TweakRelation(FRelationTypeTraits& TempRelationTraits)
	{
	}

	FMassEntityHandle GetRelationSubject(const FMassEntityHandle ObjectEntity) const
	{
		REQUIRE(RelationshipManagerPtr);
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, ObjectEntity);
		return Subjects.Num() ? Subjects[0] : FMassEntityHandle();
	}

	FMassEntityHandle GetRelationObject(const FMassEntityHandle SubjectEntity) const
	{
		REQUIRE(RelationshipManagerPtr);
		TArray<FMassEntityHandle> Objects = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, SubjectEntity);
		return Objects.Num() ? Objects[0] : FMassEntityHandle();
	}
};

//-----------------------------------------------------------------------------
// Symmetric cleanup fixture - overrides TweakRelation
//-----------------------------------------------------------------------------
struct FMassLLTSymmetricCleanupFixture : FMassLLTRelationFixture
{
	virtual void TweakRelation(FRelationTypeTraits& TempRelationTraits) override
	{
		TempRelationTraits.RoleTraits[0].DestructionPolicy = ERemovalPolicy::CleanUp;
		TempRelationTraits.RoleTraits[1].DestructionPolicy = ERemovalPolicy::CleanUp;
	}
};

//-----------------------------------------------------------------------------
// Complex hierarchy fixture
//-----------------------------------------------------------------------------
struct FMassLLTComplexHierarchyFixture : FMassLLTRelationFixture
{
	int32 NoRelation = INDEX_NONE;
	int32 SingleChildParent = INDEX_NONE;
	int32 SingleChildChild = INDEX_NONE;
	static constexpr int32 NumEntities = 9;
	bool Result[NumEntities][NumEntities] = {
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
		{ false, false, false, false, false, false, false, false, false },
	};

	FMassArchetypeHandle OriginalArchetype;
	TArray<FMassEntityHandle> Entities;

	FMassLLTComplexHierarchyFixture()
	{
		OriginalArchetype = IntsArchetype;
		EntityManager->BatchCreateEntities(OriginalArchetype, NumEntities, Entities);

		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[3], Entities[0]);
		Result[3][0] = true;
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[5], Entities[3]);
		Result[5][3] = true;
		Result[5][0] = true; // grandparent
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[7], Entities[3]);
		Result[7][3] = true;
		Result[7][0] = true; // grandparent
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[6], Entities[5]);
		Result[6][5] = true;
		Result[6][3] = true; // grandparent
		Result[6][0] = true; // grand-grandparent

		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[8], Entities[0]);
		Result[8][0] = true;

		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[4], Entities[1]);
		Result[4][1] = true;

		NoRelation = 2;
		SingleChildParent = 1;
		SingleChildChild = 4;

		// we now have the following hierarchy, indexing Entities array
		// 0				1				2 - Not in hierarchy
		// +---	3			+- 4
		// |	+ 	5
		// |	|	+	 6
		// |	|
		// |	+ 	7
		// |
		// +---	8
		//
	}
};

//-----------------------------------------------------------------------------
// Tests
//-----------------------------------------------------------------------------

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::CreateSingle", "[Mass][Relation]")
{
	FMassArchetypeHandle OriginalArchetype = IntsArchetype;
	TArray<FMassEntityHandle> CreatedEntities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 2, CreatedEntities);

	const FMassEntityHandle ChildEntity = CreatedEntities[0];
	const FMassEntityHandle ParentEntity = CreatedEntities[1];

	FMassEntityHandle CreatedRelationEntity = RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildEntity, ParentEntity);
	EntityManager->FlushCommands();

	INFO("Valid relation entity has been created");
	CHECK(CreatedRelationEntity.IsValid());

	TArray<FMassEntityHandle> TestedEntities = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, ChildEntity);
	INFO("No subjects point to the ChildEntity as the relation's object");
	CHECK(TestedEntities.IsEmpty());
	TestedEntities = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, ParentEntity);
	INFO("ParentEntity is an object of a relation of the given type");
	CHECK(TestedEntities.Num() > 0);
	INFO("ParentEntity is an object of exactly one relation of the given type");
	REQUIRE(TestedEntities.Num() == 1);
	INFO("The ChildEntity is the subject of the give relation, where ParentEntity is the object");
	CHECK(TestedEntities[0] == ChildEntity);

	TestedEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, ChildEntity);
	INFO("The ChildEntity is has exactly one object for the given relation type");
	REQUIRE(TestedEntities.Num() == 1);
	INFO("The object for the given relation for the ChildEntity is the ParentEntity");
	CHECK(TestedEntities[0] == ParentEntity);
	TestedEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, ParentEntity);
	INFO("The ParentEntity has no objects for the given relation type");
	CHECK(TestedEntities.IsEmpty());

	RelationshipManagerPtr->DestroyRelationInstance(RelationTypeHandle, ChildEntity, ParentEntity);
	EntityManager->FlushCommands();
	TestedEntities = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, ChildEntity);
	INFO("No relation subjects for ChildEntity still");
	CHECK(TestedEntities.IsEmpty());
	TestedEntities = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, ParentEntity);
	INFO("No relation subjects for ParentEntity anymore");
	CHECK(TestedEntities.IsEmpty());

	TestedEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, ChildEntity);
	INFO("No relation objects for ChildEntity anymore");
	CHECK(TestedEntities.IsEmpty());
	TestedEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, ParentEntity);
	INFO("No relation objects for ParentEntity still");
	CHECK(TestedEntities.IsEmpty());
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::Unit", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 2, Entities);

	constexpr int32 ParentIndex = 1;
	constexpr int32 ChildIndex = 0;
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[ChildIndex], Entities[ParentIndex]);

	const FMassArchetypeHandle ArchetypeParent = EntityManager->GetArchetypeForEntity(Entities[ParentIndex]);
	const FMassArchetypeHandle ArchetypeChild = EntityManager->GetArchetypeForEntity(Entities[ChildIndex]);

	INFO("Child and Parent archetypes");
	CHECK(ArchetypeParent != ArchetypeChild);
	INFO("Child and the original archetype");
	CHECK(ArchetypeChild != OriginalArchetype);
	INFO("Parent and the original archetype");
	CHECK(ArchetypeParent != OriginalArchetype);

	FArchetypeGroupHandle GroupHandle = EntityManager->GetGroupForEntity(Entities[ChildIndex], RelationTraits->RegisteredGroupType);
	INFO("Leaf entity's is at expected group level");
	CHECK(static_cast<int32>(GroupHandle.GetGroupID()) == 1);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::Chain", "[Mass][Relation]")
{
	constexpr int32 NumEntities = 3;
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, NumEntities, Entities);

	constexpr int32 LeafIndex = 1;
	constexpr int32 MiddleIndex = 0;
	constexpr int32 RootIndex = 2;
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[LeafIndex], Entities[MiddleIndex]);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[MiddleIndex], Entities[RootIndex]);

	FMassArchetypeHandle Archetypes[NumEntities] = {
		EntityManager->GetArchetypeForEntity(Entities[0])
		, EntityManager->GetArchetypeForEntity(Entities[1])
		, EntityManager->GetArchetypeForEntity(Entities[2])
	};

	for (int32 Index = 0; Index < NumEntities; ++Index)
	{
		INFO("Each pair of archetypes");
		CHECK(Archetypes[Index] != Archetypes[(Index + 1) % NumEntities]);
	}
	{
		constexpr int32 EntityIndex = LeafIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);

		INFO("Leaf entity's Object vs Middle");
		CHECK(Object == Entities[MiddleIndex]);
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Leaf entity's has no children");
		CHECK(Subjects.IsEmpty());

		FArchetypeGroupHandle GroupHandle = EntityManager->GetGroupForEntity(Entities[EntityIndex], RelationTraits->RegisteredGroupType);
		INFO("Leaf entity's is at expected group level");
		CHECK(static_cast<int32>(GroupHandle.GetGroupID()) == 2);
	}
	{
		constexpr int32 EntityIndex = MiddleIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);
		INFO("Middle entity's Object vs Root");
		CHECK(Object == Entities[RootIndex]);
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Middle entity's has a single child");
		CHECK(Subjects.Num() == 1);
		INFO("Middle entity's sole child is the leaf entity");
		CHECK(Subjects.Last() == Entities[LeafIndex]);

		FArchetypeGroupHandle GroupHandle = EntityManager->GetGroupForEntity(Entities[EntityIndex], RelationTraits->RegisteredGroupType);
		INFO("Leaf entity's is at expected group level");
		CHECK(static_cast<int32>(GroupHandle.GetGroupID()) == 1);
	}
	{
		constexpr int32 EntityIndex = RootIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);
		INFO("Root entity has no parent");
		CHECK(Object.IsValid() == false);
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Root entity's has a single child");
		CHECK(Subjects.Num() == 1);
		INFO("Root entity's sole child is the middle entity");
		CHECK(Subjects.Last() == Entities[MiddleIndex]);

		FArchetypeGroupHandle GroupHandle = EntityManager->GetGroupForEntity(Entities[EntityIndex], RelationTraits->RegisteredGroupType);
		INFO("Leaf entity's is at expected group level");
		CHECK(static_cast<int32>(GroupHandle.GetGroupID()) == 0);
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::WithoutDepthGrouping", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationHierarchyWithoutDepthGrouping");
	LocalRelationTraits.bGroupParticipantsByDepth = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));
	const FRelationTypeTraits& LocalRegisteredTraits = EntityManager->GetTypeManager().GetRelationTypeChecked(LocalRelationTypeHandle);
	// registering a type can reallocate the type manager's storage, which the fixture's cached RelationTraits pointer does not follow
	const FRelationTypeTraits& FixtureTraits = EntityManager->GetTypeManager().GetRelationTypeChecked(RelationTypeHandle);

	INFO("The ungrouped type is hierarchical");
	CHECK(LocalRegisteredTraits.bHierarchical);
	INFO("The ungrouped type does not group its participants");
	CHECK(LocalRegisteredTraits.ShouldGroupParticipantsByDepth() == false);
	INFO("The fixture's type keeps the default and groups its participants");
	CHECK(FixtureTraits.ShouldGroupParticipantsByDepth());
	// a group handle of an invalid type is invalid for every entity, which would make the checks below pass vacuously
	INFO("The ungrouped type has a valid group type to be queried with");
	CHECK(LocalRegisteredTraits.RegisteredGroupType.IsValid());

	constexpr int32 NumEntities = 3;
	constexpr int32 LeafIndex = 1;
	constexpr int32 MiddleIndex = 0;
	constexpr int32 RootIndex = 2;

	TArray<FMassEntityHandle> UngroupedEntities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumEntities, UngroupedEntities);
	// the control chain is built the same way with the fixture's type, to show the regrouping is observable here
	TArray<FMassEntityHandle> GroupedEntities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumEntities, GroupedEntities);

	// leaf first, so the second call has a sub-hierarchy below its Subject for the grouping to walk
	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, UngroupedEntities[LeafIndex], UngroupedEntities[MiddleIndex]);
	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, UngroupedEntities[MiddleIndex], UngroupedEntities[RootIndex]);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, GroupedEntities[LeafIndex], GroupedEntities[MiddleIndex]);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, GroupedEntities[MiddleIndex], GroupedEntities[RootIndex]);
	EntityManager->FlushCommands();

	constexpr int32 ExpectedDepths[NumEntities] = { /*Middle*/1, /*Leaf*/2, /*Root*/0 };
	for (int32 EntityIndex = 0; EntityIndex < NumEntities; ++EntityIndex)
	{
		const FArchetypeGroupHandle GroupedHandle = EntityManager->GetGroupForEntity(GroupedEntities[EntityIndex]
			, FixtureTraits.RegisteredGroupType);
		INFO("Control: the participant has been put in a group");
		CHECK(GroupedHandle.IsValid());
		INFO("Control: the participant's group is its depth");
		CHECK(static_cast<int32>(GroupedHandle.GetGroupID()) == ExpectedDepths[EntityIndex]);

		const FArchetypeGroupHandle UngroupedHandle = EntityManager->GetGroupForEntity(UngroupedEntities[EntityIndex]
			, LocalRegisteredTraits.RegisteredGroupType);
		INFO("The participant of the ungrouped type has not been put in a group");
		CHECK(UngroupedHandle.IsValid() == false);
	}

	// both roles of the test type add the same element, so without depth groups nothing tells the three participants apart
	const FMassArchetypeHandle UngroupedRootArchetype = EntityManager->GetArchetypeForEntity(UngroupedEntities[RootIndex]);
	INFO("Taking part in the relation still adds the role element");
	CHECK(UngroupedRootArchetype != IntsArchetype);
	INFO("Ungrouped Middle shares the Root's archetype");
	CHECK(EntityManager->GetArchetypeForEntity(UngroupedEntities[MiddleIndex]) == UngroupedRootArchetype);
	INFO("Ungrouped Leaf shares the Root's archetype");
	CHECK(EntityManager->GetArchetypeForEntity(UngroupedEntities[LeafIndex]) == UngroupedRootArchetype);
	INFO("Control: grouped Middle and Root are in different archetypes");
	CHECK(EntityManager->GetArchetypeForEntity(GroupedEntities[MiddleIndex]) != EntityManager->GetArchetypeForEntity(GroupedEntities[RootIndex]));

	TArray<FMassEntityHandle> Objects = RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, UngroupedEntities[LeafIndex]);
	INFO("Ungrouped Leaf's sole Object is the Middle");
	// REQUIRE: the element read below is out of bounds otherwise
	REQUIRE(Objects.Num() == 1);
	CHECK(Objects[0] == UngroupedEntities[MiddleIndex]);
	Objects = RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, UngroupedEntities[MiddleIndex]);
	INFO("Ungrouped Middle's sole Object is the Root");
	// REQUIRE: the element read below is out of bounds otherwise
	REQUIRE(Objects.Num() == 1);
	CHECK(Objects[0] == UngroupedEntities[RootIndex]);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::SelfRelationWithoutDepthGrouping", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationSelfRelationWithoutDepthGrouping");
	LocalRelationTraits.bGroupParticipantsByDepth = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	const FMassEntityHandle Entity = EntityManager->CreateEntity(IntsArchetype);

	FMassEntityHandle SelfRelationEntity;
	{
		FReArmedEnsureScope EnsureScope("Hierarchical relation requires the subject and object to be different");
		SelfRelationEntity = RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, Entity, Entity);
		INFO("The self-relation raised the ensure");
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();
	INFO("The self-relation has been rejected");
	CHECK(SelfRelationEntity.IsValid() == false);
	INFO("The entity did not become its own Object");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Entity).Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::TrivialReparenting", "[Mass][Relation]")
{
	if (FEntityBuilder::GetDefaultValueOfForceDeferredCommit())
	{
		// this test assumes synchronous EntityBuilder commits. Bailing out
		// to avoid generating false positives
		return;
	}

	constexpr int32 NumEntities = 3;
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, NumEntities, Entities);

	constexpr int32 LeafIndex = 1;
	constexpr int32 OriginalParentIndex = 0;
	constexpr int32 FinalParentIndex = 2;
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[LeafIndex], Entities[OriginalParentIndex]);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[LeafIndex], Entities[FinalParentIndex]);
	{
		constexpr int32 EntityIndex = LeafIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);
		INFO("Leaf entity's Object vs Original Parent");
		CHECK(Object != Entities[OriginalParentIndex]);
		INFO("Leaf entity's Object vs Final Parent");
		CHECK(Object == Entities[FinalParentIndex]);

		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Leaf entity's has no children");
		CHECK(Subjects.IsEmpty());
	}
	{
		constexpr int32 EntityIndex = OriginalParentIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);
		INFO("Original Parent has a parent");
		CHECK_FALSE(Object.IsValid());

		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Original Parent has no children");
		CHECK(Subjects.IsEmpty());
	}
	{
		constexpr int32 EntityIndex = FinalParentIndex;
		const FMassEntityHandle Object = GetRelationObject(Entities[EntityIndex]);
		INFO("Final Parent has a parent");
		CHECK_FALSE(Object.IsValid());

		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[EntityIndex]);
		INFO("Final Parent has one child");
		CHECK(Subjects.Num() == 1);
		INFO("Final Parent's sole child is the Leaf entity");
		CHECK(Subjects.Last() == Entities[LeafIndex]);
	}
}

TEST_CASE_METHOD(FMassLLTComplexHierarchyFixture, "Mass::Relation::Hierarchy::ChildOf", "[Mass][Relation]")
{
	// no relation
	for (int32 EntityIndex = 0; EntityIndex < Entities.Num(); ++EntityIndex)
	{
		if (EntityIndex != NoRelation)
		{
			INFO("NoRelation is a child of another entity");
			CHECK_FALSE(RelationshipManagerPtr->IsSubjectOfRelation(RelationTypeHandle, Entities[NoRelation], Entities[EntityIndex]));
			INFO("NoRelation is a parent to another entity");
			CHECK_FALSE(RelationshipManagerPtr->IsSubjectOfRelation(RelationTypeHandle, Entities[EntityIndex], Entities[NoRelation]));
		}
	}

	// simple 1-1 hierarchy
	INFO("(NOT) SingleChildParent is a child of SingleChildChild");
	CHECK_FALSE(RelationshipManagerPtr->IsSubjectOfRelation(RelationTypeHandle, Entities[SingleChildParent], Entities[SingleChildChild]));
	INFO("SingleChildChild is a child of SingleChildParent");
	CHECK(RelationshipManagerPtr->IsSubjectOfRelation(RelationTypeHandle, Entities[SingleChildChild], Entities[SingleChildParent]));

	// We'll test everything else in bulk. Here's what we want to see, rows are "children", columns the result of IsSubjectOfRelation
	// note that Result contains cumulative results, so we test indirect relations too
	for (int32 ChildIndex = 0; ChildIndex < Entities.Num(); ++ChildIndex)
	{
		for (int32 ParentIndex = 0; ParentIndex < Entities.Num(); ++ParentIndex)
		{
			INFO("Child is a child");
			CHECK(RelationshipManagerPtr->IsSubjectOfRelationRecursive(RelationTypeHandle, Entities[ChildIndex], Entities[ParentIndex]) == Result[ChildIndex][ParentIndex]);
		}
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Policy::OnObjectDestroyed", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
	const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);

	EntityManager->DestroyEntity(ObjectEntity);
	EntityManager->FlushCommands();
	INFO("The source entity is destroyed along with the relation object");
	CHECK(EntityManager->IsEntityValid(SubjectEntity) == false);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Policy::OnSubjectDestroyed", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationA");
		LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::Destroy;

		const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, SubjectEntity, ObjectEntity);

		EntityManager->DestroyEntity(SubjectEntity);
		EntityManager->FlushCommands();
		INFO("The object entity is destroyed along with the relation source");
		CHECK(EntityManager->IsEntityValid(ObjectEntity) == false);
	}
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationB");
		LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::CleanUp;
		const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, SubjectEntity, ObjectEntity);

		EntityManager->DestroyEntity(SubjectEntity);
		EntityManager->FlushCommands();
		INFO("The object entity is still valid once the relation source gets destroyed");
		CHECK(EntityManager->IsEntityValid(ObjectEntity));
		// The relation has been cleaned up
		INFO("The object entity is still valid once the the relation source gets destroyed");
		CHECK(EntityManager->IsEntityValid(ObjectEntity));
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, ObjectEntity);
		INFO("Expected remaining sources count");
		CHECK(Subjects.Num() == 0);
	}
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationC");
		LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::Splice;
		// not that for this test to work the Object's Destruction policy can't be Destroy
		// since then the LeafEntity (created below) will be destroyed as part of SubjectEntity's destruction
		// before the new, patched relation gets created
		LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].DestructionPolicy = ERemovalPolicy::Splice;
		const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle LeafEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, SubjectEntity, ObjectEntity);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, LeafEntity, SubjectEntity);

		EntityManager->DestroyEntity(SubjectEntity);
		EntityManager->FlushCommands();
		INFO("The object entity is still valid once the relation source gets destroyed");
		CHECK(EntityManager->IsEntityValid(ObjectEntity));
		INFO("The leaf entity is still valid once the relation source gets destroyed");
		CHECK(EntityManager->IsEntityValid(LeafEntity));
		TArray<FMassEntityHandle> Subjects = RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, ObjectEntity);
		INFO("Expected remaining sources count");
		REQUIRE(Subjects.Num() == 1);
		INFO("The leaf entity is the child now");
		CHECK(Subjects[0] == LeafEntity);
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Policy::SpliceMultipleChildren", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationSpliceMany");
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::Splice;
	// see Mass::Relation::Policy::OnSubjectDestroyed: the Object policy must not be Destroy or the leaves die with the middle entity
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].DestructionPolicy = ERemovalPolicy::Splice;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	const FMassEntityHandle GrandParentEntity = EntityManager->CreateEntity(OriginalArchetype);
	const FMassEntityHandle MiddleEntity = EntityManager->CreateEntity(OriginalArchetype);
	const FMassEntityHandle FirstLeafEntity = EntityManager->CreateEntity(OriginalArchetype);
	const FMassEntityHandle SecondLeafEntity = EntityManager->CreateEntity(OriginalArchetype);

	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, MiddleEntity, GrandParentEntity);
	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, FirstLeafEntity, MiddleEntity);
	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, SecondLeafEntity, MiddleEntity);

	// splicing out an entity with several children reattaches them all to its single object, which is
	// the one place inside Mass that depends on broadcasting a single Object across many Subjects
	EntityManager->DestroyEntity(MiddleEntity);
	EntityManager->FlushCommands();

	INFO("The first leaf survived the splice");
	CHECK(EntityManager->IsEntityValid(FirstLeafEntity));
	INFO("The second leaf survived the splice");
	CHECK(EntityManager->IsEntityValid(SecondLeafEntity));

	TArray<FMassEntityHandle> GrandParentsChildren = RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, GrandParentEntity);
	INFO("Both leaves were reattached to the grandparent");
	CHECK(GrandParentsChildren.Num() == 2);
	INFO("The grandparent knows the first leaf");
	CHECK(GrandParentsChildren.Contains(FirstLeafEntity));
	INFO("The grandparent knows the second leaf");
	CHECK(GrandParentsChildren.Contains(SecondLeafEntity));

	TArray<FMassEntityHandle> FirstLeafsParents = RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, FirstLeafEntity);
	INFO("The first leaf has exactly one parent");
	REQUIRE(FirstLeafsParents.Num() == 1);
	INFO("The first leaf's parent is the grandparent");
	CHECK(FirstLeafsParents[0] == GrandParentEntity);
}

#if DO_ENSURE
TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Policy::SpliceOneSidedEntity", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationSpliceOneSided");
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::Splice;
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].DestructionPolicy = ERemovalPolicy::Splice;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	{
		const FMassEntityHandle ParentEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle LeafEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, LeafEntity, ParentEntity);

		FReArmedEnsureScope EnsureScope;
		EntityManager->DestroyEntity(LeafEntity);
		EntityManager->FlushCommands();

		INFO("Splicing out an entity with no subjects is not expected to raise an ensure");
		CHECK(EnsureScope.GetCount() == 0);
		INFO("The parent is expected to outlive its only child");
		CHECK(EntityManager->IsEntityValid(ParentEntity));
	}
	{
		const FMassEntityHandle RootEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ChildEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, ChildEntity, RootEntity);

		FReArmedEnsureScope EnsureScope;
		EntityManager->DestroyEntity(RootEntity);
		EntityManager->FlushCommands();

		INFO("Splicing out an entity with no objects is not expected to raise an ensure");
		CHECK(EnsureScope.GetCount() == 0);
		INFO("The child is expected to outlive its parent");
		CHECK(EntityManager->IsEntityValid(ChildEntity));
	}
}
#endif // DO_ENSURE

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Policy::DestroyEverything", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;
	{
		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);

		EntityManager->DestroyEntity(ObjectEntity);
		EntityManager->FlushCommands();
		INFO("The source entity is destroyed along with the relation object");
		CHECK(EntityManager->IsEntityValid(SubjectEntity) == false);
	}
	{
		const FMassEntityHandle SubjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		const FMassEntityHandle ObjectEntity = EntityManager->CreateEntity(OriginalArchetype);
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, SubjectEntity, ObjectEntity);

		EntityManager->DestroyEntity(SubjectEntity);
		EntityManager->FlushCommands();
		INFO("The source entity is destroyed along with the relation object");
		CHECK(EntityManager->IsEntityValid(SubjectEntity) == false);
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Hierarchy::TrivialCycle", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	const FMassEntityHandle Entity = EntityManager->CreateEntity(OriginalArchetype);
	// a catch-all scope rather than a counted one: this case pins the archetype outcome, not which diagnostic reported
	{
		FEnsureScope EnsureScope;
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entity, Entity);
	}

	const FMassArchetypeHandle FinalArchetype = EntityManager->GetArchetypeForEntity(Entity);
	INFO("The entity has not changed archetypes");
	CHECK(FinalArchetype == OriginalArchetype);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::DestructionPolicy", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	UScriptStruct* DestroyChildOnParentDestructionRelation = MakeRelationType("DestroyChildOnParentDestruction");
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription(DestroyChildOnParentDestructionRelation);
	LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Object)].DestructionPolicy = ERemovalPolicy::Destroy;

	FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 2, Entities);

	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, Entities[1], Entities[0]);
	EntityManager->FlushCommands();

	EntityManager->DestroyEntity(Entities[0]);

	EntityManager->FlushCommands();
	INFO("Destroying the parent destroys the child.");
	CHECK(EntityManager->IsEntityActive(Entities[1]) == false);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Exclusivity", "[Mass][Relation]")
{
	if (FEntityBuilder::GetDefaultValueOfForceDeferredCommit())
	{
		// this test assumes synchronous EntityBuilder commits. Bailing out
		// to avoid generating false positives
		return;
	}

	constexpr int32 NumEntities = 3;
	constexpr int32 OriginalParentIndex = 0;
	constexpr int32 ChildIndex = 1;
	constexpr int32 NewParentIndex = 2;
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	UScriptStruct* DestroyChildOnParentDestructionRelation = MakeRelationType("DestroyChildOnParentDestruction");
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription(DestroyChildOnParentDestructionRelation);
	LocalRelationTraits.RoleTraits[static_cast<uint8>(ERelationRole::Subject)].DestructionPolicy = ERemovalPolicy::Destroy;

	FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, NumEntities, Entities);

	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, Entities[ChildIndex], Entities[OriginalParentIndex]);
	// swapping parent
	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, Entities[ChildIndex], Entities[NewParentIndex]);

	INFO("Original parent has no children");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Entities[OriginalParentIndex]).Num() == 0);
	INFO("New parent has exactly one child");
	REQUIRE(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Entities[NewParentIndex]).Num() == 1);
	INFO("New parent's child matches expectations");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Entities[NewParentIndex])[0] == Entities[ChildIndex]);
	INFO("The Child has parents");
	REQUIRE(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Entities[ChildIndex]).Num() > 0);
	INFO("The Child knows about the new parent");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Entities[ChildIndex])[0] == Entities[NewParentIndex]);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::ReparentBackBeforeEvictedRelationIsDestroyed", "[Mass][Relation]")
{
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);
	const FMassEntityHandle Child = Entities[0];
	const FMassEntityHandle FirstParent = Entities[1];
	const FMassEntityHandle OtherParent = Entities[2];

	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Child, FirstParent);
	EntityManager->FlushCommands();
	{
		// holds back the destruction of the relation entity evicted by the first re-parent until the child is back under FirstParent
		TSharedRef<FMassObserverManager::FObserverLock> ObserversLock = EntityManager->GetOrMakeObserversLock();
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Child, OtherParent);
		RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Child, FirstParent);
	}
	EntityManager->FlushCommands();

	const TArray<FMassEntityHandle> Parents = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, Child);
	INFO("Destroying the evicted relation entity leaves the child's newer relation to the same parent in place, and only that one");
	REQUIRE(Parents.Num() == 1);
	CHECK(Parents[0] == FirstParent);
	const TArray<FMassEntityHandle> Children = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, FirstParent);
	INFO("The first parent lists the child once");
	REQUIRE(Children.Num() == 1);
	CHECK(Children[0] == Child);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::InvalidRelations", "[Mass][Relation]")
{
	if (FEntityBuilder::GetDefaultValueOfForceDeferredCommit())
	{
		// this test assumes synchronous EntityBuilder commits. Bailing out
		// to avoid generating false positives
		return;
	}

	constexpr int32 NumEntities = 5;
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	UScriptStruct* DestroyChildOnParentDestructionRelation = MakeRelationType("DestroyChildOnParentDestruction");
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription(DestroyChildOnParentDestructionRelation);
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, NumEntities, Entities);

	RelationshipManagerPtr->CreateRelationInstance(LocalRelationTypeHandle, Entities[0], Entities[1]);
	EntityManager->FlushCommands();

	// broadcasting a single Subject across multiple Objects would give one child two parents, and the Object role is exclusive.
	// entities 2..4 are untouched by the relation above, so both pairs are valid and the fan-out is what gets rejected
	{
		FReArmedEnsureScope EnsureScope("The same Subject cannot take part in several pairs of one batch while the Object role is exclusive"
			": each pair would destroy the relation created for the one before it");
		TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle
			, TArrayView<FMassEntityHandle>(&Entities[2], 1), TArrayView<FMassEntityHandle>(&Entities[3], 2));
		CHECK(EnsureScope.GetCount() > 0);
		INFO("A: The fan-out onto an exclusive Object role created nothing");
		CHECK(RelationInstances.Num() == 0);
	}
	{
		// Multiple expected ensure failures: invalid subject, invalid object, self-relation, duplicate relation
		FEnsureScope EnsureScope;

		TArray<FMassEntityHandle> Subjects;
		TArray<FMassEntityHandle> Objects;

		// Invalid subject entity
		Subjects.Add(FMassEntityHandle());
		Objects.Add(Entities[0]);

		// Invalid object entity
		Subjects.Add(Entities[0]);
		Objects.Add(FMassEntityHandle());

		// Self-relation (subject == object)
		Subjects.Add(Entities[0]);
		Objects.Add(Entities[0]);

		// this one we expect to succeed:
		Subjects.Add(Entities[1]);
		Objects.Add(Entities[2]);

		// Duplicate relation
		Subjects.Add(Entities[0]);
		Objects.Add(Entities[1]);

		TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);

		INFO("Expected number of valid relation instances created");
		REQUIRE(RelationInstances.Num() == 1);

		FMassRelationFragment* RelationFragment = EntityManager->GetFragmentDataPtr<FMassRelationFragment>(RelationInstances[0]);
		INFO("The created relation entity has the relation fragment");
		REQUIRE(RelationFragment != nullptr);
		INFO("The created relation instance has the expected subject");
		CHECK(RelationFragment->Subject == Entities[1]);
		INFO("The created relation instance has the expected object");
		CHECK(RelationFragment->Object == Entities[2]);
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::BroadcastObject", "[Mass][Relation]")
{
	constexpr int32 NumEntities = 4;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumEntities, Entities);

	FMassEntityHandle Parent = Entities[0];
	TArray<FMassEntityHandle> Children({ Entities[1], Entities[2], Entities[3] });

	TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(RelationTypeHandle
		, Children, TArrayView<FMassEntityHandle>(&Parent, 1));
	EntityManager->FlushCommands();

	INFO("One relation instance per broadcast pair");
	CHECK(RelationInstances.Num() == Children.Num());

	TArray<FMassEntityHandle> ParentsChildren = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Parent);
	INFO("The parent kept every child, none evicted the one before it");
	CHECK(ParentsChildren.Num() == Children.Num());
	for (const FMassEntityHandle Child : Children)
	{
		INFO("The parent knows this child");
		CHECK(ParentsChildren.Contains(Child));

		TArray<FMassEntityHandle> ChildsParents = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, Child);
		INFO("The child has exactly one parent");
		REQUIRE(ChildsParents.Num() == 1);
		INFO("The child's parent is the broadcast Object");
		CHECK(ChildsParents[0] == Parent);
	}
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::BroadcastObjectSkipsInvalidPairs", "[Mass][Relation]")
{
	constexpr int32 NumEntities = 4;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumEntities, Entities);

	// the broadcast view is one element of a longer array, so a compaction that failed to skip the broadcast side
	// would swap into the trailing sentinels rather than run off the end of a lone handle
	TArray<FMassEntityHandle> ObjectStorage({ Entities[0], Entities[2], Entities[3] });
	const FMassEntityHandle Parent = ObjectStorage[0];
	// the Parent pairs with itself in the middle slot, which a hierarchical relation rejects
	TArray<FMassEntityHandle> Children({ Entities[1], Parent, Entities[2] });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("Hierarchical relation requires the subject and object to be different");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(RelationTypeHandle
			, Children, TArrayView<FMassEntityHandle>(&ObjectStorage[0], 1));
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("Only the valid pairs produced relation instances");
	CHECK(RelationInstances.Num() == 2);
	INFO("The broadcast Object itself was not swapped out by the compaction");
	CHECK(ObjectStorage[0] == Entities[0]);
	INFO("The compaction did not write past the broadcast view");
	CHECK(ObjectStorage[1] == Entities[2]);
	CHECK(ObjectStorage[2] == Entities[3]);

	TArray<FMassEntityHandle> ParentsChildren = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Parent);
	INFO("The parent got both surviving children");
	CHECK(ParentsChildren.Num() == 2);
	INFO("The parent is not its own child");
	CHECK(ParentsChildren.Contains(Parent) == false);
	INFO("The parent knows the first child");
	CHECK(ParentsChildren.Contains(Entities[1]));
	INFO("The parent knows the last child");
	CHECK(ParentsChildren.Contains(Entities[2]));
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedSubjectWithExclusiveObjectRole", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationRepeatedSubject");
	// depth-grouped hierarchical relations reject a repeated Subject for a separate reason; turn hierarchy off to isolate exclusivity
	LocalRelationTraits.bHierarchical = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FMassEntityHandle Child = Entities[0];
	TArray<FMassEntityHandle> Subjects({ Child, Child });
	TArray<FMassEntityHandle> Objects({ Entities[1], Entities[2] });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("The same Subject cannot take part in several pairs of one batch while the Object role is exclusive"
			": each pair would destroy the relation created for the one before it");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("The batch was rejected whole rather than leaving the last pair standing");
	CHECK(RelationInstances.Num() == 0);
	INFO("The child gained no parent");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child).Num() == 0);
	INFO("The first object gained no child");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Entities[1]).Num() == 0);
	INFO("The second object gained no child");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Entities[2]).Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedObjectWithExclusiveSubjectRole", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationRepeatedObject");
	// the mirror of the default shape: an Object may hold a single Subject, a Subject may hold many Objects
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].bExclusive = true;
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive = false;
	LocalRelationTraits.bHierarchical = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FMassEntityHandle Parent = Entities[0];
	TArray<FMassEntityHandle> Subjects({ Entities[1], Entities[2] });
	TArray<FMassEntityHandle> Objects({ Parent, Parent });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("The same Object cannot take part in several pairs of one batch while the Subject role is exclusive"
			": each pair would destroy the relation created for the one before it");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("The batch was rejected whole rather than leaving the last pair standing");
	CHECK(RelationInstances.Num() == 0);
	INFO("The parent gained no child");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Parent).Num() == 0);
	INFO("The first subject gained no object");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Entities[1]).Num() == 0);
	INFO("The second subject gained no object");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Entities[2]).Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedSubjectInHierarchicalRelation", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationRepeatedSubjectHierarchy");
	// with the Object role non-exclusive nothing would be evicted; the hierarchy grouping is what cannot cope
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FMassEntityHandle Child = Entities[0];
	TArray<FMassEntityHandle> Subjects({ Child, Child });
	TArray<FMassEntityHandle> Objects({ Entities[1], Entities[2] });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("The same Subject cannot take part in several pairs of one depth-grouped hierarchical relation batch"
			": the grouping keeps the first depth it is given per entity");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("The batch was rejected whole");
	CHECK(RelationInstances.Num() == 0);
	INFO("The child gained no parent");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child).Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedSubjectInHierarchicalRelationWithoutDepthGrouping", "[Mass][Relation]")
{
	// RepeatedSubjectInHierarchicalRelation with the grouping off: distinct Objects leave nothing to reject the batch for
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationRepeatedSubjectUngroupedHierarchy");
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive = false;
	LocalRelationTraits.bGroupParticipantsByDepth = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));
	INFO("The type is hierarchical");
	CHECK(EntityManager->GetTypeManager().GetRelationTypeChecked(LocalRelationTypeHandle).bHierarchical);

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FMassEntityHandle Child = Entities[0];
	TArray<FMassEntityHandle> Subjects({ Child, Child });
	TArray<FMassEntityHandle> Objects({ Entities[1], Entities[2] });

	TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
	EntityManager->FlushCommands();

	INFO("Both pairs produced a relation instance");
	CHECK(RelationInstances.Num() == 2);
	TArray<FMassEntityHandle> ChildsObjects = RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child);
	INFO("The child gained both parents");
	CHECK(ChildsObjects.Num() == 2);
	INFO("The child knows the first parent");
	CHECK(ChildsObjects.Contains(Entities[1]));
	INFO("The child knows the second parent");
	CHECK(ChildsObjects.Contains(Entities[2]));
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedPairInHierarchicalRelationWithoutDepthGrouping", "[Mass][Relation]")
{
	// neither role is exclusive and nothing is grouped, so no other batch check stands in for the repeated pair one
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationRepeatedPairUngroupedHierarchy");
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Subject)].bExclusive = false;
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive = false;
	LocalRelationTraits.bGroupParticipantsByDepth = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	constexpr int32 NumEntities = 5;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumEntities, Entities);
	const FMassEntityHandle Child = Entities[0];
	const FMassEntityHandle Parent = Entities[1];
	const FMassEntityHandle OtherParent = Entities[2];
	const FMassEntityHandle OtherChild = Entities[3];
	const FMassEntityHandle BroadcastChild = Entities[4];

	// more pairs than HasRepeatedPair scans linearly, each with a Subject of its own and the two parents alternating
	constexpr int32 NumLargeBatchPairs = 20;
	TArray<FMassEntityHandle> LargeBatchSubjects;
	EntityManager->BatchCreateEntities(IntsArchetype, NumLargeBatchPairs, LargeBatchSubjects);
	TArray<FMassEntityHandle> LargeBatchObjects;
	for (int32 PairIndex = 0; PairIndex < NumLargeBatchPairs; ++PairIndex)
	{
		LargeBatchObjects.Add((PairIndex % 2) == 0 ? Parent : OtherParent);
	}
	// the last pair takes the first pair's Subject, which pair 0 relates to Parent
	LargeBatchSubjects.Last() = LargeBatchSubjects[0];

	auto CheckBatchIsRejected = [this, LocalRelationTypeHandle, Child, Parent, OtherParent, OtherChild]
		(const char* BatchName, TArray<FMassEntityHandle> Subjects, TArray<FMassEntityHandle> Objects)
	{
		CAPTURE(BatchName);
		TArray<FMassEntityHandle> RelationInstances;
		{
			FReArmedEnsureScope EnsureScope("The same Subject and Object pair cannot be listed twice in one batch of a hierarchical relation"
				": every occurrence would become a relation instance of its own");
			RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
			INFO("The repeated pair raised the ensure");
			CHECK(EnsureScope.GetCount() > 0);
		}
		EntityManager->FlushCommands();

		INFO("The batch was rejected whole");
		CHECK(RelationInstances.Num() == 0);
		INFO("The child gained no parent");
		CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child).Num() == 0);
		INFO("The other child gained no parent");
		CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, OtherChild).Num() == 0);
		INFO("The parent gained no child");
		CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Parent).Num() == 0);
		INFO("The other parent gained no child");
		CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, OtherParent).Num() == 0);
	};

	// the repeated pair is kept apart by a pair that repeats only its Subject, and by one that repeats only its Object
	CheckBatchIsRejected("Pair-indexed", { Child, Child, OtherChild, Child }, { Parent, OtherParent, Parent, Parent });
	// a broadcast side repeats its entity in every pair
	CheckBatchIsRejected("Broadcast Subject", { Child }, { Parent, OtherParent, Parent });
	CheckBatchIsRejected("Broadcast Object", { Child, OtherChild, Child }, { Parent });
	// the last pair repeats pair 0
	TArray<FMassEntityHandle> RepeatingLargeBatchObjects = LargeBatchObjects;
	RepeatingLargeBatchObjects.Last() = Parent;
	CheckBatchIsRejected("Large batch", LargeBatchSubjects, RepeatingLargeBatchObjects);

	// control: a Subject and an Object are each in two pairs, and no pair is repeated
	TArray<FMassEntityHandle> Subjects({ Child, Child, OtherChild });
	TArray<FMassEntityHandle> Objects({ Parent, OtherParent, Parent });
	const TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, Subjects, Objects);
	EntityManager->FlushCommands();
	INFO("Every distinct pair produced a relation instance");
	CHECK(RelationInstances.Num() == 3);
	INFO("The child gained both parents");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child).Num() == 2);
	INFO("The other child gained its parent");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, OtherChild).Num() == 1);
	INFO("The parent gained both children");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(LocalRelationTypeHandle, Parent).Num() == 2);

	// control: a broadcast Subject with distinct Objects repeats no pair
	TArray<FMassEntityHandle> BroadcastSubject({ BroadcastChild });
	TArray<FMassEntityHandle> DistinctObjects({ Parent, OtherParent });
	const TArray<FMassEntityHandle> BroadcastRelationInstances
		= RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, BroadcastSubject, DistinctObjects);
	EntityManager->FlushCommands();
	INFO("Every pair of the broadcast Subject produced a relation instance");
	CHECK(BroadcastRelationInstances.Num() == 2);
	INFO("The broadcast child gained both parents");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, BroadcastChild).Num() == 2);

	// control: the large batch as built, where the last pair repeats pair 0's Subject with the other parent
	const TArray<FMassEntityHandle> LargeBatchRelationInstances
		= RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle, LargeBatchSubjects, LargeBatchObjects);
	EntityManager->FlushCommands();
	INFO("Every pair of the large batch produced a relation instance");
	CHECK(LargeBatchRelationInstances.Num() == NumLargeBatchPairs);
	INFO("The Subject repeated in the large batch gained both parents");
	CHECK(RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, LargeBatchSubjects[0]).Num() == 2);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatedObjectIsAllowedWhenTheAccumulatingRoleIsNotExclusive", "[Mass][Relation]")
{
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 3, Entities);

	const FMassEntityHandle Parent = Entities[0];
	// the equal-length spelling of the broadcast in Mass::Relation::BroadcastObject: a repeated Object accumulates in the
	// Subject role's slot, which the fixture's relation leaves non-exclusive, so the batch must not be rejected
	TArray<FMassEntityHandle> Subjects({ Entities[1], Entities[2] });
	TArray<FMassEntityHandle> Objects({ Parent, Parent });

	TArray<FMassEntityHandle> RelationInstances = RelationshipManagerPtr->CreateRelationInstances(RelationTypeHandle, Subjects, Objects);
	EntityManager->FlushCommands();

	INFO("Both pairs produced a relation instance");
	CHECK(RelationInstances.Num() == 2);

	TArray<FMassEntityHandle> ParentsChildren = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Parent);
	INFO("The parent kept both children");
	CHECK(ParentsChildren.Num() == 2);
	INFO("The parent knows the first child");
	CHECK(ParentsChildren.Contains(Entities[1]));
	INFO("The parent knows the second child");
	CHECK(ParentsChildren.Contains(Entities[2]));
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatCompactedAwayIsNotHeldAgainstTheBatch", "[Mass][Relation]")
{
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 2, Entities);

	const FMassEntityHandle Child = Entities[0];
	// the fixture's Object role is exclusive, so this pair of Subjects would be rejected outright - but the pair carrying
	// the repeat is invalid and compacts away first, leaving a single legal pair behind
	TArray<FMassEntityHandle> Subjects({ Child, Child });
	TArray<FMassEntityHandle> Objects({ FMassEntityHandle(), Entities[1] });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("Relation needs a valid Object entity");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(RelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("The surviving pair produced its relation instance");
	CHECK(RelationInstances.Num() == 1);
	INFO("The child got the one valid parent");
	CHECK(RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, Child).Num() == 1);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::RepeatDetectedInABatchTooWideForTheLinearScan", "[Mass][Relation]")
{
	// past the point where the repeat search switches from a linear scan to a set; the repeat sits in the last pair so
	// the scan cannot short-circuit before reaching the widest part of either implementation
	constexpr int32 NumPairs = 20;
	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, NumPairs + 1, Entities);

	TArray<FMassEntityHandle> Subjects;
	TArray<FMassEntityHandle> Objects;
	for (int32 PairIndex = 0; PairIndex < NumPairs; ++PairIndex)
	{
		Subjects.Add(Entities[PairIndex]);
		Objects.Add(Entities[NumPairs]);
	}
	// the fixture's Subject role is non-exclusive, so a repeated Object alone would be legal; repeating a Subject in the
	// last pair is what the exclusive Object role rejects
	Subjects.Last() = Entities[0];

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("The same Subject cannot take part in several pairs of one batch while the Object role is exclusive"
			": each pair would destroy the relation created for the one before it");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(RelationTypeHandle, Subjects, Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("The batch was rejected whole");
	CHECK(RelationInstances.Num() == 0);
	INFO("The shared object gained no child");
	CHECK(RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[NumPairs]).Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::BroadcastSubject", "[Mass][Relation]")
{
	FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestRelationBroadcastSubject");
	// one Subject fanning out across several Objects is only legal where the Object role it accumulates is not exclusive;
	// hierarchy is off for the same reason - it rejects a shared Subject on depth grounds
	LocalRelationTraits.RoleTraits[static_cast<int32>(ERelationRole::Object)].bExclusive = false;
	LocalRelationTraits.bHierarchical = false;
	const FTypeHandle LocalRelationTypeHandle = EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(IntsArchetype, 4, Entities);

	// the broadcast view is one element of a longer array, so a compaction that failed to skip the broadcast side
	// would swap into the trailing sentinels rather than run off the end of a lone handle
	TArray<FMassEntityHandle> SubjectStorage({ Entities[0], Entities[2], Entities[3] });
	const FMassEntityHandle Child = SubjectStorage[0];
	// the middle Object is invalid, so the mirror of Mass::Relation::BroadcastObjectSkipsInvalidPairs compacts the Objects side
	TArray<FMassEntityHandle> Objects({ Entities[1], FMassEntityHandle(), Entities[2] });

	TArray<FMassEntityHandle> RelationInstances;
	{
		FReArmedEnsureScope EnsureScope("Relation needs a valid Object entity");
		RelationInstances = RelationshipManagerPtr->CreateRelationInstances(LocalRelationTypeHandle
			, TArrayView<FMassEntityHandle>(&SubjectStorage[0], 1), Objects);
		CHECK(EnsureScope.GetCount() > 0);
	}
	EntityManager->FlushCommands();

	INFO("Only the valid pairs produced relation instances");
	CHECK(RelationInstances.Num() == 2);
	INFO("The broadcast Subject itself was not swapped out by the compaction");
	CHECK(SubjectStorage[0] == Entities[0]);
	INFO("The compaction did not write past the broadcast view");
	CHECK(SubjectStorage[1] == Entities[2]);
	CHECK(SubjectStorage[2] == Entities[3]);

	TArray<FMassEntityHandle> ChildsParents = RelationshipManagerPtr->GetRelationObjects(LocalRelationTypeHandle, Child);
	INFO("The child collected both valid objects");
	CHECK(ChildsParents.Num() == 2);
	INFO("The child knows the first object");
	CHECK(ChildsParents.Contains(Entities[1]));
	INFO("The child knows the last object");
	CHECK(ChildsParents.Contains(Entities[2]));
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::Type::Registration", "[Mass][Relation]")
{
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestFragmentA");
		EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));
	}
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestFragmentA");
		// make it different
		LocalRelationTraits.bHierarchical = !LocalRelationTraits.bHierarchical;
		REQUIRE_ENSURE_MSG("Modifying relationship after registration done is not supported",
			EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits)));
	}
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestFragmentB");
		// register with existing name - ensure suppressed by ensureMsgf one-time-per-callsite guard
		// (the ensure at MassTypeManager.cpp already fired above)
		FEnsureScope EnsureScope;
		EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));
	}
	{
		FRelationTypeTraits LocalRelationTraits = CreateRelationTypeDescription("TestFragmentA");
		// register existing traits - ensure suppressed (same callsite, same one-time guard)
		FEnsureScope EnsureScope;
		EntityManager->GetTypeManager().RegisterType(MoveTemp(LocalRelationTraits));
	}
}

TEST_CASE_METHOD(FMassLLTSymmetricCleanupFixture, "Mass::Relation::SymmetricCleanup", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 2, Entities);

	constexpr int32 ObjectIndex = 1;
	constexpr int32 SubjectIndex = 0;
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, Entities[SubjectIndex], Entities[ObjectIndex]);

	TArray<FMassEntityHandle> SubjectEntities = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Entities[ObjectIndex]);
	INFO("Expected number of object's subjects");
	REQUIRE(SubjectEntities.Num() == 1);
	INFO("Object's subject meets expectations");
	CHECK(SubjectEntities[0] == Entities[SubjectIndex]);

	TArray<FMassEntityHandle> ObjectEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, Entities[SubjectIndex]);
	INFO("Expected number of subject's objects");
	REQUIRE(ObjectEntities.Num() == 1);
	INFO("Subject's object meets expectations");
	CHECK(ObjectEntities[0] == Entities[ObjectIndex]);

	EntityManager->DestroyEntity(Entities[ObjectIndex]);

	ObjectEntities = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, Entities[SubjectIndex]);
	INFO("After object's destruction: Expected number of subject's objects");
	CHECK(ObjectEntities.Num() == 0);
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::HasRelationSubjectsAndObjects", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 3, Entities);

	const FMassEntityHandle ChildA = Entities[0];
	const FMassEntityHandle ChildB = Entities[1];
	const FMassEntityHandle Parent = Entities[2];

	// Before any relations: nothing should exist
	INFO("Parent has no subjects before relations");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, Parent));
	INFO("ChildA has no objects before relations");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, ChildA));
	INFO("ChildA has no subjects before relations");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, ChildA));

	// Create ChildA -> Parent
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildA, Parent);
	EntityManager->FlushCommands();

	INFO("Parent has subjects after first relation");
	CHECK(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, Parent));
	INFO("ChildA has objects after first relation");
	CHECK(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, ChildA));
	INFO("ChildA has no subjects (it is a leaf)");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, ChildA));
	INFO("Parent has no objects (it is a root)");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, Parent));

	// Create ChildB -> Parent (second child)
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildB, Parent);
	EntityManager->FlushCommands();

	INFO("Parent still has subjects after second relation");
	CHECK(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, Parent));
	INFO("ChildB has objects after relation");
	CHECK(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, ChildB));

	// Destroy ChildA -> Parent
	RelationshipManagerPtr->DestroyRelationInstance(RelationTypeHandle, ChildA, Parent);
	EntityManager->FlushCommands();

	INFO("Parent still has subjects (ChildB remains)");
	CHECK(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, Parent));
	INFO("ChildA has no objects after relation destroyed");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, ChildA));

	// Destroy ChildB -> Parent
	RelationshipManagerPtr->DestroyRelationInstance(RelationTypeHandle, ChildB, Parent);
	EntityManager->FlushCommands();

	INFO("Parent has no subjects after all relations destroyed");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationSubjects(RelationTypeHandle, Parent));
	INFO("ChildB has no objects after relation destroyed");
	CHECK_FALSE(RelationshipManagerPtr->HasRelationObjects(RelationTypeHandle, ChildB));
}

TEST_CASE_METHOD(FMassLLTRelationFixture, "Mass::Relation::ForEachRelationSubjectAndObject", "[Mass][Relation]")
{
	const FMassArchetypeHandle OriginalArchetype = IntsArchetype;

	TArray<FMassEntityHandle> Entities;
	EntityManager->BatchCreateEntities(OriginalArchetype, 4, Entities);

	const FMassEntityHandle ChildA = Entities[0];
	const FMassEntityHandle ChildB = Entities[1];
	const FMassEntityHandle ChildC = Entities[2];
	const FMassEntityHandle Parent = Entities[3];

	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildA, Parent);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildB, Parent);
	RelationshipManagerPtr->CreateRelationInstance(RelationTypeHandle, ChildC, Parent);
	EntityManager->FlushCommands();

	// ForEachRelationSubject: enumerate children of Parent
	{
		TArray<FMassEntityHandle> CollectedSubjects;
		RelationshipManagerPtr->ForEachRelationSubject(RelationTypeHandle, Parent,
			[&CollectedSubjects](FMassEntityHandle Entity)
			{
				CollectedSubjects.Add(Entity);
			});

		TArray<FMassEntityHandle> ExpectedSubjects = RelationshipManagerPtr->GetRelationSubjects(RelationTypeHandle, Parent);
		INFO("ForEachRelationSubject count matches GetRelationSubjects");
		CHECK(CollectedSubjects.Num() == ExpectedSubjects.Num());

		// Verify same set of entities (order may differ)
		for (const FMassEntityHandle& Expected : ExpectedSubjects)
		{
			INFO("ForEachRelationSubject contains expected entity");
			CHECK(CollectedSubjects.Contains(Expected));
		}
	}

	// ForEachRelationObject: enumerate parents of ChildA
	{
		TArray<FMassEntityHandle> CollectedObjects;
		RelationshipManagerPtr->ForEachRelationObject(RelationTypeHandle, ChildA,
			[&CollectedObjects](FMassEntityHandle Entity)
			{
				CollectedObjects.Add(Entity);
			});

		TArray<FMassEntityHandle> ExpectedObjects = RelationshipManagerPtr->GetRelationObjects(RelationTypeHandle, ChildA);
		INFO("ForEachRelationObject count matches GetRelationObjects");
		CHECK(CollectedObjects.Num() == ExpectedObjects.Num());

		for (const FMassEntityHandle& Expected : ExpectedObjects)
		{
			INFO("ForEachRelationObject contains expected entity");
			CHECK(CollectedObjects.Contains(Expected));
		}
	}

	// ForEach on entity with no relations: callback should not fire
	{
		int32 CallCount = 0;
		RelationshipManagerPtr->ForEachRelationSubject(RelationTypeHandle, ChildA,
			[&CallCount](FMassEntityHandle)
			{
				++CallCount;
			});
		INFO("ForEachRelationSubject on leaf fires zero callbacks");
		CHECK(CallCount == 0);
	}
	{
		int32 CallCount = 0;
		RelationshipManagerPtr->ForEachRelationObject(RelationTypeHandle, Parent,
			[&CallCount](FMassEntityHandle)
			{
				++CallCount;
			});
		INFO("ForEachRelationObject on root fires zero callbacks");
		CHECK(CallCount == 0);
	}
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
