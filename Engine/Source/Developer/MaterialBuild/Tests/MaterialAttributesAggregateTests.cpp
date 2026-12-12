// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS && WITH_EDITOR

#include "Materials/MaterialAggregate.h"
#include "Materials/MaterialAttributeDefinitions.h"
#include "Materials/MaterialAttributesAggregate.h"
#include "Materials/MaterialProperty.h"
#include "TestHarness.h"

namespace UE::MaterialBuild::Tests
{

// The MaterialAttributes aggregate is built from MaterialBuild's attribute definitions alone: the standard properties in
// translation order, then one attribute per custom output, which the definitions register without Engine.
TEST_CASE("MaterialBuild::MaterialAttributesAggregate::BuiltWithoutEngine", "[MaterialBuild][MaterialAttributesAggregate]")
{
	const TConstArrayView<EMaterialProperty> Properties = MaterialAttributesAggregate::GetMaterialProperties();
	REQUIRE(Properties.Num() > 0);

	// Normal comes first: other inputs read it back from the attributes.
	CHECK(Properties[0] == MP_Normal);

	const UMaterialAggregate* Aggregate = MaterialAttributesAggregate::Get();
	REQUIRE(Aggregate != nullptr);
	CHECK(MaterialAttributesAggregate::Get() == Aggregate);

	TArray<FMaterialCustomOutputAttributeDefinition> CustomAttributes;
	FMaterialAttributeDefinitions::GetCustomAttributeList(CustomAttributes);
	CHECK(Aggregate->Attributes.Num() == Properties.Num() + CustomAttributes.Num());

	// Every standard property maps to its index and back, and its attribute carries the definition's name and type.
	for (int32 Index = 0; Index < Properties.Num(); ++Index)
	{
		const EMaterialProperty Property = Properties[Index];
		CHECK(MaterialAttributesAggregate::MaterialPropertyToAttributeIndex(Property) == Index);
		CHECK(MaterialAttributesAggregate::AttributeIndexToMaterialProperty(Index) == Property);
		CHECK(MaterialAttributesAggregate::IsPropertyEnabled(Property));

		const FMaterialAggregateAttribute* Attribute = MaterialAttributesAggregate::GetAttribute(Property);
		REQUIRE(Attribute != nullptr);
		CHECK(Attribute == &Aggregate->Attributes[Index]);
		CHECK(Attribute->Name == FName(FMaterialAttributeDefinitions::GetAttributeName(Property)));

		// ShadingModel defaults to Lit (1) rather than the definition's Unlit (0); every other default comes from the definitions.
		const FVector4f ExpectedDefault = (Property == MP_ShadingModel) ? FVector4f(1.0f, 0.0f, 0.0f, 0.0f) : FMaterialAttributeDefinitions::GetDefaultValue(Property);
		CHECK(Attribute->DefaultValue == ExpectedDefault);
	}

	const FMaterialAggregateAttribute* BaseColor = MaterialAttributesAggregate::GetAttribute(MP_BaseColor);
	REQUIRE(BaseColor != nullptr);
	CHECK(BaseColor->Name == FName(TEXT("BaseColor")));
	CHECK(BaseColor->Type == EMaterialAggregateAttributeType::Float3);
	CHECK(UE::MaterialAggregate::ToMaterialValueType(*BaseColor) == MCT_Float3);

	// The custom outputs follow the standard properties, all as the synthetic MP_CustomOutput property.
	for (int32 CustomIndex = 0; CustomIndex < CustomAttributes.Num(); ++CustomIndex)
	{
		const int32 Index = Properties.Num() + CustomIndex;
		CHECK(MaterialAttributesAggregate::AttributeIndexToMaterialProperty(Index) == MP_CustomOutput);
		CHECK(Aggregate->Attributes[Index].Name == FName(*CustomAttributes[CustomIndex].AttributeName));
		CHECK(UE::MaterialAggregate::FindAttributeIndexByName(*Aggregate, Aggregate->Attributes[Index].Name) == Index);
	}

	CHECK(UE::MaterialAggregate::FindAttributeIndexByName(*Aggregate, FName(TEXT("NoSuchAttribute"))) == INDEX_NONE);
	CHECK_FALSE(MaterialAttributesAggregate::IsPropertyEnabled(MP_MaterialAttributes));
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && WITH_EDITOR
