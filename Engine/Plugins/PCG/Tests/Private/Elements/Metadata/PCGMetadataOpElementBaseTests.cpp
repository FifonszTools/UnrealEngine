// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// =============================================================================
// PCG Metadata Op Element Base Tests
//
// Tests for FPCGMetadataElementBase / UPCGMetadataSettingsBase (PCGMetadataOpElementBase.cpp),
// exercised through the Attribute Maths Op node (UPCGMetadataMathsSettings), and through the
// Attribute String Op and Attribute Remap nodes where their declared output type matters.
//
// Covers the output attribute creation path shared by all metadata ops: writing on
// single-entry domains (@Data) must not grow the domain, and the output attribute reuse
// option must keep an existing compatible attribute instead of recreating it.
//
// Test summary:
//
// Single-entry domains:
//  - DataDomain::DynamicMesh:     Writing @Data on dynamic mesh data keeps one entry, also when chained
//  - DataDomain::Param:           Writing @Data on an attribute set keeps one entry
//  - DataDomain::Points:          Writing @Data on point data keeps one entry
//
// Output attribute reuse:
//  - ReuseOutput::Default:                  Existing output attribute is recreated with the operation result type
//  - ReuseOutput::Compatible:               Existing float output attribute is kept and receives the double result
//  - ReuseOutput::Incompatible:             Existing soft object path output attribute with reuse enabled is an error
//  - ReuseOutput::KeepsUnprocessedEntries:  Writing a single @Data result keeps the default and the other entries of the reused attribute
//  - ReuseOutput::ExtractorKeepsUnprocessedEntries:    Same through an extractor (Out.X) on an existing vector attribute
//  - ReuseOutput::ExtractorWithoutReuseWritesDefault:  Without reuse, writing through an extractor still updates the default
//  - ReuseOutput::EmptyInputKeepsDataDefault:          Nothing processed from an empty input keeps the default a @Data entry inherits
//  - ReuseOutput::EmptyOutputWritesDefault:            Without any output entry, the default is the result and is written
//  - Remap::QuatReuseString:                           A reused string output receives the declared quaternion, not the rotator used internally
//
// String op, Matches/Substring with the deprecated OutputTypeAsString:
//  - StringOp::OutputTypeAsString:          Results are written as "true"/"false" strings
//  - StringOp::OutputTypeAsStringReuseName: A reused FName attribute receives the result instead of keeping stale values
// =============================================================================

#include "TestHarness.h"

#include "PCGCommon.h"
#include "PCGContext.h"
#include "PCGData.h"
#include "PCGParamData.h"
#include "PCGTestsCommon.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGDynamicMeshData.h"
#include "Elements/Metadata/PCGAttributeRemap.h"
#include "Elements/Metadata/PCGMetadataMathsOpElement.h"
#include "Elements/Metadata/PCGMetadataOpElementBase.h"
#include "Elements/Metadata/PCGMetadataStringOpElement.h"
#include "Metadata/PCGMetadata.h"
#include "Metadata/PCGMetadataAttribute.h"
#include "Metadata/PCGMetadataAttributeTpl.h"
#include "Metadata/PCGMetadataDomain.h"

#include "UObject/SoftObjectPath.h"

class FPCGMetadataOpElementBaseTest : public PCGTests::FPCGSingleElementBaseTest<UPCGMetadataMathsSettings>
{
public:
	inline static const FName InputAttrName = TEXT("In");
	inline static const FName OutputAttrName = TEXT("Out");

	static constexpr double InputValue = 41.0;

	/** Unary op (single "In" pin) reading InName and writing OutName, both on the given domain. */
	void ConfigureUnaryOp(EPCGMetadataMathsOperation Op, FName InName, FName OutName, FName DomainName = NAME_None)
	{
		TypedSettings->Operation = Op;
		TypedSettings->InputSource1 = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(InName, DomainName);
		TypedSettings->OutputTarget.SetDomainName(DomainName);
		TypedSettings->OutputTarget.SetAttributeName(OutName);
	}

	void SetSingleInput(UPCGData* Data)
	{
		// Keep the settings entry, replace any previous input.
		InputData.TaggedData.SetNum(1);
		FPCGTaggedData& Tagged = InputData.TaggedData.Emplace_GetRef();
		Tagged.Data = Data;
		Tagged.Pin = PCGPinConstants::DefaultInputLabel;
	}

	template <typename T>
	static void CreateDataDomainAttribute(UPCGData* Data, FName AttrName, const T& Value)
	{
		FPCGMetadataDomain* DataDomain = Data->MutableMetadata()->GetMetadataDomain(PCGMetadataDomainID::Data);
		REQUIRE(DataDomain);

		const PCGMetadataEntryKey Key = DataDomain->AddEntry();
		// Default differs from the entry value, so a missing entry write can't be hidden by reading back the default.
		FPCGMetadataAttributeBase* Attr = DataDomain->CreateAttribute<T>(AttrName, PCG::Private::MetadataTraits<T>::ZeroValue(), /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		REQUIRE(Attr);
		Attr->SetValue<T>(Key, Value);
	}

	UPCGData* GetSingleOutput()
	{
		REQUIRE(Context->OutputData.TaggedData.Num() == 1);
		UPCGData* OutData = const_cast<UPCGData*>(Context->OutputData.TaggedData[0].Data.Get());
		REQUIRE(OutData);
		return OutData;
	}

	/** The Data domain must hold exactly one entry and the attribute must read the expected value on it. */
	template <typename T>
	static void ExpectSingleEntryDataDomain(const UPCGData* Data, FName AttrName, const T& Expected)
	{
		const FPCGMetadataDomain* DataDomain = Data->ConstMetadata()->GetConstMetadataDomain(PCGMetadataDomainID::Data);
		REQUIRE(DataDomain);
		CHECK(DataDomain->GetItemCountForChild() == 1);

		const FPCGMetadataAttributeBase* Attr = DataDomain->GetConstAttribute(AttrName);
		REQUIRE(Attr);
		CHECK(Attr->GetValueFromItemKey<T>(PCGFirstEntryKey) == Expected);
	}

	/** Attribute set with N entries, a double "In" attribute (value = InputValue + index) and an existing "Out" attribute of type T. */
	template <typename T>
	UPCGParamData* MakeParamWithExistingOutput(int32 NumEntries, const T& ExistingValue)
	{
		UPCGParamData* ParamData = NewObject<UPCGParamData>();
		FPCGMetadataAttributeBase* InAttr = ParamData->Metadata->CreateAttribute<double>(InputAttrName, 0.0, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		FPCGMetadataAttributeBase* OutAttr = ParamData->Metadata->CreateAttribute<T>(OutputAttrName, ExistingValue, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		REQUIRE(InAttr);
		REQUIRE(OutAttr);

		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			const PCGMetadataEntryKey Key = ParamData->Metadata->AddEntry();
			InAttr->SetValue<double>(Key, InputValue + Index);
			OutAttr->SetValue<T>(Key, ExistingValue);
		}

		return ParamData;
	}

	/** Increments a double @Data "In" into "Out.X", where "Out" is an existing vector on two entries and only the first one has its own value. Only the first entry is processed. */
	void SetupExtractorOutput(const FVector& ExistingDefault, const FVector& ExistingValue)
	{
		UPCGParamData* ParamData = NewObject<UPCGParamData>();
		CreateDataDomainAttribute<double>(ParamData, InputAttrName, InputValue);

		FPCGMetadataAttributeBase* ExistingAttr = ParamData->Metadata->CreateAttribute<FVector>(OutputAttrName, ExistingDefault, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		REQUIRE(ExistingAttr);
		ExistingAttr->SetValue<FVector>(ParamData->Metadata->AddEntry(), ExistingValue);
		ParamData->Metadata->AddEntry();

		ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
		TypedSettings->InputSource1 = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(InputAttrName, PCGDataConstants::DataDomainName);
		TypedSettings->OutputTarget.Update(TEXT("Out.X"));
		SetSingleInput(ParamData);
	}

	/** Attribute set whose Elements domain has no entry, so its double "In" attribute only holds its default (InputValue). */
	static UPCGParamData* MakeParamWithEmptyInput()
	{
		UPCGParamData* ParamData = NewObject<UPCGParamData>();
		REQUIRE(ParamData->Metadata->CreateAttribute<double>(InputAttrName, InputValue, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false));
		return ParamData;
	}
};

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::DataDomain::DynamicMesh", "[PCG][MetadataOpBase][DataDomain]")
{
	UPCGDynamicMeshData* MeshData = NewObject<UPCGDynamicMeshData>();
	CreateDataDomainAttribute<double>(MeshData, InputAttrName, InputValue);

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName, PCGDataConstants::DataDomainName);
	SetSingleInput(MeshData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	UPCGData* FirstOutput = GetSingleOutput();
	ExpectSingleEntryDataDomain<double>(FirstOutput, OutputAttrName, InputValue + 1.0);

	// Chain a second op on the duplicated data: the child domain must not grow either.
	const FName SecondOutputAttrName = TEXT("Out2");
	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, OutputAttrName, SecondOutputAttrName, PCGDataConstants::DataDomainName);
	SetSingleInput(FirstOutput);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const UPCGData* SecondOutput = GetSingleOutput();
	ExpectSingleEntryDataDomain<double>(SecondOutput, SecondOutputAttrName, InputValue + 2.0);
	ExpectSingleEntryDataDomain<double>(SecondOutput, OutputAttrName, InputValue + 1.0);
	ExpectSingleEntryDataDomain<double>(SecondOutput, InputAttrName, InputValue);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::DataDomain::Param", "[PCG][MetadataOpBase][DataDomain]")
{
	UPCGParamData* ParamData = NewObject<UPCGParamData>();
	CreateDataDomainAttribute<double>(ParamData, InputAttrName, InputValue);

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName, PCGDataConstants::DataDomainName);
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	ExpectSingleEntryDataDomain<double>(GetSingleOutput(), OutputAttrName, InputValue + 1.0);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::DataDomain::Points", "[PCG][MetadataOpBase][DataDomain]")
{
	UPCGBasePointData* PointData = CreatePointData();
	PointData->SetNumPoints(3);
	CreateDataDomainAttribute<double>(PointData, InputAttrName, InputValue);

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName, PCGDataConstants::DataDomainName);
	SetSingleInput(PointData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	ExpectSingleEntryDataDomain<double>(GetSingleOutput(), OutputAttrName, InputValue + 1.0);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::Default", "[PCG][MetadataOpBase][ReuseOutput]")
{
	constexpr int32 NumEntries = 3;
	UPCGParamData* ParamData = MakeParamWithExistingOutput<float>(NumEntries, -1.0f);

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const UPCGData* OutData = GetSingleOutput();
	const FPCGMetadataAttributeBase* OutAttr = OutData->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);

	// Inc on a double input produces a double, the pre-existing float attribute is replaced.
	CHECK(OutAttr->GetTypeId() == PCG::Private::MetadataTypes<double>::Id);
	for (int32 Index = 0; Index < NumEntries; ++Index)
	{
		CHECK(OutAttr->GetValueFromItemKey<double>(Index) == InputValue + Index + 1.0);
	}
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::Compatible", "[PCG][MetadataOpBase][ReuseOutput]")
{
	constexpr int32 NumEntries = 3;
	UPCGParamData* ParamData = MakeParamWithExistingOutput<float>(NumEntries, -1.0f);

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	TypedSettings->bReuseExistingOutputAttribute = true;
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const UPCGData* OutData = GetSingleOutput();
	const FPCGMetadataAttributeBase* OutAttr = OutData->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);

	// The float attribute is kept and the double result is converted into it.
	CHECK(OutAttr->GetTypeId() == PCG::Private::MetadataTypes<float>::Id);
	CHECK(OutAttr->GetValueFromItemKey<float>(PCGInvalidEntryKey) == -1.0f);
	for (int32 Index = 0; Index < NumEntries; ++Index)
	{
		CHECK(OutAttr->GetValueFromItemKey<float>(Index) == static_cast<float>(InputValue + Index + 1.0));
	}
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::Incompatible", "[PCG][MetadataOpBase][ReuseOutput][Errors]")
{
	// A double cannot be broadcast to, nor construct, a soft object path.
	UPCGParamData* ParamData = MakeParamWithExistingOutput<FSoftObjectPath>(/*NumEntries=*/3, FSoftObjectPath());

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	TypedSettings->bReuseExistingOutputAttribute = true;
	SetSingleInput(ParamData);

	{
		FSuppressErrorsScope SuppressErrors(*this);
		ExecuteElement();
	}

	CHECK(NumErrors > 0);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::KeepsUnprocessedEntries", "[PCG][MetadataOpBase][ReuseOutput]")
{
	constexpr double ExistingDefault = -1.0;
	constexpr double ExistingValue = 7.0;

	UPCGParamData* ParamData = NewObject<UPCGParamData>();
	CreateDataDomainAttribute<double>(ParamData, InputAttrName, InputValue);

	FPCGMetadataAttributeBase* ExistingAttr = ParamData->Metadata->CreateAttribute<double>(OutputAttrName, ExistingDefault, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
	REQUIRE(ExistingAttr);
	const PCGMetadataEntryKey ProcessedKey = ParamData->Metadata->AddEntry();
	const PCGMetadataEntryKey UnsetKey = ParamData->Metadata->AddEntry();
	const PCGMetadataEntryKey ExplicitValueKey = ParamData->Metadata->AddEntry();
	ExistingAttr->SetValue<double>(ProcessedKey, ExistingValue);
	ExistingAttr->SetValue<double>(ExplicitValueKey, ExistingValue);

	// The input is the single @Data entry, so only the first entry of the output attribute is processed.
	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	TypedSettings->InputSource1 = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(InputAttrName, PCGDataConstants::DataDomainName);
	TypedSettings->bReuseExistingOutputAttribute = true;
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetSingleOutput()->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);
	CHECK(OutAttr->GetValueFromItemKey<double>(ProcessedKey) == InputValue + 1.0);
	CHECK(OutAttr->GetValueFromItemKey<double>(PCGInvalidEntryKey) == ExistingDefault);
	CHECK(OutAttr->GetValueFromItemKey<double>(UnsetKey) == ExistingDefault);
	CHECK(OutAttr->GetValueFromItemKey<double>(ExplicitValueKey) == ExistingValue);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::ExtractorKeepsUnprocessedEntries", "[PCG][MetadataOpBase][ReuseOutput]")
{
	const FVector ExistingDefault(-1.0, -2.0, -3.0);
	const FVector ExistingValue(7.0, 8.0, 9.0);
	SetupExtractorOutput(ExistingDefault, ExistingValue);
	TypedSettings->bReuseExistingOutputAttribute = true;

	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetSingleOutput()->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGFirstEntryKey) == FVector(InputValue + 1.0, ExistingValue.Y, ExistingValue.Z));
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGInvalidEntryKey) == ExistingDefault);
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGFirstEntryKey + 1) == ExistingDefault);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::ExtractorWithoutReuseWritesDefault", "[PCG][MetadataOpBase][ReuseOutput]")
{
	const FVector ExistingDefault(-1.0, -2.0, -3.0);
	const FVector ExistingValue(7.0, 8.0, 9.0);
	SetupExtractorOutput(ExistingDefault, ExistingValue);

	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetSingleOutput()->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);

	// The operation on the input default (zero) is written into the existing default, as before the reuse option existed.
	const FVector WrittenDefault(1.0, ExistingDefault.Y, ExistingDefault.Z);
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGFirstEntryKey) == FVector(InputValue + 1.0, ExistingValue.Y, ExistingValue.Z));
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGInvalidEntryKey) == WrittenDefault);
	CHECK(OutAttr->GetValueFromItemKey<FVector>(PCGFirstEntryKey + 1) == WrittenDefault);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::EmptyInputKeepsDataDefault", "[PCG][MetadataOpBase][ReuseOutput]")
{
	constexpr double ExistingDefault = -1.0;

	// Nothing is processed, but the @Data entry inherits the default of the reused attribute.
	UPCGParamData* ParamData = MakeParamWithEmptyInput();
	FPCGMetadataDomain* DataDomain = ParamData->MutableMetadata()->GetMetadataDomain(PCGMetadataDomainID::Data);
	REQUIRE(DataDomain);
	REQUIRE(DataDomain->CreateAttribute<double>(OutputAttrName, ExistingDefault, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false));
	DataDomain->AddEntry();

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	TypedSettings->OutputTarget.SetDomainName(PCGDataConstants::DataDomainName);
	TypedSettings->bReuseExistingOutputAttribute = true;
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataDomain* OutDataDomain = GetSingleOutput()->ConstMetadata()->GetConstMetadataDomain(PCGMetadataDomainID::Data);
	REQUIRE(OutDataDomain);
	const FPCGMetadataAttributeBase* OutAttr = OutDataDomain->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);
	CHECK(OutAttr->GetValueFromItemKey<double>(PCGInvalidEntryKey) == ExistingDefault);
	CHECK(OutAttr->GetValueFromItemKey<double>(PCGFirstEntryKey) == ExistingDefault);
}

TEST_CASE_METHOD(FPCGMetadataOpElementBaseTest, "PCG::MetadataOpBase::ReuseOutput::EmptyOutputWritesDefault", "[PCG][MetadataOpBase][ReuseOutput]")
{
	// Without any entry to preserve, the operation on the input default is the only result, so it is written even on a reused attribute.
	UPCGParamData* ParamData = MakeParamWithEmptyInput();
	REQUIRE(ParamData->Metadata->CreateAttribute<double>(OutputAttrName, -1.0, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false));

	ConfigureUnaryOp(EPCGMetadataMathsOperation::Inc, InputAttrName, OutputAttrName);
	TypedSettings->bReuseExistingOutputAttribute = true;
	SetSingleInput(ParamData);
	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetSingleOutput()->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);
	CHECK(OutAttr->GetValueFromItemKey<double>(PCGInvalidEntryKey) == InputValue + 1.0);
}

class FPCGAttributeRemapOutputTest : public PCGTests::FPCGSingleElementBaseTest<UPCGAttributeRemapSettings>
{
public:
	inline static const FName InputAttrName = TEXT("In");
	inline static const FName OutputAttrName = TEXT("Out");
};

TEST_CASE_METHOD(FPCGAttributeRemapOutputTest, "PCG::MetadataOpBase::Remap::QuatReuseString", "[PCG][MetadataOpBase][Remap][ReuseOutput]")
{
	// Quaternions are remapped as rotators, but a reused string output must receive the declared quaternion. The default ranges are the identity.
	const FQuat InputQuat = FRotator(10.0, 20.0, 30.0).Quaternion();

	UPCGParamData* ParamData = NewObject<UPCGParamData>();
	FPCGMetadataAttributeBase* InAttr = ParamData->Metadata->CreateAttribute<FQuat>(InputAttrName, FQuat::Identity, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
	FPCGMetadataAttributeBase* ExistingAttr = ParamData->Metadata->CreateAttribute<FString>(OutputAttrName, FString(), /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
	REQUIRE(InAttr);
	REQUIRE(ExistingAttr);
	const PCGMetadataEntryKey Key = ParamData->Metadata->AddEntry();
	InAttr->SetValue<FQuat>(Key, InputQuat);
	ExistingAttr->SetValue<FString>(Key, TEXT("Stale"));

	TypedSettings->InputSource = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(InputAttrName);
	TypedSettings->OutputTarget.SetAttributeName(OutputAttrName);
	TypedSettings->bReuseExistingOutputAttribute = true;

	FPCGTaggedData& Tagged = InputData.TaggedData.Emplace_GetRef();
	Tagged.Data = ParamData;
	Tagged.Pin = PCGPinConstants::DefaultInputLabel;

	ExecuteElement();

	CHECK(NumErrors == 0);
	REQUIRE(Context->OutputData.TaggedData.Num() == 1);
	const FPCGMetadataAttributeBase* OutAttr = Context->OutputData.TaggedData[0].Data->ConstMetadata()->GetConstAttribute(OutputAttrName);
	REQUIRE(OutAttr);
	REQUIRE(OutAttr->GetTypeId() == PCG::Private::MetadataTypes<FString>::Id);

	FQuat OutputQuat;
	REQUIRE(OutputQuat.InitFromString(OutAttr->GetValueFromItemKey<FString>(Key)));
	CHECK(OutputQuat.Equals(InputQuat, UE_KINDA_SMALL_NUMBER));
}

class FPCGMetadataStringOpOutputTest : public PCGTests::FPCGSingleElementBaseTest<UPCGMetadataStringOpSettings>
{
public:
	inline static const FName FirstAttrName = TEXT("A");
	inline static const FName SecondAttrName = TEXT("B");
	inline static const FName OutputAttrName = TEXT("Out");

	/** Matches A against B with the deprecated string output, on an attribute set where the first entry matches and the second does not. */
	UPCGParamData* SetupMatchesAsString()
	{
		UPCGParamData* ParamData = NewObject<UPCGParamData>();
		FPCGMetadataAttributeBase* FirstAttr = ParamData->Metadata->CreateAttribute<FString>(FirstAttrName, FString(), /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		FPCGMetadataAttributeBase* SecondAttr = ParamData->Metadata->CreateAttribute<FString>(SecondAttrName, FString(), /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
		REQUIRE(FirstAttr);
		REQUIRE(SecondAttr);

		const PCGMetadataEntryKey MatchingKey = ParamData->Metadata->AddEntry();
		const PCGMetadataEntryKey NotMatchingKey = ParamData->Metadata->AddEntry();
		FirstAttr->SetValue<FString>(MatchingKey, TEXT("Foo"));
		SecondAttr->SetValue<FString>(MatchingKey, TEXT("Foo"));
		FirstAttr->SetValue<FString>(NotMatchingKey, TEXT("Foo"));
		SecondAttr->SetValue<FString>(NotMatchingKey, TEXT("Bar"));

		TypedSettings->Operation = EPCGMetadataStringOperation::Matches;
		TypedSettings->OutputTypeAsString = true;
		TypedSettings->InputSource1 = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(FirstAttrName);
		TypedSettings->InputSource2 = FPCGAttributePropertySelector::CreateAttributeSelector<FPCGAttributePropertyInputSelector>(SecondAttrName);
		TypedSettings->OutputTarget.SetAttributeName(OutputAttrName);

		for (const FName PinLabel : {PCGMetadataSettingsBaseConstants::DoubleInputFirstLabel, PCGMetadataSettingsBaseConstants::DoubleInputSecondLabel})
		{
			FPCGTaggedData& Tagged = InputData.TaggedData.Emplace_GetRef();
			Tagged.Data = ParamData;
			Tagged.Pin = PinLabel;
		}

		return ParamData;
	}

	const FPCGMetadataAttributeBase* GetOutputAttribute() const
	{
		REQUIRE(Context->OutputData.TaggedData.Num() == 1);
		const UPCGData* OutData = Context->OutputData.TaggedData[0].Data;
		REQUIRE(OutData);
		const FPCGMetadataAttributeBase* Attr = OutData->ConstMetadata()->GetConstAttribute(OutputAttrName);
		REQUIRE(Attr);
		return Attr;
	}
};

TEST_CASE_METHOD(FPCGMetadataStringOpOutputTest, "PCG::MetadataOpBase::StringOp::OutputTypeAsString", "[PCG][MetadataOpBase][StringOp]")
{
	SetupMatchesAsString();

	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetOutputAttribute();
	REQUIRE(OutAttr->GetTypeId() == PCG::Private::MetadataTypes<FString>::Id);
	CHECK(OutAttr->GetValueFromItemKey<FString>(PCGFirstEntryKey) == TEXT("true"));
	CHECK(OutAttr->GetValueFromItemKey<FString>(PCGFirstEntryKey + 1) == TEXT("false"));
}

TEST_CASE_METHOD(FPCGMetadataStringOpOutputTest, "PCG::MetadataOpBase::StringOp::OutputTypeAsStringReuseName", "[PCG][MetadataOpBase][StringOp][ReuseOutput]")
{
	// The declared output is a string, which converts to an existing FName attribute, but a bool result would not.
	UPCGParamData* ParamData = SetupMatchesAsString();
	FPCGMetadataAttributeBase* ExistingAttr = ParamData->Metadata->CreateAttribute<FName>(OutputAttrName, NAME_None, /*bAllowsInterpolation=*/false, /*bOverrideParent=*/false);
	REQUIRE(ExistingAttr);
	const FName StaleValue = TEXT("Stale");
	ExistingAttr->SetValue<FName>(PCGFirstEntryKey, StaleValue);
	ExistingAttr->SetValue<FName>(PCGFirstEntryKey + 1, StaleValue);
	TypedSettings->bReuseExistingOutputAttribute = true;

	ExecuteElement();

	CHECK(NumErrors == 0);
	const FPCGMetadataAttributeBase* OutAttr = GetOutputAttribute();
	REQUIRE(OutAttr->GetTypeId() == PCG::Private::MetadataTypes<FName>::Id);
	CHECK(OutAttr->GetValueFromItemKey<FName>(PCGFirstEntryKey) == FName(TEXT("true")));
	CHECK(OutAttr->GetValueFromItemKey<FName>(PCGFirstEntryKey + 1) == FName(TEXT("false")));
}
