// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelMapValueTestsPrivate
{

const TCHAR* MapSnippet = TEXT(R"(
	map_kind<public> := enum{Red, Green}

	map_item<public> := class<concrete>:
	    N<public>:int = 1

	map_holder<public> := class<concrete>:
	    Table<public>:[int]int = map{1 => 10}

	map_subject<public> := class:
	    Names<public>:[int]string = map{1 => "a", 2 => "b"}
	    Empty<public>:[string]int = map{}
	    Twice<public>:[int]int = map{1 => 2, 1 => 3}
	    ByKind<public>:[map_kind]float = map{map_kind.Red => 1.0}
	    Lists<public>:[int][]int = map{1 => array{2, 3}}
	    Items<public>:[int]map_item = map{7 => map_item{N := 4}}
	    var Mutable<public>:[int]logic = map{1 => true}
	    Missing<public>:[int]int
	    Many<public>:[][int]int = array{map{1 => 1}}
	    Maybe<public>:?[int]int = option{map{5 => 6}}
	    Holder<public>:map_holder = map_holder{Table := map{2 => 20}}
)");

TSharedPtr<FVerseCodeModelMapValue> GetMap(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelMapValue>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelMapValue> GetNestedMap(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	const TSharedPtr<FVerseCodeModelCompositeValue> Composite = Field.IsValid() ? CastNode<FVerseCodeModelCompositeValue>(Field->GetMutableValue().Pin()) : nullptr;
	if (const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Composite))
	{
		return CastNode<FVerseCodeModelMapValue>(Archetype->GetMutableElementValueByName(TEXT("Table")).Pin());
	}
	return Composite.IsValid() ? CastNode<FVerseCodeModelMapValue>(Composite->GetMutableElementValue(0).Pin()) : nullptr;
}

int64 GetIntKey(const TSharedPtr<FVerseCodeModelMapValue>& Map, int32 Index)
{
	const TSharedPtr<const FVerseCodeModelIntValue> Int = Map.IsValid() ? CastNode<FVerseCodeModelIntValue>(Map->GetEntryKey(Index).Pin()) : nullptr;
	return Int.IsValid() ? Int->GetValue() : INDEX_NONE;
}

int64 GetIntValue(const TSharedPtr<FVerseCodeModelMapValue>& Map, int32 Index)
{
	const TSharedPtr<const FVerseCodeModelIntValue> Int = Map.IsValid() ? CastNode<FVerseCodeModelIntValue>(Map->GetEntryValue(Index).Pin()) : nullptr;
	return Int.IsValid() ? Int->GetValue() : INDEX_NONE;
}

FString GetStringValue(const TSharedPtr<FVerseCodeModelMapValue>& Map, int32 Index)
{
	const TSharedPtr<const FVerseCodeModelStringValue> String = Map.IsValid() ? CastNode<FVerseCodeModelStringValue>(Map->GetEntryValue(Index).Pin()) : nullptr;
	return String.IsValid() ? String->GetValue() : FString(TEXT("<none>"));
}

} // namespace VerseCodeModelMapValueTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The type: a terminal with its key and value types as operands, under any former, written and parsed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMapTypeTest, "System.VerseCodeModel.Map.Type", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMapTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelMapValueTestsPrivate;

	const UE::Core::FVersePath KindPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_kind"));
	const UE::Core::FVersePath ItemPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_item"));
	const FVerseCodeModelType Names = FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::String());

	TestTrue(TEXT("A map's kind"), Names.GetKind() == EVerseCodeModelTypeKind::Map);
	TestTrue(TEXT("Its key type"), Names.GetKeyType() == FVerseCodeModelType::Int());
	TestTrue(TEXT("Its value type"), Names.GetValueType() == FVerseCodeModelType::String());
	TestFalse(TEXT("Another kind has no key type"), FVerseCodeModelType::Int().GetKeyType().IsValid());
	TestTrue(TEXT("Nor type arguments or elements"), Names.GetTypeArguments().IsEmpty() && Names.GetElementTypes().IsEmpty());
	TestEqual(TEXT("Displayed as Verse spells it"), Names.ToDisplayText(), FString(TEXT("[int]string")));
	TestEqual(TEXT("Under formers"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Int()))).ToDisplayText(), FString(TEXT("[][int][]int")));
	TestFalse(TEXT("Invalid with an invalid key"), FVerseCodeModelType::Map(FVerseCodeModelType(), FVerseCodeModelType::Int()).IsValid());
	TestFalse(TEXT("Unsupported with an unsupported value"), FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Unsupported(TEXT("any"))).IsSupported());

	const FVerseCodeModelTestScope Scope(MapSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_subject"));
	const auto Parses = [this, &CodeModel, &SubjectPath](const TCHAR* Text, const FVerseCodeModelType& Expected)
	{
		const TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(Text, SubjectPath);
		TestTrue(FString::Printf(TEXT("'%s' parses as '%s'"), Text, *Expected.ToDisplayText()), Type.IsSet() && *Type == Expected);
	};
	Parses(TEXT("[int]string"), Names);
	Parses(TEXT("[map_kind]float"), FVerseCodeModelType::Map(FVerseCodeModelType::Named(KindPath), FVerseCodeModelType::Float()));
	Parses(TEXT("[int][]int"), FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Int())));
	Parses(TEXT("[][int]int"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Int())));
	Parses(TEXT("?[?int]map_item"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Map(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()), FVerseCodeModelType::Named(ItemPath))));

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("map_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const auto TestType = [this, &Class](const TCHAR* FieldName, const FVerseCodeModelType& Expected)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		TestTrue(FString::Printf(TEXT("%s is declared as %s"), FieldName, *Expected.ToDisplayText()), Field.IsValid() && Field->GetType() == Expected);
	};
	TestType(TEXT("Names"), Names);
	TestType(TEXT("ByKind"), FVerseCodeModelType::Map(FVerseCodeModelType::Named(KindPath), FVerseCodeModelType::Float()));
	TestType(TEXT("Lists"), FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Int())));
	TestType(TEXT("Many"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Int())));
	TestType(TEXT("Maybe"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Int())));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// `map{k => v}` reads as entries of a key and a value, in the source's order, equal keys included.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMapReadTest, "System.VerseCodeModel.Map.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMapReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelMapValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(MapSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("map_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelMapValue> Names = GetMap(*Class, TEXT("Names")); TestNotNull(TEXT("Names is a map"), Names.Get()))
	{
		TestEqual(TEXT("Two entries"), Names->GetElementNum(), 2);
		TestTrue(TEXT("In the source's order"), GetIntKey(Names, 0) == 1 && GetStringValue(Names, 0) == TEXT("a") && GetIntKey(Names, 1) == 2 && GetStringValue(Names, 1) == TEXT("b"));
		const TSharedPtr<const FVerseCodeModelTupleValue> Entry = CastNode<FVerseCodeModelTupleValue>(Names->GetElementValue(0).Pin());
		TestTrue(TEXT("An entry is a tuple of the key and the value"), Entry.IsValid() && Entry->GetDeclaredType() == FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::String() }));
		TestTrue(TEXT("The key is declared as the key type"), Names->GetEntryKey(0).Pin()->GetDeclaredType() == FVerseCodeModelType::Int());
		TestEqual(TEXT("Displayed as Verse spells it"), Names->ToDisplayString(), FString(TEXT("map{1 => \"a\", 2 => \"b\"}")));
		TestTrue(TEXT("The default entry is of the key and value types"), Names->GetDefaultEntry().GetElementValue(0).Pin()->IsA<FVerseCodeModelIntValue>() && Names->GetDefaultEntry().GetElementValue(1).Pin()->IsA<FVerseCodeModelStringValue>());
		const TOptional<FVerseCodeModelNodePath> ValuePath = Names->GetEntryValue(1).Pin()->GetNodePath();
		TestTrue(TEXT("A value is reached as Names.1.1"), ValuePath.IsSet() && ValuePath->ToString() == TEXT("Names.1.1"));
		TestFalse(TEXT("Not modified"), Names->IsModified());
		TestTrue(TEXT("Writable"), Names->CanInstantiate());
	}

	const TSharedPtr<FVerseCodeModelMapValue> Empty = GetMap(*Class, TEXT("Empty"));
	TestTrue(TEXT("An empty map"), Empty.IsValid() && Empty->GetElementNum() == 0);

	const TSharedPtr<FVerseCodeModelMapValue> Twice = GetMap(*Class, TEXT("Twice"));
	TestTrue(TEXT("Equal keys are kept as written"), Twice.IsValid() && Twice->GetElementNum() == 2 && GetIntKey(Twice, 0) == 1 && GetIntKey(Twice, 1) == 1 && GetIntValue(Twice, 1) == 3);

	const TSharedPtr<FVerseCodeModelMapValue> ByKind = GetMap(*Class, TEXT("ByKind"));
	const TSharedPtr<const FVerseCodeModelReferenceValue> KindKey = ByKind.IsValid() ? CastNode<FVerseCodeModelReferenceValue>(ByKind->GetEntryKey(0).Pin()) : nullptr;
	TestTrue(TEXT("An enumerator key"), KindKey.IsValid() && KindKey->GetReferencedVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_kind/Red")));

	const TSharedPtr<FVerseCodeModelMapValue> Lists = GetMap(*Class, TEXT("Lists"));
	const TSharedPtr<const FVerseCodeModelArrayValue> List = Lists.IsValid() ? CastNode<FVerseCodeModelArrayValue>(Lists->GetEntryValue(0).Pin()) : nullptr;
	TestTrue(TEXT("An array value"), List.IsValid() && List->GetElementNum() == 2);

	const TSharedPtr<FVerseCodeModelMapValue> Items = GetMap(*Class, TEXT("Items"));
	TestTrue(TEXT("An archetype value"), Items.IsValid() && Items->GetEntryValue(0).Pin()->IsA<FVerseCodeModelArchetypeValue>());

	const TSharedPtr<FVerseCodeModelMapValue> Mutable = GetMap(*Class, TEXT("Mutable"));
	TestTrue(TEXT("A var field"), Mutable.IsValid() && Mutable->GetElementNum() == 1);

	const TSharedPtr<FVerseCodeModelMapValue> Missing = GetMap(*Class, TEXT("Missing"));
	TestTrue(TEXT("A field with no initializer holds an empty map"), Missing.IsValid() && Missing->GetElementNum() == 0);

	TestEqual(TEXT("A map in an array"), GetIntValue(GetNestedMap(*Class, TEXT("Many")), 0), int64(1));
	TestEqual(TEXT("A map in an option"), GetIntValue(GetNestedMap(*Class, TEXT("Maybe")), 0), int64(6));
	TestEqual(TEXT("A map as an archetype member"), GetIntValue(GetNestedMap(*Class, TEXT("Holder")), 0), int64(20));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Add, remove, reorder, change a key, change a value: all the way round; a declaration left alone; a build
// that discards an unsaved edit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMapRoundTripTest, "System.VerseCodeModel.Map.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMapRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelMapValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(MapSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("map_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString Unedited;
	if (Scope.RegenerateSource(*this, TEXT("map_subject"), Unedited))
	{
		TestEqual(TEXT("With no edit the source is written back as it was"), StripWhitespace(Unedited), StripWhitespace(CodeModel.Source().GetSourceText(Class->GetVersePath())));
	}

	const TSharedPtr<FVerseCodeModelMapValue> Names = GetMap(*Class, TEXT("Names"));
	const TSharedPtr<FVerseCodeModelMapValue> Empty = GetMap(*Class, TEXT("Empty"));
	const TSharedPtr<FVerseCodeModelMapValue> Twice = GetMap(*Class, TEXT("Twice"));
	const TSharedPtr<FVerseCodeModelMapValue> Items = GetMap(*Class, TEXT("Items"));
	const TSharedPtr<FVerseCodeModelMapValue> Mutable = GetMap(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelMapValue> Missing = GetMap(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelMapValue> InArray = GetNestedMap(*Class, TEXT("Many"));
	const TSharedPtr<FVerseCodeModelMapValue> InOption = GetNestedMap(*Class, TEXT("Maybe"));
	const TSharedPtr<FVerseCodeModelMapValue> Member = GetNestedMap(*Class, TEXT("Holder"));
	if (!Names || !Empty || !Twice || !Items || !Mutable || !Missing || !InArray || !InOption || !Member)
	{
		AddError(TEXT("A field of the snippet is missing or of another kind."));
		return false;
	}

	// Refusals.
	TestFalse(TEXT("An entry past the end is refused"), Names->InsertEntry(3).IsValid());
	TestFalse(TEXT("Removing an entry that is not there is refused"), Names->RemoveEntryAt(2).bOk);
	TestFalse(TEXT("Moving to a position that is not there is refused"), Names->MoveEntry(0, 2).bOk);
	TestFalse(TEXT("Nothing refused changed the map"), Names->IsModified());

	// Reorder, then change a key and a value.
	TestTrue(TEXT("Moved"), Names->MoveEntry(1, 0).bOk);
	TestTrue(TEXT("Moving modifies the map"), Names->IsModified());
	TestTrue(TEXT("A key changed"), CastNode<FVerseCodeModelIntValue>(Names->GetMutableEntryKey(1).Pin())->SetValue(5).bOk);
	TestTrue(TEXT("A value changed"), CastNode<FVerseCodeModelStringValue>(Names->GetMutableEntryValue(0).Pin())->SetValue(TEXT("B")).bOk);

	// Add to an empty map.
	if (const TSharedPtr<FVerseCodeModelTupleValue> Added = Empty->AddEntry().Pin(); TestNotNull(TEXT("An entry is added"), Added.Get()))
	{
		TestTrue(TEXT("Made from the default entry"), Added->GetElementValue(0).Pin()->IsA<FVerseCodeModelStringValue>());
		CastNode<FVerseCodeModelStringValue>(Added->GetMutableElementValue(0).Pin())->SetValue(TEXT("k"));
		CastNode<FVerseCodeModelIntValue>(Added->GetMutableElementValue(1).Pin())->SetValue(9);
	}

	// Remove one of two equal keys.
	TestTrue(TEXT("Removed"), Twice->RemoveEntryAt(0).bOk);
	// An entry inserted before a source entry, with a key equal to another's, which the model accepts.
	if (const TSharedPtr<FVerseCodeModelTupleValue> Inserted = Mutable->InsertEntry(0).Pin(); TestNotNull(TEXT("An entry is inserted"), Inserted.Get()))
	{
		CastNode<FVerseCodeModelIntValue>(Inserted->GetMutableElementValue(0).Pin())->SetValue(1);
	}

	CastNode<FVerseCodeModelArchetypeValue>(Items->GetMutableEntryValue(0).Pin())->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("N"), 8);
	CastNode<FVerseCodeModelIntValue>(Missing->AddEntry().Pin()->GetMutableElementValue(1).Pin())->SetValue(4);
	CastNode<FVerseCodeModelIntValue>(InArray->GetMutableEntryValue(0).Pin())->SetValue(11);
	CastNode<FVerseCodeModelIntValue>(InOption->GetMutableEntryKey(0).Pin())->SetValue(55);
	Member->AddEntry();

	TestEqual(TEXT("Exported as Verse"), StripWhitespace(Names->ExportVerseText().Get(FString())), FString(TEXT("map{2=>\"B\",5=>\"a\"}")));

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("map_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("Reordered, a key and a value changed: %s"), *Source), Stripped.Contains(TEXT("Names<public>:[int]string=map{2=>\"B\",5=>\"a\"}")));
	TestTrue(TEXT("An entry added to an empty map"), Stripped.Contains(TEXT("Empty<public>:[string]int=map{\"k\"=>9}")));
	TestTrue(TEXT("One of two equal keys removed"), Stripped.Contains(TEXT("Twice<public>:[int]int=map{1=>3}")));
	TestTrue(TEXT("An archetype value's member"), Stripped.Contains(TEXT("Items<public>:[int]map_item=map{7=>map_item{N:=8}}")));
	TestTrue(TEXT("The var field, an equal key inserted first"), Stripped.Contains(TEXT("varMutable<public>:[int]logic=map{1=>false,1=>true}")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:[int]int=map{0=>4}")));
	TestTrue(TEXT("A map in an array"), Stripped.Contains(TEXT("Many<public>:[][int]int=array{map{1=>11}}")));
	TestTrue(TEXT("A map in an option"), Stripped.Contains(TEXT("Maybe<public>:?[int]int=option{map{55=>6}}")));
	TestTrue(TEXT("A map as an archetype member"), Stripped.Contains(TEXT("Holder<public>:map_holder=map_holder{Table:=map{2=>20,0=>0}}")));
	TestTrue(TEXT("Untouched declarations stay"), Stripped.Contains(TEXT("ByKind<public>:[map_kind]float=map{map_kind.Red=>1.0}")) && Stripped.Contains(TEXT("Lists<public>:[int][]int=map{1=>array{2,3}}")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	const TSharedPtr<FVerseCodeModelMapValue> RereadNames = GetMap(*Class, TEXT("Names"));
	TestTrue(TEXT("Names reads back"), GetIntKey(RereadNames, 0) == 2 && GetStringValue(RereadNames, 0) == TEXT("B") && GetIntKey(RereadNames, 1) == 5);
	const TSharedPtr<FVerseCodeModelMapValue> RereadMutable = GetMap(*Class, TEXT("Mutable"));
	TestTrue(TEXT("The equal keys read back as written"), RereadMutable.IsValid() && RereadMutable->GetElementNum() == 2 && GetIntKey(RereadMutable, 1) == 1);
	TestEqual(TEXT("The option's map"), GetIntKey(GetNestedMap(*Class, TEXT("Maybe")), 0), int64(55));

	// An edit a build of the unsaved sources discards.
	GetMap(*Class, TEXT("Names"))->RemoveEntryAt(0);
	if (TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		TestEqual(TEXT("The build puts the source's entries back"), GetMap(*Class, TEXT("Names"))->GetElementNum(), 2);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Built from its type alone, imported as text, and renamed with the class its value type names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMapTextTest, "System.VerseCodeModel.Map.UnauthoredTextAndRename", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMapTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelMapValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(MapSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_subject"));
	const UE::Core::FVersePath ItemPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_item"));

	const TSharedPtr<FVerseCodeModelMapValue> Unauthored = CastNode<FVerseCodeModelMapValue>(
		CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Map(FVerseCodeModelType::String(), FVerseCodeModelType::Named(ItemPath))));
	TestTrue(TEXT("An unauthored map is empty"), Unauthored.IsValid() && Unauthored->GetElementNum() == 0);
	TestTrue(TEXT("With an archetype for a new entry's value"), Unauthored.IsValid() && Unauthored->GetDefaultEntry().GetElementValue(1).Pin()->IsA<FVerseCodeModelArchetypeValue>());
	const TSharedPtr<FVerseCodeModelValue> OfAny = CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Unsupported(TEXT("any"))));
	TestTrue(TEXT("A map of a value with no value is unsupported"), OfAny.IsValid() && OfAny->IsA<FVerseCodeModelUnsupportedValue>());

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("map_subject"));
	const TSharedPtr<FVerseCodeModelMapValue> Names = Class.IsValid() ? GetMap(*Class, TEXT("Names")) : nullptr;
	if (TestNotNull(TEXT("Names"), Names.Get()))
	{
		TestTrue(TEXT("map{3 => \"c\"} imports"), Names->ImportVerseText(TEXT("map{3 => \"c\", 4 => \"d\"}")).bOk);
		TestTrue(TEXT("Into its entries"), Names->GetElementNum() == 2 && GetIntKey(Names, 0) == 3 && GetStringValue(Names, 1) == TEXT("d"));
		TestTrue(TEXT("map{} imports"), Names->ImportVerseText(TEXT("map{}")).bOk && Names->GetElementNum() == 0);
		TestFalse(TEXT("A value of another kind does not"), Names->CanImportVerseText(TEXT("map{3 => 4}")).bOk);
		TestFalse(TEXT("Nor an array"), Names->CanImportVerseText(TEXT("array{}")).bOk);
	}

	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:[string]int = map{\"x\" => 1}")).Pin();
	if (TestNotNull(TEXT("A map field imports"), Extra.Get()))
	{
		const TSharedPtr<FVerseCodeModelMapValue> Map = Extra.IsValid() ? CastNode<FVerseCodeModelMapValue>(Extra->GetMutableValue().Pin()) : nullptr;
		TestTrue(TEXT("Holding its entry"), Map.IsValid() && Map->GetElementNum() == 1 && GetIntValue(Map, 0) == 1);
	}

	// Renaming the class the value type names.
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("map_thing"));
	TestEqual(TEXT("Renamed"), CodeModel.RenameClass(ItemPath, TEXT("map_thing")), NewPath);
	const TSharedPtr<FVerseCodeModelMapValue> Items = Class.IsValid() ? GetMap(*Class, TEXT("Items")) : nullptr;
	if (TestNotNull(TEXT("Items"), Items.Get()))
	{
		TestTrue(TEXT("The value type follows"), Items->GetDeclaredType() == FVerseCodeModelType::Map(FVerseCodeModelType::Int(), FVerseCodeModelType::Named(NewPath)));
		const TSharedPtr<const FVerseCodeModelArchetypeValue> Archetype = CastNode<FVerseCodeModelArchetypeValue>(Items->GetEntryValue(0).Pin());
		TestTrue(TEXT("So does the archetype value"), Archetype.IsValid() && Archetype->GetTypeVersePath() == NewPath);
		const FVerseCodeModelArchetypeValue* DefaultValue = CastNode<FVerseCodeModelArchetypeValue>(Items->GetDefaultEntry().GetElementValue(1).Pin().Get());
		TestTrue(TEXT("And the value a new entry starts from"), DefaultValue != nullptr && DefaultValue->GetTypeVersePath() == NewPath);
		TestFalse(TEXT("Without counting as an edit"), Items->IsModified());
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("map_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(*FString::Printf(TEXT("The map is respelled: %s"), *Source), Stripped.Contains(TEXT("Items<public>:[int]map_thing=map{7=>map_thing{N:=4}}")));
		TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("map_item")));
		TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
