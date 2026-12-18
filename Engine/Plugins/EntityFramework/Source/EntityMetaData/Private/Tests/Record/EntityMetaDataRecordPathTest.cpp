// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Algo/IsSorted.h"
#include "Algo/Reverse.h"
#include "Algo/Sort.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/StringBuilder.h"
#include "Serialization/ArchiveProxy.h"
#include "Serialization/ArchiveUObject.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UnrealType.h"
#include "Entity.h"
#include "Hash/CityHash.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UObjectIterator.h"

/*
 * The record path type (FEntityMetaDataRecordPath): its segments, its text, its order, its validation of segment names,
 * and its native serialization and export text, which the saved header map key (FEntityMetaDataSavedComponentHeader::SubObjects) relies
 * on. The running example: a mesh component with a material slot field Tan holding a wrapper whose field Dirt holds another, and an array of
 * subobjects Details holding an element D0 whose value Scale is recorded.
 */

namespace UE::EntityMetaData::Tests::RecordPathTest
{


/** An archive over InReader that does not know its size (TotalSize -1), as some archives report. */
class FUnsizedReader : public FArchiveProxy
{
public:
	explicit FUnsizedReader(FArchive& InReader)
		: FArchiveProxy(InReader)
	{
	}

	virtual int64 TotalSize() override
	{
		return -1;
	}
};

/** An archive that neither loads nor saves and modifies references, as the store's reference replacer and releaser are. */
class FReferenceVisitor : public FArchiveUObject
{
public:
	FReferenceVisitor()
	{
		ArIsModifyingWeakAndStrongReferences = true;
		ArIgnoreOuterRef = true;
		ArIgnoreClassRef = true;
		ArIgnoreArchetypeRef = true;
	}

	void SerializeStruct(UScriptStruct* InStruct, void* InOutMemory)
	{
		FStructuredArchiveFromArchive Adapter(*this);
		InStruct->SerializeItem(Adapter.GetSlot(), InOutMemory, /*Defaults*/ nullptr);
	}
};

static FString ExportText(const FEntityMetaDataRecordPath& InPath, int32 InPortFlags)
{
	FString Text;
	FEntityMetaDataRecordPath::StaticStruct()->ExportText(Text, &InPath, nullptr, nullptr, InPortFlags, nullptr);
	return Text;
}

/** Imports InText into OutPath through the struct, as the override set does; false when the struct refuses it. */
static bool ImportText(const FString& InText, int32 InPortFlags, FEntityMetaDataRecordPath& OutPath)
{
	FOutputDeviceNull Errors;
	return FEntityMetaDataRecordPath::StaticStruct()->ImportText(*InText, &OutPath, nullptr, InPortFlags, &Errors, FEntityMetaDataRecordPath::StaticStruct()->GetName()) != nullptr;
}

} // namespace UE::EntityMetaData::Tests::RecordPathTest

/**
 * The segments of record paths and the paths built from them: "Tan", "Tan.Dirt", "Details[D0]", "Details[D0].Scale", the empty path.
 * Checked: Num, GetLast, GetParent, Left, Join (a name, a field and element, a path), RightChop, IsUnder, IsAtOrUnder, ToString,
 * GetStringLength, Parse (whole paths and one segment, empty parts skipped), equality and hash ignoring case as names compare, TryMakeName
 * and FindName of one segment, the implicit conversion of one name to a path of one segment (constructor, brace-init, copy-list-init,
 * argument, map lookup, None).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathSegmentsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.RecordPath.Segments", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathSegmentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathTest;

	const FName Tan(TEXT("Tan"));
	const FName Dirt(TEXT("Dirt"));
	const FName Details(TEXT("Details"));
	const FName D0(TEXT("D0"));
	const FName Scale(TEXT("Scale"));

	const FEntityMetaDataRecordPath TanPath{ FEntityMetaDataRecordPathSegment(Tan) };
	const FEntityMetaDataRecordPath TanDirt = TanPath.Join(Dirt);
	const FEntityMetaDataRecordPath Element = FEntityMetaDataRecordPath().Join(Details, D0);
	const FEntityMetaDataRecordPath ElementScale = Element.Join(Scale);

	UTEST_EQUAL("\"Tan.Dirt\": two segments", TanDirt.Num(), 2);
	TestTrue(TEXT("\"Tan.Dirt\": its last segment is Dirt, no element"), TanDirt.GetLast().Field == Dirt && !TanDirt.GetLast().IsElement());
	TestTrue(TEXT("\"Tan.Dirt\": its parent is \"Tan\""), TanDirt.GetParent() == TanPath);
	TestTrue(TEXT("\"Tan\": its parent is the empty path"), TanPath.GetParent().IsEmpty());
	TestTrue(TEXT("The empty path: no segment, its parent is empty"), FEntityMetaDataRecordPath().IsEmpty() && FEntityMetaDataRecordPath().Num() == 0 && FEntityMetaDataRecordPath().GetParent().IsEmpty());
	TestTrue(TEXT("\"Details[D0]\": one element segment"), Element.Num() == 1 && Element[0].Field == Details && Element[0].Element == D0 && Element[0].IsElement());
	TestEqual(TEXT("\"Details[D0].Scale\": its text"), ElementScale.ToString(), FString(TEXT("Details[D0].Scale")));
	TestEqual(TEXT("\"Details[D0].Scale\": its text length"), ElementScale.GetStringLength(), ElementScale.ToString().Len());
	TestEqual(TEXT("The empty path: empty text, length 0"), FEntityMetaDataRecordPath().ToString(), FString());
	TestEqual(TEXT("The empty path: length 0"), FEntityMetaDataRecordPath().GetStringLength(), 0);
	TestTrue(TEXT("Left(1) of \"Details[D0].Scale\" is \"Details[D0]\"; Left(0) is empty; Left(5) is the whole path"), ElementScale.Left(1) == Element && ElementScale.Left(0).IsEmpty() && ElementScale.Left(5) == ElementScale);
	TestTrue(TEXT("Join of the path \"Dirt\" to \"Tan\" is \"Tan.Dirt\""), TanPath.Join(FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(Dirt) }) == TanDirt);
	TestTrue(TEXT("RightChop(1) of \"Tan.Dirt\" (the segments under \"Tan\") is \"Dirt\""), TanDirt.RightChop(TanPath.Num()) == FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(Dirt) });
	TestTrue(TEXT("RightChop of \"Tan\" by its own Num() (every segment) is empty"), TanPath.RightChop(TanPath.Num()).IsEmpty());
	TestTrue(TEXT("RightChop(5) of \"Details[D0].Scale\" (more than every segment) is empty"), ElementScale.RightChop(5).IsEmpty());
	TestTrue(TEXT("RightChop(0) of \"Details[D0].Scale\" is the same path; RightChop(-1) too"), ElementScale.RightChop(0) == ElementScale && ElementScale.RightChop(-1) == ElementScale);
	TestTrue(TEXT("RightChop(1) of \"Details[D0].Scale\" is \"Scale\""), ElementScale.RightChop(1) == FEntityMetaDataRecordPath(Scale));

	// Under: segment-wise, a strict prefix
	TestTrue(TEXT("\"Tan.Dirt\" is under \"Tan\""), TanDirt.IsUnder(TanPath));
	TestFalse(TEXT("\"Tan\" is not under itself"), TanPath.IsUnder(TanPath));
	TestTrue(TEXT("\"Tan\" is at or under itself"), TanPath.IsAtOrUnder(TanPath));
	TestFalse(TEXT("\"Tanker\" is not under \"Tan\""), FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(FName(TEXT("Tanker"))) }.IsUnder(TanPath));
	TestTrue(TEXT("\"Details[D0].Scale\" is under \"Details[D0]\""), ElementScale.IsUnder(Element));
	TestFalse(TEXT("\"Details[D0].Scale\" is not under \"Details\" (the array field)"), ElementScale.IsUnder(FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(Details) }));
	TestTrue(TEXT("Every non-empty path is under the empty path"), TanPath.IsUnder(FEntityMetaDataRecordPath()) && !FEntityMetaDataRecordPath().IsUnder(FEntityMetaDataRecordPath()));

	// One name converts to a path of one segment: a constructor, brace-init, copy-list-init and an argument all give the segment {Tan, None}
	const FEntityMetaDataRecordPath FromName(Tan);
	const FEntityMetaDataRecordPath FromBraces{ Tan };
	const FEntityMetaDataRecordPath FromCopyList = { Tan };
	TestTrue(TEXT("FEntityMetaDataRecordPath(Tan) is the one-segment path \"Tan\""), FromName.Num() == 1 && FromName == TanPath && !FromName[0].IsElement());
	TestTrue(TEXT("FEntityMetaDataRecordPath{ Tan } is the one-segment path \"Tan\", not a list of names"), FromBraces.Num() == 1 && FromBraces == TanPath);
	TestTrue(TEXT("FEntityMetaDataRecordPath = { Tan } is the one-segment path \"Tan\""), FromCopyList.Num() == 1 && FromCopyList == TanPath);
	TestTrue(TEXT("A name passed where a path is expected: \"Tan.Dirt\" is under Tan"), TanDirt.IsUnder(Tan));
	TMap<FEntityMetaDataRecordPath, int32> ByPath;
	ByPath.Add(TanPath, 1);
	TestTrue(TEXT("A map keyed by paths finds the name Tan"), ByPath.Contains(Tan) && !ByPath.Contains(Dirt));
	const FEntityMetaDataRecordPath FromNone{ FName() };
	TestTrue(TEXT("FEntityMetaDataRecordPath{ None } is one segment whose Field is None, not the empty path"), FromNone.Num() == 1 && FromNone[0].Field.IsNone() && !FromNone[0].IsElement());

	// Case: names compare ignoring case
	const FEntityMetaDataRecordPath OtherCase{ FEntityMetaDataRecordPathSegment(FName(TEXT("tan"))), FEntityMetaDataRecordPathSegment(FName(TEXT("DIRT"))) };
	TestTrue(TEXT("\"tan.DIRT\" equals \"Tan.Dirt\""), OtherCase == TanDirt);
	TestEqual(TEXT("\"tan.DIRT\" hashes as \"Tan.Dirt\""), GetTypeHash(OtherCase), GetTypeHash(TanDirt));
	TestFalse(TEXT("\"Tan.Dirt\" differs from \"Tan\""), TanDirt == TanPath);
	TestFalse(TEXT("\"Details[D0]\" differs from \"Details\""), Element == FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(Details) });

	// Parse
	TestTrue(TEXT("Parse of \"Details[D0].Scale\""), FEntityMetaDataRecordPath::Parse(TEXT("Details[D0].Scale")) == ElementScale);
	TestTrue(TEXT("Parse skips empty parts: \"Tan..Dirt\""), FEntityMetaDataRecordPath::Parse(TEXT("Tan..Dirt")) == TanDirt);
	TestTrue(TEXT("Parse of an empty text gives the empty path"), FEntityMetaDataRecordPath::Parse(FStringView()).IsEmpty());
	const FEntityMetaDataRecordPath NumberedElement = FEntityMetaDataRecordPath::Parse(TEXT("Details[Detail_12]"));
	TestTrue(TEXT("Parse of numbered names keeps their numbers"), NumberedElement.Num() == 1 && NumberedElement[0].Element == FName(TEXT("Detail"), 13));
	const FEntityMetaDataRecordPathSegment NoneSegment((FName()));
	TestTrue(TEXT("The segment of None: Field None, Element None"), NoneSegment.Field.IsNone() && NoneSegment.Element.IsNone());
	const FName Numbered(TEXT("Detail"), 13);
	const FEntityMetaDataRecordPathSegment NumberedSegment(Numbered);
	TestTrue(TEXT("The segment of a plain name keeps that name, number suffix included"), NumberedSegment.Field == Numbered && !NumberedSegment.IsElement());

	// One name is parsed as one segment: the segment, path and Join forms
	const FEntityMetaDataRecordPathSegment FromElementName(FName(TEXT("Details[D0]")));
	TestTrue(TEXT("FEntityMetaDataRecordPathSegment(FName(\"Details[D0]\")) is {Details, D0}"), FromElementName == FEntityMetaDataRecordPathSegment(Details, D0));
	const FName Tan2(TEXT("Tan_2"));
	const FEntityMetaDataRecordPathSegment FromTan2(Tan2);
	TestTrue(TEXT("FEntityMetaDataRecordPathSegment(FName(\"Tan_2\")) keeps the name, its number included"), FromTan2.Field == Tan2 && FromTan2.Field.GetNumber() == Tan2.GetNumber() && !FromTan2.IsElement());
	const FEntityMetaDataRecordPath PathOfElementName(FName(TEXT("Details[D0]")));
	TestTrue(TEXT("FEntityMetaDataRecordPath(FName(\"Details[D0]\")) is one element segment"), PathOfElementName.Num() == 1 && PathOfElementName == Element);
	TestTrue(TEXT("Join(FName(\"Details[D0]\")) of the empty path is \"Details[D0]\""), FEntityMetaDataRecordPath().Join(FName(TEXT("Details[D0]"))) == Element);
	TestTrue(TEXT("Join(Details, D0), exact, is \"Details[D0]\" too"), FEntityMetaDataRecordPath().Join(Details, D0) == Element);

	// One segment as a string: the whole segment text, never a name
	TestEqual(TEXT("ToString of {Details, D0} is \"Details[D0]\""), Element[0].ToString(), FString(TEXT("Details[D0]")));
	TestEqual(TEXT("ToString of {Tan} is \"Tan\""), TanPath[0].ToString(), FString(TEXT("Tan")));

	// One segment as a name
	FName ElementName;
	TestTrue(TEXT("TryMakeName of {Details, D0} gives \"Details[D0]\""), Element[0].TryMakeName(ElementName) && ElementName == FName(TEXT("Details[D0]")));
	FName FieldName;
	TestTrue(TEXT("TryMakeName of {Tan} gives Tan itself"), TanPath[0].TryMakeName(FieldName) && FieldName == Tan);
	TestEqual(TEXT("FindName of {Details, D0} finds the existing name"), Element[0].FindName(), FName(TEXT("Details[D0]")));
	const FEntityMetaDataRecordPathSegment NeverNamed(Details, FName(TEXT("EntityMetaDataRecordPathTest_NeverNamedElement")));
	TestTrue(TEXT("FindName of a segment no name was made of gives None"), NeverNamed.FindName().IsNone());
	const FEntityMetaDataRecordPathSegment TooLong(FName(*FString::ChrN(600, TEXT('F'))), FName(*FString::ChrN(600, TEXT('E'))));
	FName TooLongName(TEXT("NotNone"));
	TestFalse(TEXT("TryMakeName of a segment of 1202 characters fails"), TooLong.TryMakeName(TooLongName));
	TestTrue(TEXT("TryMakeName of a segment too long gives None"), TooLongName.IsNone());
	// FitsInName agrees with TryMakeName, without making a name
	const FEntityMetaDataRecordPathSegment LongElement(Details, FName(*FString::ChrN(1021, TEXT('L'))));
	TestEqual(TEXT("An element of 1030 characters: its text length"), LongElement.GetStringLength(), 1030);
	FName LongElementName;
	TestTrue(TEXT("FitsInName: true for a field alone ({Tan}), as TryMakeName"), TanPath[0].FitsInName() && TanPath[0].TryMakeName(FieldName));
	TestTrue(TEXT("FitsInName: true for a short element ({Details, D0}), as TryMakeName"), Element[0].FitsInName() && Element[0].TryMakeName(ElementName));
	TestTrue(TEXT("FitsInName: false for an element of 1030 characters, as TryMakeName"), !LongElement.FitsInName() && !LongElement.TryMakeName(LongElementName));
	TestFalse(TEXT("FitsInName: false for the segment of 1202 characters"), TooLong.FitsInName());
	TestTrue(TEXT("FindName of a segment too long gives None"), TooLong.FindName().IsNone());

	// The field of a struct named after a segment: a generated struct with an element field "Details[D0]" and a field Tan
	const UScriptStruct* Fields = UE::EntityMetaData::Generated::MakeGeneratedStruct(UE::EntityMetaData::Generated::MakeGeneratedStructName(TEXT("Test"), TEXT("RecordPathFindFieldIn")), [Tan](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FIntProperty(&InOwner, FName(TEXT("Details[D0]"))));
		OutFields.Add(new FIntProperty(&InOwner, Tan));
	});
	if (TestNotNull(TEXT("The struct of fields \"Details[D0]\" and Tan"), Fields))
	{
		const FProperty* ElementField = Element[0].FindFieldIn(*Fields);
		TestTrue(TEXT("FindFieldIn of {Details, D0} finds the field \"Details[D0]\""), ElementField != nullptr && ElementField->GetFName() == FName(TEXT("Details[D0]")));
		const FProperty* TanField = TanPath[0].FindFieldIn(*Fields);
		TestTrue(TEXT("FindFieldIn of {Tan} finds the field Tan"), TanField != nullptr && TanField->GetFName() == Tan);
		TestNull(TEXT("FindFieldIn of a segment no name was made of finds nothing"), NeverNamed.FindFieldIn(*Fields));
		TestNull(TEXT("FindFieldIn of a segment too long for a name finds nothing"), TooLong.FindFieldIn(*Fields));
		TestNull(TEXT("FindFieldIn of the plain field Dirt, which the struct lacks, finds nothing"), FEntityMetaDataRecordPathSegment(Dirt).FindFieldIn(*Fields));
		TestTrue(TEXT("FindFieldIn makes no name: the segment no name was made of still has none"), NeverNamed.FindName().IsNone());
	}

	// A path whose text is over NAME_SIZE characters: two names of 600
	const FEntityMetaDataRecordPath Long{ FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('S')))), FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('P')))) };
	TestEqual(TEXT("A path of two names of 600 characters: text of 1201 characters"), Long.ToString().Len(), 1201);
	TestTrue(TEXT("A path of two names of 600 characters parses back"), FEntityMetaDataRecordPath::Parse(Long.ToString()) == Long);
	return true;
}

/**
 * The order of record paths (LessByText, LessByTextLengthThenText, LessByDepthThenText): the order of their texts ignoring case, a trailing
 * number ordered as text ("X_10" before "X_2", where FName::LexicalLess puts "X_2" first), the same whatever order the paths come in; by
 * depth first, owners before the subobjects under them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathOrderTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.RecordPath.Order", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathTest;

	const FEntityMetaDataRecordPath X2{ FEntityMetaDataRecordPathSegment(FName(TEXT("X_2"))) };
	const FEntityMetaDataRecordPath X10{ FEntityMetaDataRecordPathSegment(FName(TEXT("X_10"))) };
	TestTrue(TEXT("FName::LexicalLess puts X_2 before X_10 (a trailing number compares as a number)"), FName(TEXT("X_2")).LexicalLess(FName(TEXT("X_10"))));
	TestTrue(TEXT("LessByText puts \"X_10\" before \"X_2\" (text order)"), FEntityMetaDataRecordPath::LessByText(X10, X2) && !FEntityMetaDataRecordPath::LessByText(X2, X10));
	TestTrue(TEXT("LessByTextLengthThenText puts the shorter \"X_2\" first"), FEntityMetaDataRecordPath::LessByTextLengthThenText(X2, X10) && !FEntityMetaDataRecordPath::LessByTextLengthThenText(X10, X2));

	const FEntityMetaDataRecordPath Lower{ FEntityMetaDataRecordPathSegment(FName(TEXT("tan"))) };
	const FEntityMetaDataRecordPath Upper{ FEntityMetaDataRecordPathSegment(FName(TEXT("TAN"))) };
	TestFalse(TEXT("Paths differing only in case are not ordered (they are equal)"), FEntityMetaDataRecordPath::LessByText(Lower, Upper) || FEntityMetaDataRecordPath::LessByText(Upper, Lower));

	// "Details[D0]" against "Details2": the text order ('[' is 91, '2' is 50), not a segment-wise one
	const FEntityMetaDataRecordPath DetailsD0 = FEntityMetaDataRecordPath().Join(FName(TEXT("Details")), FName(TEXT("D0")));
	const FEntityMetaDataRecordPath Details2{ FEntityMetaDataRecordPathSegment(FName(TEXT("Details2"))) };
	TestTrue(TEXT("\"Details2\" before \"Details[D0]\""), FEntityMetaDataRecordPath::LessByText(Details2, DetailsD0));
	// '_' against letters: compared as lower-case, as FName::LexicalLess compares names ignoring case
	const FEntityMetaDataRecordPath Underscore{ FEntityMetaDataRecordPathSegment(FName(TEXT("A_B"))) };
	const FEntityMetaDataRecordPath Letter{ FEntityMetaDataRecordPathSegment(FName(TEXT("AbB"))) };
	TestEqual(TEXT("'_' against a letter orders as FName::LexicalLess does"), FEntityMetaDataRecordPath::LessByText(Underscore, Letter), FName(TEXT("A_B")).LexicalLess(FName(TEXT("AbB"))));

	// The same order whatever the input order
	TArray<FEntityMetaDataRecordPath> Paths = { X2, X10, DetailsD0, Details2, Underscore, Letter, DetailsD0.Join(FName(TEXT("Scale"))), FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(FName(TEXT("Tan"))) } };
	TArray<FEntityMetaDataRecordPath> Reversed = Paths;
	Algo::Reverse(Reversed);
	Algo::Sort(Paths, &FEntityMetaDataRecordPath::LessByText);
	Algo::Sort(Reversed, &FEntityMetaDataRecordPath::LessByText);
	TestTrue(TEXT("LessByText: the same order from two input orders"), Paths == Reversed);
	TestTrue(TEXT("LessByText: sorted"), Algo::IsSorted(Paths, &FEntityMetaDataRecordPath::LessByText));
	TArray<FString> Texts;
	for (const FEntityMetaDataRecordPath& Path : Paths)
	{
		Texts.Add(Path.ToString());
	}
	AddInfo(FString::Printf(TEXT("order: %s"), *FString::Join(Texts, TEXT(", "))));

	// Depth first, then text: "A.B" (two segments) after every path of one segment, even "Z"; "X_10" before "X_2" at one depth
	const FEntityMetaDataRecordPath Z(FName(TEXT("Z")));
	const FEntityMetaDataRecordPath AB = FEntityMetaDataRecordPath(FName(TEXT("A"))).Join(FName(TEXT("B")));
	TestTrue(TEXT("LessByDepthThenText: \"Z\" (one segment) before \"A.B\" (two)"), FEntityMetaDataRecordPath::LessByDepthThenText(Z, AB) && !FEntityMetaDataRecordPath::LessByDepthThenText(AB, Z));
	TestTrue(TEXT("LessByDepthThenText: \"X_10\" before \"X_2\" at one depth (text order)"), FEntityMetaDataRecordPath::LessByDepthThenText(X10, X2) && !FEntityMetaDataRecordPath::LessByDepthThenText(X2, X10));
	TestFalse(TEXT("LessByDepthThenText: paths differing only in case are not ordered"), FEntityMetaDataRecordPath::LessByDepthThenText(Lower, Upper) || FEntityMetaDataRecordPath::LessByDepthThenText(Upper, Lower));
	TArray<FEntityMetaDataRecordPath> ByDepth = { AB, X2, Z, X10, FEntityMetaDataRecordPath() };
	Algo::Sort(ByDepth, &FEntityMetaDataRecordPath::LessByDepthThenText);
	const TArray<FEntityMetaDataRecordPath> ExpectedByDepth = { FEntityMetaDataRecordPath(), X10, X2, Z, AB };
	TestTrue(TEXT("LessByDepthThenText: the empty path, then \"X_10\", \"X_2\", \"Z\", then \"A.B\""), ByDepth == ExpectedByDepth);
	return true;
}

/**
 * Segment names that would print as another path are refused: a generated struct field named "Details[D0]" is parsed into {Details, D0},
 * never kept as one segment; '.', '[', ']' and '"' make a name invalid; Parse of a path whose parts are not valid segments gives the empty
 * path; a path with such a name reads back as an error (Serialize) and is not imported (ImportTextItem); the segment of a name that is not
 * one segment's text ("Tan.Dirt") raises an ensure and keeps the whole name as its Field; the exact two-name constructor does not parse.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathValidationTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.RecordPath.Validation", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathValidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathTest;

	// A generated struct's element field name
	const FName GeneratedField(TEXT("Details[D0]"));
	const FEntityMetaDataRecordPathSegment Parsed(GeneratedField);
	TestTrue(TEXT("The generated field name \"Details[D0]\" parses into {Details, D0}"), Parsed.Field == FName(TEXT("Details")) && Parsed.Element == FName(TEXT("D0")));
	TestTrue(TEXT("The parsed segment is valid"), Parsed.IsValid());
	TestFalse(TEXT("\"Details[D0]\" is not a valid segment name: it would print as {Details, D0}"), FEntityMetaDataRecordPathSegment::IsValidName(GeneratedField));
	for (const TCHAR* Invalid : { TEXT("Tan.Dirt"), TEXT("Details[D0"), TEXT("D0]"), TEXT("Quoted\"Name") })
	{
		TestFalse(*FString::Printf(TEXT("'%s' is not a valid segment name"), Invalid), FEntityMetaDataRecordPathSegment::IsValidName(FName(Invalid)));
	}
	TestTrue(TEXT("None is a valid segment name"), FEntityMetaDataRecordPathSegment::IsValidName(NAME_None));
	TestTrue(TEXT("A Verse-mangled name is a valid segment name"), FEntityMetaDataRecordPathSegment::IsValidName(FName(TEXT("__verse_0x1A2B3C4D_Tan"))));

	TestTrue(TEXT("Parse of \"Tan.Quoted\"Name\" gives the empty path"), FEntityMetaDataRecordPath::Parse(TEXT("Tan.Quoted\"Name")).IsEmpty());
	TestTrue(TEXT("Parse of \"Details[D[0]]\" gives the empty path"), FEntityMetaDataRecordPath::Parse(TEXT("Details[D[0]]")).IsEmpty());
	TestTrue(TEXT("Parse of \"Details]\" gives the empty path"), FEntityMetaDataRecordPath::Parse(TEXT("Details]")).IsEmpty());

	// Bytes holding the field name "Details[D0]" as one segment: an error on read
	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		int32 Count = 1;
		FName Field = GeneratedField;
		FName Element = NAME_None;
		Writer << Count << Field << Element;
	}
	FMemoryReader Reader(Bytes);
	FEntityMetaDataRecordPath Read{ FEntityMetaDataRecordPathSegment(FName(TEXT("Before"))) };
	Read.Serialize(Reader);
	TestTrue(TEXT("A saved segment named \"Details[D0]\" sets the archive in error"), Reader.IsError());
	TestTrue(TEXT("and leaves the path empty"), Read.IsEmpty());

	FEntityMetaDataRecordPath Imported;
	TestFalse(TEXT("The text \"Details[D[0]]\" is not imported"), ImportText(TEXT("Details[D[0]]"), PPF_None, Imported));

	// A name that is not one segment's text: ensured, kept whole as the Field, never an empty segment
	{
		UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("is not the name of one record path segment"));
		const FName TanDirt(TEXT("Tan.Dirt"));
		const FEntityMetaDataRecordPathSegment Invalid(TanDirt);
		TestTrue(TEXT("FEntityMetaDataRecordPathSegment(FName(\"Tan.Dirt\")) keeps \"Tan.Dirt\" as its Field, Element None"), Invalid.Field == TanDirt && !Invalid.IsElement());
		TestFalse(TEXT("and is not a valid segment"), Invalid.IsValid());
		const FName Unclosed(TEXT("Details[D[0]]"));
		const FEntityMetaDataRecordPathSegment InvalidBrackets(Unclosed);
		TestTrue(TEXT("FEntityMetaDataRecordPathSegment(FName(\"Details[D[0]]\")) keeps the whole name as its Field"), InvalidBrackets.Field == Unclosed && !InvalidBrackets.IsElement() && !InvalidBrackets.IsValid());
	}
	// The exact two-name constructor does not parse: brackets in Field are ensured, as for any invalid name
	{
		UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("holds a '.', '[', ']' or"));
		const FEntityMetaDataRecordPathSegment Exact(GeneratedField, NAME_None);
		TestTrue(TEXT("FEntityMetaDataRecordPathSegment(FName(\"Details[D0]\"), None) keeps the whole name as its Field, unparsed"), Exact.Field == GeneratedField && !Exact.IsElement() && !Exact.IsValid());
	}
	return true;
}

/**
 * The native serialization of a record path: a round trip through a memory archive (an empty path, "Tan.Dirt", "Details[Detail_12].Scale",
 * a path of 1201 characters); a count that is negative or larger than the bytes left fails cleanly; an archive that does not know its size
 * is not refused; an archive that neither loads nor saves (as the store's reference replacer and releaser) changes nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathSerializeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.RecordPath.Serialize", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathSerializeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathTest;

	const FEntityMetaDataRecordPath TanDirt{ FEntityMetaDataRecordPathSegment(FName(TEXT("Tan"))), FEntityMetaDataRecordPathSegment(FName(TEXT("Dirt"))) };
	const FEntityMetaDataRecordPath ElementScale{ FEntityMetaDataRecordPathSegment(FName(TEXT("Details")), FName(TEXT("Detail"), 13)), FEntityMetaDataRecordPathSegment(FName(TEXT("Scale"))) };
	const FEntityMetaDataRecordPath Long{ FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('S')))), FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('P')))) };
	for (const FEntityMetaDataRecordPath& Path : { FEntityMetaDataRecordPath(), TanDirt, ElementScale, Long })
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		FEntityMetaDataRecordPath Written = Path;
		Written.Serialize(Writer);
		FMemoryReader Reader(Bytes);
		FEntityMetaDataRecordPath Read;
		Read.Serialize(Reader);
		const FString Label = FString::Printf(TEXT("\"%s\""), *Path.ToString().Left(40));
		TestFalse(*(Label + TEXT(": read without error")), Reader.IsError());
		TestTrue(*(Label + TEXT(": read back equal")), Read == Path);
		TestEqual(*(Label + TEXT(": every byte read")), Reader.Tell(), int64(Bytes.Num()));

		// The same bytes through an archive that does not know its size
		FMemoryReader Inner(Bytes);
		FUnsizedReader Unsized(Inner);
		FEntityMetaDataRecordPath ReadUnsized;
		ReadUnsized.Serialize(Unsized);
		TestTrue(*(Label + TEXT(": read back equal from an archive of unknown size")), !Unsized.IsError() && ReadUnsized == Path);
	}

	// Corrupt counts
	for (const int32 Count : { -1, 1000000 })
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		int32 Written = Count;
		Writer << Written;
		FMemoryReader Reader(Bytes);
		FEntityMetaDataRecordPath Read = TanDirt;
		Read.Serialize(Reader);
		TestTrue(*FString::Printf(TEXT("A count of %d: the archive in error and the path empty"), Count), Reader.IsError() && Read.IsEmpty());
	}

	// An archive that neither loads nor saves, through the struct as the store's archives serialize records
	FEntityMetaDataRecordPath Visited = ElementScale;
	FReferenceVisitor Visitor;
	Visitor.SerializeStruct(FEntityMetaDataRecordPath::StaticStruct(), &Visited);
	TestTrue(TEXT("An archive neither loading nor saving leaves the path unchanged"), Visited == ElementScale);

	// The same archive over a composed component, as the store's reference replacer and releaser walk the composed records: its header's
	// map keyed by record paths and its stale fields stay as they are
	FEntityMetaDataComposedComponent Component;
	FEntityMetaDataComponentHeader& Header = Component.Header.Emplace();
	Header.SubObjects.Add(TanDirt).SubObjectName = TEXT("Dirt_0");
	Header.SubObjects.Add(ElementScale.GetParent()).SubObjectName = TEXT("Detail_12");
	Header.SubObjectClasses.Add(TanDirt, FSoftClassPath(TEXT("/Script/Engine.Texture")));
	Component.StaleFields = { ElementScale, Long };
	FReferenceVisitor ComponentVisitor;
	ComponentVisitor.SerializeStruct(FEntityMetaDataComposedComponent::StaticStruct(), &Component);
	TestTrue(TEXT("The composed component's header keys are unchanged"), Component.Header->SubObjects.Num() == 2 && Component.Header->SubObjects.Contains(TanDirt) && Component.Header->SubObjects.Contains(ElementScale.GetParent()));
	TestTrue(TEXT("Its class keys are unchanged"), Component.Header->SubObjectClasses.Num() == 1 && Component.Header->SubObjectClasses.Contains(TanDirt));
	TestTrue(TEXT("Its stale fields are unchanged"), Component.StaleFields.Num() == 2 && Component.StaleFields[0] == ElementScale && Component.StaleFields[1] == Long);
	return true;
}

/**
 * The export and import text of a record path (the text the engine's override set identifies a map key by): the dotted text under
 * PPF_None, quoted under PPF_Delimited; imported back equal under both, including numbered names, a path of 1201 characters and the empty
 * path; a delimited import stops at a ',' or ')'.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathTextTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.RecordPath.Text", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathTest;

	const FEntityMetaDataRecordPath TanDirt{ FEntityMetaDataRecordPathSegment(FName(TEXT("Tan"))), FEntityMetaDataRecordPathSegment(FName(TEXT("Dirt"))) };
	const FEntityMetaDataRecordPath ElementScale{ FEntityMetaDataRecordPathSegment(FName(TEXT("Details")), FName(TEXT("Detail"), 13)), FEntityMetaDataRecordPathSegment(FName(TEXT("Scale"))) };
	const FEntityMetaDataRecordPath Long{ FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('S')))), FEntityMetaDataRecordPathSegment(FName(*FString::ChrN(600, TEXT('P')))) };
	TestEqual(TEXT("Export under PPF_None: the dotted text"), ExportText(ElementScale, PPF_None), FString(TEXT("Details[Detail_12].Scale")));
	TestEqual(TEXT("Export under PPF_Delimited: quoted"), ExportText(TanDirt, PPF_Delimited), FString(TEXT("\"Tan.Dirt\"")));
	for (const FEntityMetaDataRecordPath& Path : { FEntityMetaDataRecordPath(), TanDirt, ElementScale, Long })
	{
		for (const int32 Flags : { int32(PPF_None), int32(PPF_Delimited) })
		{
			const FString Label = FString::Printf(TEXT("\"%s\" (port flags %d)"), *Path.ToString().Left(40), Flags);
			FEntityMetaDataRecordPath Imported{ FEntityMetaDataRecordPathSegment(FName(TEXT("Before"))) };
			TestTrue(*(Label + TEXT(": imported")), ImportText(ExportText(Path, Flags), Flags, Imported));
			TestTrue(*(Label + TEXT(": imported back equal")), Imported == Path);
		}
	}
	FEntityMetaDataRecordPath Delimited;
	TestTrue(TEXT("A delimited import stops at ','"), ImportText(TEXT("Tan.Dirt,Rest"), PPF_Delimited, Delimited) && Delimited == TanDirt);
	FEntityMetaDataRecordPath OtherCase;
	TestTrue(TEXT("An import of \"TAN.dirt\" equals \"Tan.Dirt\""), ImportText(TEXT("TAN.dirt"), PPF_None, OtherCase) && OtherCase == TanDirt);
	return true;
}

/*
 * Pins of what a record path turns into in saved bytes, frozen from the build that joined record paths into names, so that any later
 * change to how paths are built is caught:
 *   - Record.PathPins.HashedStrings: the strings HashPropertyPath receives (FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues
 *     holds their hashes) and the hash values;
 *   - Record.PathPins.UnrecordedSavedValues: the list a capture saves, in order, for a component with subobjects in a field and in an array;
 *   - Record.PathPins.ElementPayloadBytes: the payload bytes of a component whose array of subobjects holds two elements (the order of the
 *     generated struct's element fields is the order of their tagged properties in the bytes).
 */

namespace UE::EntityMetaData::Tests::RecordPathPins
{

/** The writer's string for a property under a subobject path, built segment by segment as the capture builds its prefix. */
static FString MakeWriterString(TConstArrayView<FEntityMetaDataRecordPathSegment> InSubObjectPath, FName InProperty)
{
	TStringBuilder<256> Text;
	for (const FEntityMetaDataRecordPathSegment& Segment : InSubObjectPath)
	{
		Segment.AppendString(Text);
		Text << TEXT('.');
	}
	InProperty.AppendString(Text);
	return FString(Text.ToView());
}

/** The live (not reinstanced away) class whose name ends with "-" InName: Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindNestedTestClass(const TCHAR* InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName);
}

/**
 * Every property path text under InObject, with InPrefix before each (the writer's form: "<subobject path>.<property>"), mapped by its
 * HashPropertyPath: the properties of InObject's class, and, for each object InOwner owns in a field or an array, the paths under it
 * ("Field." or "Field[ElementName].").
 */
static void CollectPathTexts(const UObject& InObject, const UObject& InOwner, const FString& InPrefix, TMap<uint32, FString>& OutTexts, int32 InDepth = 0)
{
	if (InDepth > 8)
	{
		return;
	}
	for (TFieldIterator<FProperty> It(InObject.GetClass()); It; ++It)
	{
		const FString Path = InPrefix + It->GetName();
		OutTexts.Add(Generated::HashPropertyPath(Path), Path);
		if (const FObjectPropertyBase* ObjectField = CastField<FObjectPropertyBase>(*It))
		{
			const UObject* Held = ObjectField->GetObjectPropertyValue_InContainer(&InObject);
			if (Held != nullptr && Held->IsIn(&InOwner))
			{
				CollectPathTexts(*Held, InOwner, Path + TEXT("."), OutTexts, InDepth + 1);
			}
		}
		else if (const FArrayProperty* ArrayField = CastField<FArrayProperty>(*It))
		{
			if (const FObjectPropertyBase* Inner = CastField<FObjectPropertyBase>(ArrayField->Inner))
			{
				FScriptArrayHelper Array(ArrayField, ArrayField->ContainerPtrToValuePtr<void>(&InObject));
				for (int32 Index = 0; Index < Array.Num(); ++Index)
				{
					const UObject* Element = Inner->GetObjectPropertyValue(Array.GetRawPtr(Index));
					if (Element != nullptr && Element->IsIn(&InOwner))
					{
						CollectPathTexts(*Element, InOwner, Path + TEXT("[") + Element->GetName() + TEXT("]."), OutTexts, InDepth + 1);
					}
				}
			}
		}
	}
}

/** The elements of the array of subobjects InField of InOwner. */
static TArray<UObject*> GetElements(const FArrayProperty& InField, UObject& InOwner)
{
	TArray<UObject*> Elements;
	const FObjectPropertyBase* Inner = CastField<FObjectPropertyBase>(InField.Inner);
	if (Inner == nullptr)
	{
		return Elements;
	}
	FScriptArrayHelper Array(&InField, InField.ContainerPtrToValuePtr<void>(&InOwner));
	for (int32 Index = 0; Index < Array.Num(); ++Index)
	{
		Elements.Add(Inner->GetObjectPropertyValue(Array.GetRawPtr(Index)));
	}
	return Elements;
}

/** Marks InProperty of InOutObject overridden, as the details panel records an edit. */
static void MarkOverridden(const FProperty& InProperty, UObject& InOutObject)
{
	if (!FOverridableManager::Get().IsEnabled(&InOutObject))
	{
		FOverridableManager::Get().Enable(&InOutObject);
	}
	const FPropertyVisitorPath Path{ FPropertyVisitorInfo(&InProperty) };
	FOverridableManager::Get().PreOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
	FOverridableManager::Get().PostOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
}

/** The names of InStruct's fields in order, nested structs' fields after their own name in braces: the layout the payload bytes follow. */
static void AppendFieldOrder(const UStruct& InStruct, FStringBuilderBase& Out)
{
	bool bFirst = true;
	for (TFieldIterator<FProperty> It(&InStruct); It; ++It)
	{
		if (!bFirst)
		{
			Out << TEXT(',');
		}
		bFirst = false;
		It->GetFName().AppendString(Out);
		if (const FStructProperty* StructField = CastField<FStructProperty>(*It))
		{
			Out << TEXT('{');
			AppendFieldOrder(*StructField->Struct, Out);
			Out << TEXT('}');
		}
	}
}

} // namespace UE::EntityMetaData::Tests::RecordPathPins

/**
 * The exact strings HashPropertyPath receives for the path forms a record holds (a component field, a subobject field, nested subobjects,
 * an array element with a numbered, a zero-led and a plain name, an element under a subobject, Verse-mangled names, the reader's
 * redirected names and the marker of a level saved with no record rules), and their hash values.
 *
 * Why: FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues saves these hashes. A change in how the writer builds a path's text, or in
 * HashPropertyPath itself, would silently make saved levels read Stale or miss their staleness.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathPinsHashedStringsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.PathPins.HashedStrings", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathPinsHashedStringsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordPathPins;

	const FName Tan(TEXT("Tan"));
	const FName Dirt(TEXT("Dirt"));
	const FName Details(TEXT("Details"));
	const FName Layers(TEXT("Layers"));
	const FName Detail12(TEXT("Detail"), 13);              // displayed Detail_12
	const FName Detail012(TEXT("Detail_012"));             // leading zero: no number split
	const FName D0(TEXT("D0"));
	const FName Layer0(TEXT("Layer_0"));
	const FName MangledSlot(TEXT("__verse_0x1A2B3C4D_Tan"));
	const FName MangledParam(TEXT("__verse_0x5E6F7A8B_Roughness"));

	struct FCase
	{
		FString Text;
		const TCHAR* Expected;   // the exact string HashPropertyPath receives
		uint32 ExpectedHash;     // frozen from the build that joined record paths into names
	};
	const TArray<FCase> Cases = {
		{ MakeWriterString({}, FName(TEXT("CastShadow"))), TEXT("CastShadow"), 0x0967ef94 },
		{ MakeWriterString({}, Tan), TEXT("Tan"), 0xce652161 },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Tan } }, FName(TEXT("Roughness"))), TEXT("Tan.Roughness"), 0xa70ad746 },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Tan }, FEntityMetaDataRecordPathSegment{ Dirt } }, FName(TEXT("Tint"))), TEXT("Tan.Dirt.Tint"), 0x11949a0d },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Details, Detail12 } }, FName(TEXT("Scale"))), TEXT("Details[Detail_12].Scale"), 0x61e46fe8 },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Details, Detail012 } }, FName(TEXT("Scale"))), TEXT("Details[Detail_012].Scale"), 0x75256c20 },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Details, D0 } }, FName(TEXT("Scale"))), TEXT("Details[D0].Scale"), 0x836156f0 },
		{ MakeWriterString({}, Details), TEXT("Details"), 0xf66e8bec },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ Tan }, FEntityMetaDataRecordPathSegment{ Layers, Layer0 } }, FName(TEXT("Tint"))), TEXT("Tan.Layers[Layer_0].Tint"), 0x36d3d0e3 },
		{ MakeWriterString({ FEntityMetaDataRecordPathSegment{ MangledSlot } }, MangledParam), TEXT("__verse_0x1A2B3C4D_Tan.__verse_0x5E6F7A8B_Roughness"), 0x234f912a },
		{ FString(TEXT("Beige.Roughness")), TEXT("Beige.Roughness"), 0x85956667 },
		{ FString(TEXT("OldDetails[D0].Scale")), TEXT("OldDetails[D0].Scale"), 0x2026b2c1 },
		{ FString(TEXT("<no record rules>")), TEXT("<no record rules>"), 0x334941b0 },
	};
	for (const FCase& Case : Cases)
	{
		TestEqualSensitive(*FString::Printf(TEXT("'%s': the string is built byte for byte"), Case.Expected), Case.Text, FString(Case.Expected));
		const uint32 Hash = Generated::HashPropertyPath(Case.Text);
		AddInfo(FString::Printf(TEXT("pin '%s' = 0x%08x"), Case.Expected, Hash));
		TestEqual(*FString::Printf(TEXT("'%s': the saved hash is unchanged"), Case.Expected), Hash, Case.ExpectedHash);
		// Case does not reach the hash
		TestEqual(*FString::Printf(TEXT("'%s': upper case hashes the same"), Case.Expected), Generated::HashPropertyPath(Case.Text.ToUpper()), Hash);
	}

	// The same strings built from record paths, as the capture and stale-path collection build them: the path's text, then '.' and the
	// property (CollectUnrecordedSavedValues), and an element's suffix from the key's element name (AddRecordedPathHashes)
	const FEntityMetaDataRecordPath TanDirt{ FEntityMetaDataRecordPathSegment(Tan), FEntityMetaDataRecordPathSegment(Dirt) };
	TestEqualSensitive(TEXT("A path's text, '.', a property"), TanDirt.ToString() + TEXT(".") + TEXT("Tint"), FString(TEXT("Tan.Dirt.Tint")));
	const FEntityMetaDataRecordPath NumberedElement{ FEntityMetaDataRecordPathSegment(Details, Detail12) };
	TestEqualSensitive(TEXT("A numbered element's path text"), NumberedElement.ToString() + TEXT(".Scale"), FString(TEXT("Details[Detail_12].Scale")));
	TestEqualSensitive(TEXT("An element's suffix from its key"), FString(TEXT("OldDetails[")) + FEntityMetaDataRecordPath{ FEntityMetaDataRecordPathSegment(Details, D0) }.GetLast().Element.ToString() + TEXT("].Scale"), FString(TEXT("OldDetails[D0].Scale")));
	return true;
}

/**
 * The unrecorded saved values a capture lists, in order, for a component saved whole with no recorded property: every value its package
 * saves, in the component, in the subobject of a field and its own subobject, and in each element of an array of subobjects (two elements,
 * named as instancing names them, with a number suffix).
 *
 * Why: the list is saved (FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues) in the capture's walk order. A change in the walk, or
 * in how the writer builds a path's text, changes saved bytes.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled): an entity with an entity_metadata_nested_holder_component H overridden whole (root operation Replace), with rules registered
 * for the test that record none of its properties. Each hash is shown as the path it is the hash of (CollectPathTexts).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathPinsUnrecordedSavedValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.PathPins.UnrecordedSavedValues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathPinsUnrecordedSavedValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordPathPins;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UTEST_NOT_NULL("The nested test type entity_metadata_nested_holder_component", HolderClass);
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([]() -> const UClass* { return FindNestedTestClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty&) { return false; };
		return RecordRules;
	});

	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
	UTEST_NOT_NULL("The holder was added", Holder);
	FOverridableManager::Get().RestoreOverrideOperation(Holder, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);

	Tests::Hooks::FSimulatedSave Save(Entity);
	Record::FComponentLevel Level;
	UTEST_TRUE("Captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level));
	UTEST_TRUE("The level has a header", Level.Header.IsSet());

	TMap<uint32, FString> Texts;
	CollectPathTexts(*Holder, *Holder, FString(), Texts);
	TArray<FString> Listed;
	for (const uint32 Hash : Level.Header->UnrecordedSavedValues)
	{
		const FString* Text = Texts.Find(Hash);
		Listed.Add(Text != nullptr ? *Text : FString::Printf(TEXT("<unknown 0x%08x>"), Hash));
	}
	const FString ListedText = FString::Join(Listed, TEXT(" | "));
	AddInfo(FString::Printf(TEXT("pin list (%d): %s"), Listed.Num(), *ListedText));

	// Frozen from the build that joined record paths into names
	const FString Expected(TEXT("__verse_0x1AA261EE_Detail.__verse_0x9A5DA20F_Noise | __verse_0x027BC286_Details | __verse_0x31A8F10C_Value | __verse_0x1AA261EE_Detail | __verse_0x027BC286_Details[__verse_0x027BC286_Details_1___verse_0x027BC286_Details].__verse_0x9A5DA20F_Noise | __verse_0x027BC286_Details[__verse_0x027BC286_Details___verse_0x027BC286_Details].__verse_0x9A5DA20F_Noise"));
	TestEqualSensitive(TEXT("The unrecorded saved values, in order"), ListedText, Expected);
	return true;
}

/**
 * The payload bytes of a component whose array of subobjects holds two elements with recorded values, encoded alone over the class
 * defaults' level with fresh tables: the bytes after the versions header and the names table they use.
 *
 * Why: the generated payload struct names each element's field "Field[Element]", and the order of those fields is the order of their
 * tagged properties in the bytes. A change in how the generated struct orders its element fields changes saved bytes.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse): an entity with an
 * entity_metadata_nested_holder_component H whose two Details elements (as instancing gives them) have their Scale set to 2 and 3, and
 * whose Detail has its Scale set to 4, with rules recording every editable field of the test types.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathPinsElementPayloadBytesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.PathPins.ElementPayloadBytes", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathPinsElementPayloadBytesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordPathPins;
	using UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test type entity_metadata_nested_holder_component", HolderClass);
	UTEST_NOT_NULL("The nested test type entity_metadata_nested_detail", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FArrayProperty* DetailsField = CastField<FArrayProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Details")));
	const FDoubleProperty* ScaleField = CastField<FDoubleProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Scale")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_NOT_NULL("The holder test type has its field Details", DetailsField);
	UTEST_NOT_NULL("The detail test type has its field Scale", ScaleField);
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([]() -> const UClass* { return FindNestedTestClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
		return RecordRules;
	});

	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
	UTEST_NOT_NULL("The holder was added", Holder);
	const TArray<UObject*> Elements = GetElements(*DetailsField, *Holder);
	UTEST_TRUE("The holder's Details holds two elements", Elements.Num() == 2 && Elements[0] != nullptr && Elements[1] != nullptr);
	UObject* Detail = DetailField->GetObjectPropertyValue_InContainer(Holder);
	UTEST_NOT_NULL("The holder's Detail holds an object", Detail);
	const double Scales[] = { 2.0, 3.0 };
	for (int32 Index = 0; Index < 2; ++Index)
	{
		ScaleField->SetPropertyValue_InContainer(Elements[Index], Scales[Index]);
		MarkOverridden(*ScaleField, *Elements[Index]);
	}
	ScaleField->SetPropertyValue_InContainer(Detail, 4.0);
	MarkOverridden(*ScaleField, *Detail);

	const FMetaDataUseScope UseScope;
	Tests::Hooks::FSimulatedSave Save(Entity);
	Record::FComponentLevel Level;
	UTEST_TRUE("Captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level));
	UTEST_TRUE("The level has a header and a payload", Level.Header.IsSet() && Level.Payload.IsValid());
	const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(*HolderClass);
	UTEST_NOT_NULL("The class defaults' level", Defaults);
	FInstancedStruct PayloadParent;
	UTEST_TRUE("The defaults' payload converted into the level's payload struct", Record::ConvertPayload(*HolderClass, Defaults->Header.GetPtrOrNull(), Defaults->Payload, Level.Header.GetPtrOrNull(), PayloadParent) && PayloadParent.GetScriptStruct() == Level.Payload.GetScriptStruct());

	FTestRecordTables Tables;
	TArray<uint8> Bytes;
	UTEST_TRUE("Payload encoded", Record::EncodeStructDelta(*Level.Payload.GetScriptStruct(), Level.Payload.GetMutableMemory(), PayloadParent.GetMemory(), Level.PayloadOverrides, Tables.Tables, Bytes));

	// The body: the bytes after the versions header (which the engine's versions decide)
	FMemoryReader Reader(Bytes);
	Record::FStructDeltaHeader VersionsHeader;
	Record::SerializeStructDeltaHeader(Reader, VersionsHeader);
	UTEST_FALSE("The versions header reads", Reader.IsError());
	const int64 BodyStart = Reader.Tell();
	const TConstArrayView<uint8> Body = MakeArrayView(Bytes).RightChop(int32(BodyStart));
	const uint64 BodyHash = CityHash64(reinterpret_cast<const char*>(Body.GetData()), Body.Num());
	TStringBuilder<512> Names;
	for (int32 Index = 0; Index < Tables.NameTable.Num(); ++Index)
	{
		if (Index > 0)
		{
			Names << TEXT(',');
		}
		Tables.NameTable[Index].AppendString(Names);
	}
	TStringBuilder<1024> FieldOrder;
	AppendFieldOrder(*Level.Payload.GetScriptStruct(), FieldOrder);
	TStringBuilder<256> ElementNames;
	ElementNames << Elements[0]->GetName() << TEXT(',') << Elements[1]->GetName();
	AddInfo(FString::Printf(TEXT("pin elements: %s"), ElementNames.ToString()));
	AddInfo(FString::Printf(TEXT("pin body: %d bytes, CityHash64 0x%016llx"), Body.Num(), BodyHash));
	AddInfo(FString::Printf(TEXT("pin names: %s"), Names.ToString()));
	AddInfo(FString::Printf(TEXT("pin fields: %s"), FieldOrder.ToString()));

	// Frozen from the build that joined record paths into names
	TestEqual(TEXT("The body's size"), Body.Num(), 212);
	TestEqual(TEXT("The body's bytes (CityHash64)"), BodyHash, uint64(0x4d93e7671f952dc6ull));
	TestEqualSensitive(TEXT("The names table, in order"), FString(Names.ToView()), FString(TEXT("__verse_0x1AA261EE_Detail,StructProperty,EntityMetaDataGeneratedStruct_7C2E9A41,__verse_0xA376805D_Scale,DoubleProperty,None,__verse_0x027BC286_Details[__verse_0x027BC286_Details_1___verse_0x027BC286_Details],__verse_0x027BC286_Details[__verse_0x027BC286_Details___verse_0x027BC286_Details]")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
