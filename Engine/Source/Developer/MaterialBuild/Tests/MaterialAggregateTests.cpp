// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Materials/MaterialAggregate.h"
#include "TestHarness.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::MaterialBuild::Tests
{

static UMaterialAggregate* NewAggregate()
{
	return NewObject<UMaterialAggregate>(GetTransientPackage(), NAME_None, RF_Transient);
}

static void AddAggregateAttribute(UMaterialAggregate& Owner, FName Name, UMaterialAggregate* Target)
{
	FMaterialAggregateAttribute& Attribute = Owner.Attributes.AddDefaulted_GetRef();
	Attribute.Name = Name;
	Attribute.Type = EMaterialAggregateAttributeType::Aggregate;
	Attribute.Aggregate = Target;
}

static FPropertyChangedEvent MakeAttributeEvent(FName MemberName, EPropertyChangeType::Type ChangeType)
{
	return FPropertyChangedEvent(FMaterialAggregateAttribute::StaticStruct()->FindPropertyByName(MemberName), ChangeType);
}

TEST_CASE("MaterialBuild::MaterialAggregate::TypesAndCook", "[MaterialBuild][MaterialAggregate]")
{
	// The aggregate types live in MaterialBuild; BaseCoreRedirects.ini maps their /Script/Engine paths to these.
	CHECK(UMaterialAggregate::StaticClass()->GetPathName() == TEXT("/Script/MaterialBuild.MaterialAggregate"));
	CHECK(FMaterialAggregateAttribute::StaticStruct()->GetPathName() == TEXT("/Script/MaterialBuild.MaterialAggregateAttribute"));
	CHECK(StaticEnum<EMaterialAggregateAttributeType>()->GetPathName() == TEXT("/Script/MaterialBuild.EMaterialAggregateAttributeType"));
	CHECK(StaticEnum<EMaterialAttributePrecision>()->GetPathName() == TEXT("/Script/MaterialBuild.EMaterialAttributePrecision"));

	// Cooks leave aggregates out, so no cooked package imports a MaterialBuild type.
	CHECK(NewAggregate()->IsEditorOnly());
	CHECK_FALSE(UMaterialAggregate::StaticClass()->HasAnyClassFlags(CLASS_Optional));
}

TEST_CASE("MaterialBuild::MaterialAggregate::PostLoadClearsCycles", "[MaterialBuild][MaterialAggregate]")
{
	UMaterialAggregate* A = NewAggregate();
	UMaterialAggregate* B = NewAggregate();
	AddAggregateAttribute(*A, TEXT("ToB"), B);
	AddAggregateAttribute(*B, TEXT("ToA"), A);

	A->PostLoad();

	// Only the aggregate being loaded is fixed up.
	CHECK(A->Attributes[0].Aggregate == nullptr);
	CHECK(B->Attributes[0].Aggregate == A);
}

TEST_CASE("MaterialBuild::MaterialAggregate::PostEditChange", "[MaterialBuild][MaterialAggregate]")
{
	UMaterialAggregate* A = NewAggregate();
	UMaterialAggregate* B = NewAggregate();
	AddAggregateAttribute(*A, TEXT("ToB"), B);
	AddAggregateAttribute(*B, TEXT("ToA"), A);
	const FName AggregateMember = GET_MEMBER_NAME_CHECKED(FMaterialAggregateAttribute, Aggregate);
	const FName TypeMember = GET_MEMBER_NAME_CHECKED(FMaterialAggregateAttribute, Type);

	// Only value changes are handled.
	FPropertyChangedEvent InteractiveEdit = MakeAttributeEvent(AggregateMember, EPropertyChangeType::Interactive);
	A->PostEditChangeProperty(InteractiveEdit);
	CHECK(A->Attributes[0].Aggregate == B);

	// A cyclic reference is reset.
	FPropertyChangedEvent AggregateEdit = MakeAttributeEvent(AggregateMember, EPropertyChangeType::ValueSet);
	A->PostEditChangeProperty(AggregateEdit);
	CHECK(A->Attributes[0].Aggregate == nullptr);

	// A reference without a cycle is kept.
	UMaterialAggregate* Leaf = NewAggregate();
	A->Attributes[0].Aggregate = Leaf;
	A->PostEditChangeProperty(AggregateEdit);
	CHECK(A->Attributes[0].Aggregate == Leaf);

	// A type change drops the aggregate of attributes that aren't of aggregate type.
	FMaterialAggregateAttribute& Retyped = A->Attributes[0];
	Retyped.Type = EMaterialAggregateAttributeType::Float3;
	FPropertyChangedEvent TypeEdit = MakeAttributeEvent(TypeMember, EPropertyChangeType::ValueSet);
	A->PostEditChangeProperty(TypeEdit);
	CHECK(Retyped.Aggregate == nullptr);
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
