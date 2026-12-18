// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Tests/EntityMetaDataRecordValidations.h"
#include "MetaData/Tests/MeshComponentMetaDataRecordValidations.h"
#include "MeshEntityComponent.h"
#include "Misc/ScopeExit.h"

/**
 * The mapping from a mesh component's composed payload onto FEntityMetaDataMeshComponentValues is registered and has no drift, and a mapping's
 * validation reports drift: a source the class does not have, and a destination field neither mapped nor excluded. What the mapping
 * fills from a resolved record is checked against loading by SceneGraph.EditorWorkflows.EntityMetaData.VisualizationRecord.* and Visualization.MatchesLoading.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPayloadMappingTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".PayloadMapping", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPayloadMappingTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const Rules::FPayloadMapping* Mapping = Rules::FindPayloadMapping(Rules::GetMeshVisualizationMappingName());
	UTEST_NOT_NULL("The mesh component visualization mapping is registered", Mapping);
	TMap<FName, TArray<FString>> ErrorsByValidation;
	Rules::RunRecordValidations(ErrorsByValidation);
	TestTrue(TEXT("The mesh component's record rules registered their validation"), ErrorsByValidation.Contains(Rules::GetMeshComponentRecordValidationName()));
	TestTrue(TEXT("The mesh component visualization mapping's validation is registered under the mapping's name"), ErrorsByValidation.Contains(Rules::GetMeshVisualizationMappingName()));

	TArray<FString> Errors;
	Mapping->Validate(Errors);
	for (const FString& Error : Errors)
	{
		AddError(FString::Printf(TEXT("%s: %s"), *Rules::GetMeshVisualizationMappingName().ToString(), *Error));
	}

	// Drift is reported: a destination field with no same-named source on the class (MeshAsset, which the mesh mapping excludes, left
	// unexcluded here).
	Rules::FPayloadMapping Drifted;
	Drifted.Name = TEXT("PayloadMappingTest.Drifted");
	Drifted.GetSourceClass = []() -> const UClass* { return verse::mesh_component::StaticClass(); };
	Drifted.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataMeshComponentValues::StaticStruct(); };
	TArray<FString> DriftErrors;
	Drifted.Validate(DriftErrors);
	for (const FString& Error : DriftErrors)
	{
		AddInfo(FString::Printf(TEXT("Expected drift error: %s"), *Error));
	}
	TestTrue("A source the class does not have is reported, naming the class", DriftErrors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("has no property of that name")) && Error.Contains(verse::mesh_component::StaticClass()->GetName()); }));
	TestTrue("A destination field with no source is reported", DriftErrors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("MeshAsset has no source")); }));

	return true;
}

/**
 * Whether a mapping is usable is decided again once the generated structs are dropped (as after a rebuild that replaces the mapping's source
 * class). The test mapping PayloadMappingTest.Switchable is usable while its source class (UEntityMetaDataTestMappingSource) has the field
 * the mapping copies; once the source class is switched to UEntityMetaDataTestMappingSourceWithoutField and the generated structs are dropped,
 * the mapping is not usable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataUsableMappingsFollowRebuildsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".UsableMappingsFollowRebuilds", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataUsableMappingsFollowRebuildsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedUtils;

	RegisterSwitchableMapping();
	GetSwitchableSource() = UEntityMetaDataTestMappingSource::StaticClass();
	ON_SCOPE_EXIT
	{
		GetSwitchableSource() = nullptr;
		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
	};
	// Decided again from here, whatever an earlier run left. Not usable later on: reported once per session, as an Error
	AddExpectedError(TEXT("Payload mapping 'PayloadMappingTest.Switchable' does not fit"), EAutomationExpectedErrorFlags::Contains, -1);
	UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
	TestTrue(TEXT("The mapping fits its source class"), UE::EntityMetaData::Rules::IsPayloadMappingUsable(SwitchableMappingName));

	GetSwitchableSource() = UEntityMetaDataTestMappingSourceWithoutField::StaticClass();
	UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
	TestFalse(TEXT("With a source class that lost the copied field, the mapping is not usable once the generated structs were dropped"), UE::EntityMetaData::Rules::IsPayloadMappingUsable(SwitchableMappingName));
	return true;
}

namespace UE::EntityMetaData::Tests::PayloadMapping
{

/** A mapping from UEntityMetaDataTestMappingWideSource onto InDestination, every field a plain copy of the same-named source. */
static UE::EntityMetaData::Rules::FPayloadMapping MakeWideMapping(const TCHAR* InName, const UScriptStruct* InDestination)
{
	UE::EntityMetaData::Rules::FPayloadMapping Mapping;
	Mapping.Name = InName;
	Mapping.GetSourceClass = []() -> const UClass* { return UEntityMetaDataTestMappingWideSource::StaticClass(); };
	Mapping.GetDestinationStruct = [InDestination]() -> const UScriptStruct* { return InDestination; };
	return Mapping;
}

static bool HasErrorWith(const TArray<FString>& InErrors, const TCHAR* InA, const TCHAR* InB)
{
	return InErrors.ContainsByPredicate([InA, InB](const FString& Error) { return Error.Contains(InA) && Error.Contains(InB); });
}

} // namespace UE::EntityMetaData::Tests::PayloadMapping

/**
 * FPayloadMapping::ApplyTo reports the fields it leaves at their seed (FPayloadMappingApplyResult). 3 cases, with a payload holding an
 * int64 Count and a double Amount applied onto a destination holding an int32 Count and a float Amount:
 *   - Count 2^40, out of the int32 range: Count is not written (a plain copy would wrap) and its source is listed; Amount is copied;
 *   - a payload with no Count field: the source Count is listed, Count keeps its seed, Amount is copied;
 *   - a destination that is not the mapping's struct: nothing is applied (an error).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMappingApplyFieldFailuresTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".MappingApply.FieldFailures", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataMappingApplyFieldFailuresTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PayloadMapping;

	const Rules::FPayloadMapping Mapping = MakeWideMapping(TEXT("PayloadMappingTest.Wide"), FEntityMetaDataTestMappingNarrowDestination::StaticStruct());

	// A number out of range
	FEntityMetaDataTestMappingWidePayload Wide;
	Wide.Count = int64(1) << 40;
	Wide.Amount = 2.5;
	FEntityMetaDataTestMappingNarrowDestination Narrow;
	Narrow.Count = 7;
	Narrow.Amount = 1.0f;
	const Rules::FPayloadMappingApplyResult OutOfRange = Mapping.ApplyTo(*FEntityMetaDataTestMappingWidePayload::StaticStruct(), &Wide, Narrow);
	TestFalse(TEXT("Out of range: applied"), OutOfRange.bNotApplied);
	TestTrue(TEXT("Out of range: the count is listed"), OutOfRange.FailedSources == TArray<FName>({ FName(TEXT("Count")) }));
	TestEqual(TEXT("Out of range: the count keeps its seed"), Narrow.Count, 7);
	TestEqual(TEXT("Out of range: the amount is copied"), Narrow.Amount, 2.5f);
	TestEqual(TEXT("Out of range: one field filled"), OutOfRange.NumFilled, 1);

	// In range: everything copied, nothing listed
	Wide.Count = 12;
	const Rules::FPayloadMappingApplyResult InRange = Mapping.ApplyTo(*FEntityMetaDataTestMappingWidePayload::StaticStruct(), &Wide, Narrow);
	TestTrue(TEXT("In range: nothing listed"), InRange.FailedSources.IsEmpty());
	TestEqual(TEXT("In range: the count is copied"), Narrow.Count, 12);

	// A source the payload lacks
	FEntityMetaDataTestMappingDestination AmountOnly;
	AmountOnly.Amount = 4.0f;
	Narrow.Count = 7;
	const Rules::FPayloadMappingApplyResult Missing = Mapping.ApplyTo(*FEntityMetaDataTestMappingDestination::StaticStruct(), &AmountOnly, Narrow);
	TestTrue(TEXT("Missing source: the count is listed"), Missing.FailedSources == TArray<FName>({ FName(TEXT("Count")) }));
	TestEqual(TEXT("Missing source: the count keeps its seed"), Narrow.Count, 7);
	TestEqual(TEXT("Missing source: the amount is copied"), Narrow.Amount, 4.0f);

	// A destination that is not the mapping's struct
	AddExpectedError(TEXT("fills EntityMetaDataTestMappingNarrowDestination, not EntityMetaDataTestMappingDestination"), EAutomationExpectedErrorFlags::Contains, 1);
	FEntityMetaDataTestMappingDestination Other;
	const Rules::FPayloadMappingApplyResult Mismatch = Mapping.ApplyTo(*FEntityMetaDataTestMappingWidePayload::StaticStruct(), &Wide, Other);
	TestTrue(TEXT("Another destination: nothing applied"), Mismatch.bNotApplied);
	TestEqual(TEXT("Another destination: untouched"), Other.Amount, 0.0f);
	return true;
}

/**
 * A payload mapping copies an enum held as a TEnumAsByte into a TEnumAsByte of another enum by value: the value is written only if the
 * destination enum has it. Both fields are byte properties (FByteProperty), which FProperty::SameType alone takes for the same type. With a
 * payload holding Mode as an EEntityMetaDataTestByteEnumA (First 0, Second 1, Third 2) and a destination holding Mode as an
 * EEntityMetaDataTestByteEnumB (First 0, Second 1, its _MAX 2):
 *   - Third (2), which EEntityMetaDataTestByteEnumB lacks (2 is its _MAX): not written, the destination keeps its seed and Mode is listed;
 *   - Second (1), which both enums have: written as EEntityMetaDataTestByteEnumB's Second (1);
 *   - into a destination of the same enum (the payload struct itself): Third (2) is copied as is.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMappingApplyByteEnumsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".MappingApply.ByteEnums", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataMappingApplyByteEnumsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PayloadMapping;

	const Rules::FPayloadMapping Mapping = MakeWideMapping(TEXT("PayloadMappingTest.ByteEnums"), FEntityMetaDataTestMappingByteEnumDestination::StaticStruct());

	// A value the destination enum lacks
	FEntityMetaDataTestMappingByteEnumPayload Payload;
	Payload.Mode = EntityMetaDataTestByteA_Third;
	FEntityMetaDataTestMappingByteEnumDestination Destination;
	Destination.Mode = EntityMetaDataTestByteB_First;
	const Rules::FPayloadMappingApplyResult Lacking = Mapping.ApplyTo(*FEntityMetaDataTestMappingByteEnumPayload::StaticStruct(), &Payload, Destination);
	TestFalse(TEXT("A value the destination enum lacks: applied"), Lacking.bNotApplied);
	TestTrue(TEXT("A value the destination enum lacks: Mode is listed"), Lacking.FailedSources == TArray<FName>({ FName(TEXT("Mode")) }));
	TestEqual(TEXT("A value the destination enum lacks: Mode keeps its seed"), int32(Destination.Mode.GetValue()), int32(EntityMetaDataTestByteB_First));
	TestEqual(TEXT("A value the destination enum lacks: nothing filled"), Lacking.NumFilled, 0);

	// A value both enums have
	Payload.Mode = EntityMetaDataTestByteA_Second;
	const Rules::FPayloadMappingApplyResult Shared = Mapping.ApplyTo(*FEntityMetaDataTestMappingByteEnumPayload::StaticStruct(), &Payload, Destination);
	TestTrue(TEXT("A value both enums have: nothing listed"), Shared.FailedSources.IsEmpty());
	TestEqual(TEXT("A value both enums have: Mode is copied"), int32(Destination.Mode.GetValue()), int32(EntityMetaDataTestByteB_Second));
	TestEqual(TEXT("A value both enums have: one field filled"), Shared.NumFilled, 1);

	// The same enum: as is
	const Rules::FPayloadMapping SameEnum = MakeWideMapping(TEXT("PayloadMappingTest.SameByteEnum"), FEntityMetaDataTestMappingByteEnumPayload::StaticStruct());
	Payload.Mode = EntityMetaDataTestByteA_Third;
	FEntityMetaDataTestMappingByteEnumPayload SameDestination;
	const Rules::FPayloadMappingApplyResult Same = SameEnum.ApplyTo(*FEntityMetaDataTestMappingByteEnumPayload::StaticStruct(), &Payload, SameDestination);
	TestTrue(TEXT("The same enum: nothing listed"), Same.FailedSources.IsEmpty());
	TestEqual(TEXT("The same enum: Mode is copied"), int32(SameDestination.Mode.GetValue()), int32(EntityMetaDataTestByteA_Third));
	return true;
}

/**
 * The review checks of a mapping's validation (FPayloadMapping::Validate), which the readers do not need (ValidateForReaders): a source the
 * class's record rules do not record, a plain copy into a smaller numeric type, a plain copy into a hard object reference. The same
 * mappings pass ValidateForReaders. Each of the three checks (the rules, the narrowing, the hard reference) is guarded on its own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMappingValidationReviewChecksTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".MappingValidation.ReviewChecks", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataMappingValidationReviewChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PayloadMapping;

	const Rules::FPayloadMapping Narrowing = MakeWideMapping(TEXT("PayloadMappingTest.Narrowing"), FEntityMetaDataTestMappingNarrowDestination::StaticStruct());
	TArray<FString> Errors;
	Narrowing.Validate(Errors);
	for (const FString& Error : Errors)
	{
		AddInfo(FString::Printf(TEXT("Expected review error: %s"), *Error));
	}
	TestTrue(TEXT("A source the record rules do not record is reported"), HasErrorWith(Errors, TEXT("Count"), TEXT("is not recorded by the record rules")));
	TestTrue(TEXT("A copy into a smaller integer is reported"), HasErrorWith(Errors, TEXT("Count (int32) is smaller"), TEXT("out of its range")));
	TestTrue(TEXT("A copy into a smaller floating point number is reported"), HasErrorWith(Errors, TEXT("Amount (float) is smaller"), TEXT("out of its range")));
	TArray<FString> ReaderErrors;
	Narrowing.ValidateForReaders(ReaderErrors);
	TestTrue(TEXT("The readers can use it"), ReaderErrors.IsEmpty());

	const Rules::FPayloadMapping Object = MakeWideMapping(TEXT("PayloadMappingTest.Object"), FEntityMetaDataTestMappingObjectDestination::StaticStruct());
	TArray<FString> ObjectErrors;
	Object.Validate(ObjectErrors);
	for (const FString& Error : ObjectErrors)
	{
		AddInfo(FString::Printf(TEXT("Expected review error: %s"), *Error));
	}
	TestTrue(TEXT("A plain copy into a hard object reference is reported"), HasErrorWith(ObjectErrors, TEXT("Target"), TEXT("is an object reference that is not soft")));

	const Rules::FPayloadMapping* Visualization = Rules::FindPayloadMapping(Rules::GetMeshVisualizationMappingName());
	UTEST_NOT_NULL("The mesh component visualization mapping is registered", Visualization);
	TArray<FString> VisualizationErrors;
	Visualization->Validate(VisualizationErrors);
	TestTrue(TEXT("The mesh component visualization mapping passes the review checks"), VisualizationErrors.IsEmpty());
	return true;
}

/**
 * A second payload mapping of a name registered already is refused with an error, and the first stays registered: FindPayloadMapping gives the
 * same mapping before and after. Shown with the name of the mesh component visualization mapping, which the Component module registers.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMappingRegistrationSecondRefusedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".MappingRegistration.SecondRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataMappingRegistrationSecondRefusedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::PayloadMapping;

	const FName Name = Rules::GetMeshVisualizationMappingName();
	const Rules::FPayloadMapping* Before = Rules::FindPayloadMapping(Name);
	UTEST_NOT_NULL("The mesh component visualization mapping is registered", Before);
	AddExpectedError(TEXT("is registered already; the second registration is refused"), EAutomationExpectedErrorFlags::Contains, 1);
	Rules::RegisterPayloadMapping(MakeWideMapping(*Name.ToString(), FEntityMetaDataTestMappingNarrowDestination::StaticStruct()));
	TestTrue(TEXT("The first mapping stays registered"), Rules::FindPayloadMapping(Name) == Before);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
