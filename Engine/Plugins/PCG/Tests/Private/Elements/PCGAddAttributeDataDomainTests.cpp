// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// =============================================================================
// PCG Add Attribute Data Domain Tests
//
// Tests for UPCGAddAttributeSettings (PCGCreateAttribute.cpp) writing on the single-entry @Data domain
// of spatial data (dynamic mesh), through both the constant path and the copy-from-attribute-set path.
// The domain must keep exactly one entry after the write.
//
// Test summary:
//
//  - Constant::DynamicMesh:   Adding a constant attribute on @Data keeps one entry, value is readable
//  - Copy::DynamicMesh:       Copying an attribute set value onto @Data keeps one entry, value is readable
// =============================================================================

#include "TestHarness.h"

#include "PCGCommon.h"
#include "PCGContext.h"
#include "PCGData.h"
#include "PCGParamData.h"
#include "PCGTestsCommon.h"
#include "Data/PCGDynamicMeshData.h"
#include "Elements/PCGCreateAttribute.h"
#include "Metadata/PCGMetadata.h"
#include "Metadata/PCGMetadataAttribute.h"
#include "Metadata/PCGMetadataAttributeTpl.h"
#include "Metadata/PCGMetadataDomain.h"

class FPCGAddAttributeDataDomainTest : public PCGTests::FPCGSingleElementBaseTest<UPCGAddAttributeSettings>
{
public:
	inline static const FName AttributesPinLabel = TEXT("Attributes");
	inline static const FName SourceAttrName = TEXT("Source");
	inline static const FName OutputAttrName = TEXT("Out");
	static constexpr double Value = 12.5;

	void AddInput(UPCGData* Data, FName Pin)
	{
		FPCGTaggedData& Tagged = InputData.TaggedData.Emplace_GetRef();
		Tagged.Data = Data;
		Tagged.Pin = Pin;
	}

	static void ExpectSingleEntryDataDomain(const UPCGData* Data, FName AttrName, double Expected)
	{
		const FPCGMetadataDomain* DataDomain = Data->ConstMetadata()->GetConstMetadataDomain(PCGMetadataDomainID::Data);
		REQUIRE(DataDomain);
		CHECK(DataDomain->GetItemCountForChild() == 1);

		const FPCGMetadataAttributeBase* Attr = DataDomain->GetConstAttribute(AttrName);
		REQUIRE(Attr);
		CHECK(Attr->GetValueFromItemKey<double>(PCGFirstEntryKey) == Expected);
	}

	const UPCGData* GetSingleOutput()
	{
		REQUIRE(Context->OutputData.TaggedData.Num() == 1);
		const UPCGData* OutData = Context->OutputData.TaggedData[0].Data;
		REQUIRE(OutData);
		return OutData;
	}
};

TEST_CASE_METHOD(FPCGAddAttributeDataDomainTest, "PCG::AddAttribute::DataDomain::Constant::DynamicMesh", "[PCG][AddAttribute][DataDomain]")
{
	TypedSettings->OutputTarget.Update(TEXT("@Data.Out"));
	TypedSettings->AttributeTypes.Type = EPCGMetadataTypes::Double;
	TypedSettings->AttributeTypes.DoubleValue = Value;

	AddInput(NewObject<UPCGDynamicMeshData>(), PCGPinConstants::DefaultInputLabel);
	ExecuteElement();

	CHECK(NumErrors == 0);
	ExpectSingleEntryDataDomain(GetSingleOutput(), OutputAttrName, Value);
}

TEST_CASE_METHOD(FPCGAddAttributeDataDomainTest, "PCG::AddAttribute::DataDomain::Copy::DynamicMesh", "[PCG][AddAttribute][DataDomain]")
{
	UPCGParamData* SourceParam = NewObject<UPCGParamData>();
	const PCGMetadataEntryKey Key = SourceParam->Metadata->AddEntry();
	FPCGMetadataAttributeBase* SourceAttr = SourceParam->Metadata->CreateAttribute<double>(SourceAttrName, 0.0, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
	REQUIRE(SourceAttr);
	SourceAttr->SetValue<double>(Key, Value);

	TypedSettings->InputSource.Update(TEXT("Source"));
	TypedSettings->OutputTarget.Update(TEXT("@Data.Out"));

	AddInput(NewObject<UPCGDynamicMeshData>(), PCGPinConstants::DefaultInputLabel);
	AddInput(SourceParam, AttributesPinLabel);
	ExecuteElement();

	CHECK(NumErrors == 0);
	ExpectSingleEntryDataDomain(GetSingleOutput(), OutputAttrName, Value);
}
