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
namespace VerseCodeModelTupleValueTestsPrivate
{

const TCHAR* TupleSnippet = TEXT(R"(
	tup_item<public> := class<concrete>:
	    N<public>:int = 1

	tup_holder<public> := class<concrete>:
	    P<public>:tuple(int, string) = (1, "a")

	tup_subject<public> := class:
	    Pair<public>:tuple(int, float) = (1, 2.0)
	    Nested<public>:tuple(int, tuple(int, logic)) = (1, (2, true))
	    Many<public>:[]tuple(int, int) = array{(1, 2)}
	    var Mutable<public>:tuple(int, string) = (3, "c")
	    Missing<public>:tuple(int, float)
	    Empty<public>:tuple() = ()
	    Item<public>:tuple(tup_item, int) = (tup_item{N := 2}, 3)
	    Maybe<public>:?tuple(int, int) = option{(4, 5)}
	    Holder<public>:tup_holder = tup_holder{P := (3, "b")}
	    Single<public>:tuple(int)
)");

TSharedPtr<FVerseCodeModelTupleValue> GetTuple(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelTupleValue>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelTupleValue> GetMemberTuple(const FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(TEXT("Holder")).Pin();
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Field.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Archetype.IsValid() ? CastNode<FVerseCodeModelTupleValue>(Archetype->GetMutableElementValueByName(TEXT("P")).Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelTupleValue> GetElementTuple(const FVerseCodeModelClass& Class, const TCHAR* FieldName, int32 Index)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	const TSharedPtr<FVerseCodeModelCompositeValue> Composite = Field.IsValid() ? CastNode<FVerseCodeModelCompositeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Composite.IsValid() ? CastNode<FVerseCodeModelTupleValue>(Composite->GetMutableElementValue(Index).Pin()) : nullptr;
}

template <typename TValueClass>
TSharedPtr<TValueClass> GetElement(const TSharedPtr<FVerseCodeModelTupleValue>& Tuple, int32 Index)
{
	return Tuple.IsValid() ? CastNode<TValueClass>(Tuple->GetMutableElementValue(Index).Pin()) : nullptr;
}

int64 GetIntElement(const TSharedPtr<FVerseCodeModelTupleValue>& Tuple, int32 Index)
{
	const TSharedPtr<FVerseCodeModelIntValue> Int = GetElement<FVerseCodeModelIntValue>(Tuple, Index);
	return Int.IsValid() ? Int->GetValue() : INDEX_NONE;
}

} // namespace VerseCodeModelTupleValueTestsPrivate

// -----------------------------------------------------------------------------------------------------
// The type: one terminal with its element types as operands, under any former, written and parsed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTupleTypeTest, "System.VerseCodeModel.Tuple.Type", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTupleTypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelTupleValueTestsPrivate;

	const UE::Core::FVersePath ItemPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_item"));
	const FVerseCodeModelType Pair = FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Float() });

	TestTrue(TEXT("A tuple's kind"), Pair.GetKind() == EVerseCodeModelTypeKind::Tuple);
	TestEqual(TEXT("Its elements"), Pair.GetElementTypes().Num(), 2);
	TestTrue(TEXT("In order"), Pair.GetElementTypes()[0] == FVerseCodeModelType::Int() && Pair.GetElementTypes()[1] == FVerseCodeModelType::Float());
	TestTrue(TEXT("A tuple has no type arguments"), Pair.GetTypeArguments().IsEmpty());
	TestTrue(TEXT("A parametric type has no element types"), FVerseCodeModelType::Named(ItemPath, { FVerseCodeModelType::Int() }).GetElementTypes().IsEmpty());
	TestEqual(TEXT("Displayed as Verse spells it"), Pair.ToDisplayText(), FString(TEXT("tuple(int, float)")));
	TestEqual(TEXT("The empty tuple"), FVerseCodeModelType::Tuple({}).ToDisplayText(), FString(TEXT("tuple()")));
	TestTrue(TEXT("Valid"), Pair.IsValid() && Pair.IsSupported());
	TestFalse(TEXT("Invalid with an invalid element"), FVerseCodeModelType::Tuple({ FVerseCodeModelType() }).IsValid());
	TestFalse(TEXT("Unsupported with an unsupported element"), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Unsupported(TEXT("any")) }).IsSupported());
	TestTrue(TEXT("Equal by its elements"), Pair == FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Float() }));
	TestTrue(TEXT("Not equal with other elements"), Pair != FVerseCodeModelType::Tuple({ FVerseCodeModelType::Float(), FVerseCodeModelType::Int() }));
	const FVerseCodeModelType ArrayOfPairs = FVerseCodeModelType::ArrayOf(Pair);
	TestTrue(TEXT("Under a former the terminal is the tuple"), ArrayOfPairs.GetKind() == EVerseCodeModelTypeKind::Array && ArrayOfPairs.GetTerminalKind() == EVerseCodeModelTypeKind::Tuple && ArrayOfPairs.GetElementTypes().Num() == 2);
	TestEqual(TEXT("And displays so"), ArrayOfPairs.ToDisplayText(), FString(TEXT("[]tuple(int, float)")));

	const FVerseCodeModelTestScope Scope(TupleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_subject"));
	const auto Parses = [this, &CodeModel, &SubjectPath](const TCHAR* Text, const FVerseCodeModelType& Expected)
	{
		const TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(Text, SubjectPath);
		TestTrue(FString::Printf(TEXT("'%s' parses as '%s'"), Text, *Expected.ToDisplayText()), Type.IsSet() && *Type == Expected);
	};
	Parses(TEXT("tuple(int, float)"), Pair);
	Parses(TEXT("tuple()"), FVerseCodeModelType::Tuple({}));
	Parses(TEXT("[]tuple(tup_item, ?int)"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Tuple({ FVerseCodeModelType::Named(ItemPath), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Int()) })));
	Parses(TEXT("tuple(int, tuple(int, logic))"), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Logic() }) }));

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("tup_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const auto TestType = [this, &Class](const TCHAR* FieldName, const FVerseCodeModelType& Expected)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class->GetField(FieldName).Pin();
		TestTrue(FString::Printf(TEXT("%s is declared as %s"), FieldName, *Expected.ToDisplayText()), Field.IsValid() && Field->GetType() == Expected);
	};
	TestType(TEXT("Pair"), Pair);
	TestType(TEXT("Nested"), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Logic() }) }));
	TestType(TEXT("Many"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Int() })));
	TestType(TEXT("Empty"), FVerseCodeModelType::Tuple({}));
	TestType(TEXT("Item"), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Named(ItemPath), FVerseCodeModelType::Int() }));
	TestType(TEXT("Single"), FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int() }));

	// A tuple of one element is a type, but nothing spells its value.
	if (const TSharedPtr<const FVerseCodeModelField> Single = Class->GetField(TEXT("Single")).Pin())
	{
		TestTrue(TEXT("A tuple of one element holds an unsupported value"), Single->GetValue().Pin()->IsA<FVerseCodeModelUnsupportedValue>());
	}
	const TSharedPtr<FVerseCodeModelValue> UnauthoredSingle = CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int() }));
	TestTrue(TEXT("And so does one built from its type"), UnauthoredSingle.IsValid() && UnauthoredSingle->IsA<FVerseCodeModelUnsupportedValue>());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// `(x, y)` reads as a tuple with one child per element, at every depth.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTupleReadTest, "System.VerseCodeModel.Tuple.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTupleReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelTupleValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(TupleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("tup_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelTupleValue> Pair = GetTuple(*Class, TEXT("Pair")); TestNotNull(TEXT("Pair is a tuple"), Pair.Get()))
	{
		TestEqual(TEXT("Two elements"), Pair->GetElementNum(), 2);
		TestEqual(TEXT("The first"), GetIntElement(Pair, 0), int64(1));
		const TSharedPtr<FVerseCodeModelFloatValue> Second = GetElement<FVerseCodeModelFloatValue>(Pair, 1);
		TestTrue(TEXT("The second"), Second.IsValid() && Second->GetValue() == 2.0);
		TestTrue(TEXT("Each element is declared as its element type"), Second.IsValid() && Second->GetDeclaredType() == FVerseCodeModelType::Float());
		TestEqual(TEXT("Named by position"), Pair->GetElementName(1), FName(TEXT("1")));
		TestEqual(TEXT("Found by its name"), Pair->GetElementIndex(TEXT("1")), 1);
		TestEqual(TEXT("Displayed as Verse spells it"), Pair->ToDisplayString(), FString(TEXT("(1, 2.0)")));
		TestTrue(TEXT("Writable"), Pair->CanInstantiate());
		TestFalse(TEXT("Not modified"), Pair->IsModified());
		const TOptional<FVerseCodeModelNodePath> SecondPath = Second.IsValid() ? Second->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
		TestTrue(TEXT("An element is reached as Pair.1"), SecondPath.IsSet() && SecondPath->ToString() == TEXT("Pair.1"));
	}

	const TSharedPtr<FVerseCodeModelTupleValue> Inner = GetElement<FVerseCodeModelTupleValue>(GetTuple(*Class, TEXT("Nested")), 1);
	TestTrue(TEXT("A nested tuple"), Inner.IsValid() && GetIntElement(Inner, 0) == 2 && GetElement<FVerseCodeModelLogicValue>(Inner, 1).IsValid());

	const TSharedPtr<FVerseCodeModelTupleValue> First = GetElementTuple(*Class, TEXT("Many"), 0);
	TestTrue(TEXT("A tuple in an array"), First.IsValid() && GetIntElement(First, 0) == 1 && GetIntElement(First, 1) == 2);

	const TSharedPtr<FVerseCodeModelTupleValue> Mutable = GetTuple(*Class, TEXT("Mutable"));
	TestTrue(TEXT("A var field"), Mutable.IsValid() && GetIntElement(Mutable, 0) == 3);

	const TSharedPtr<FVerseCodeModelTupleValue> Missing = GetTuple(*Class, TEXT("Missing"));
	TestTrue(TEXT("A field with no initializer holds the elements' defaults"), Missing.IsValid() && GetIntElement(Missing, 0) == 0 && GetElement<FVerseCodeModelFloatValue>(Missing, 1).IsValid());

	const TSharedPtr<FVerseCodeModelTupleValue> Empty = GetTuple(*Class, TEXT("Empty"));
	TestTrue(TEXT("The empty tuple"), Empty.IsValid() && Empty->GetElementNum() == 0 && Empty->ToDisplayString() == TEXT("()"));

	const TSharedPtr<FVerseCodeModelTupleValue> Item = GetTuple(*Class, TEXT("Item"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = GetElement<FVerseCodeModelArchetypeValue>(Item, 0);
	TestTrue(TEXT("An archetype element"), Archetype.IsValid() && Archetype->GetTypeVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_item")));

	const TSharedPtr<FVerseCodeModelTupleValue> InOption = GetElementTuple(*Class, TEXT("Maybe"), 0);
	TestTrue(TEXT("A tuple in an option"), InOption.IsValid() && GetIntElement(InOption, 1) == 5);

	const TSharedPtr<FVerseCodeModelTupleValue> Member = GetMemberTuple(*Class);
	TestTrue(TEXT("An archetype member"), Member.IsValid() && GetIntElement(Member, 0) == 3);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Element edits all the way round, a declaration left alone, and a build that discards an unsaved edit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTupleRoundTripTest, "System.VerseCodeModel.Tuple.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTupleRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelTupleValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(TupleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("tup_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString Unedited;
	if (Scope.RegenerateSource(*this, TEXT("tup_subject"), Unedited))
	{
		TestEqual(TEXT("With no edit the source is written back as it was"), StripWhitespace(Unedited), StripWhitespace(CodeModel.Source().GetSourceText(Class->GetVersePath())));
	}

	const TSharedPtr<FVerseCodeModelTupleValue> Pair = GetTuple(*Class, TEXT("Pair"));
	const TSharedPtr<FVerseCodeModelTupleValue> Nested = GetTuple(*Class, TEXT("Nested"));
	const TSharedPtr<FVerseCodeModelTupleValue> Mutable = GetTuple(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelTupleValue> Missing = GetTuple(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelTupleValue> Item = GetTuple(*Class, TEXT("Item"));
	const TSharedPtr<FVerseCodeModelTupleValue> InOption = GetElementTuple(*Class, TEXT("Maybe"), 0);
	const TSharedPtr<FVerseCodeModelTupleValue> Member = GetMemberTuple(*Class);
	const TSharedPtr<FVerseCodeModelField> ManyField = Class->GetMutableField(TEXT("Many")).Pin();
	const TSharedPtr<FVerseCodeModelArrayValue> Many = ManyField.IsValid() ? CastNode<FVerseCodeModelArrayValue>(ManyField->GetMutableValue().Pin()) : nullptr;
	if (!Pair || !Nested || !Mutable || !Missing || !Item || !InOption || !Member || !Many)
	{
		AddError(TEXT("A field of the snippet is missing or of another kind."));
		return false;
	}

	TestTrue(TEXT("An element is set"), Pair->TrySetElementValue<FVerseCodeModelIntValue>(0, 7).bOk);
	TestTrue(TEXT("Which modifies the tuple"), Pair->IsModified());
	TestEqual(TEXT("Exported as Verse"), StripWhitespace(Pair->ExportVerseText().Get(FString())), FString(TEXT("(7,2.0)")));
	GetElement<FVerseCodeModelLogicValue>(GetElement<FVerseCodeModelTupleValue>(Nested, 1), 1)->SetValue(false);
	GetElement<FVerseCodeModelStringValue>(Mutable, 1)->SetValue(TEXT("d"));
	GetElement<FVerseCodeModelFloatValue>(Missing, 1)->SetValue(1.5);
	GetElement<FVerseCodeModelArchetypeValue>(Item, 0)->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("N"), 9);
	InOption->TrySetElementValue<FVerseCodeModelIntValue>(1, 6);
	Member->TrySetElementValue<FVerseCodeModelStringValue>(1, TEXT("e"));
	const TSharedPtr<FVerseCodeModelTupleValue> Added = CastNode<FVerseCodeModelTupleValue>(Many->AddElement().Pin());
	if (TestNotNull(TEXT("A tuple element is added"), Added.Get()))
	{
		TestTrue(TEXT("Made from the elements' defaults"), GetIntElement(Added, 0) == 0 && GetIntElement(Added, 1) == 0);
		Added->TrySetElementValue<FVerseCodeModelIntValue>(1, 8);
	}

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("tup_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("An element patched: %s"), *Source), Stripped.Contains(TEXT("Pair<public>:tuple(int,float)=(7,2.0)")));
	TestTrue(TEXT("Inside a nested tuple"), Stripped.Contains(TEXT("Nested<public>:tuple(int,tuple(int,logic))=(1,(2,false))")));
	TestTrue(TEXT("The var field"), Stripped.Contains(TEXT("varMutable<public>:tuple(int,string)=(3,\"d\")")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:tuple(int,float)=(0,1.5)")));
	TestTrue(TEXT("An archetype element's member"), Stripped.Contains(TEXT("Item<public>:tuple(tup_item,int)=(tup_item{N:=9},3)")));
	TestTrue(TEXT("Inside an option"), Stripped.Contains(TEXT("Maybe<public>:?tuple(int,int)=option{(4,6)}")));
	TestTrue(TEXT("An archetype member"), Stripped.Contains(TEXT("Holder<public>:tup_holder=tup_holder{P:=(3,\"e\")}")));
	TestTrue(TEXT("An array element added"), Stripped.Contains(TEXT("Many<public>:[]tuple(int,int)=array{(1,2),(0,8)}")));
	TestTrue(TEXT("Untouched declarations stay"), Stripped.Contains(TEXT("Empty<public>:tuple()=()")) && Stripped.Contains(TEXT("Single<public>:tuple(int)")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	TestEqual(TEXT("Pair"), GetIntElement(GetTuple(*Class, TEXT("Pair")), 0), int64(7));
	TestEqual(TEXT("The added element"), GetIntElement(GetElementTuple(*Class, TEXT("Many"), 1), 1), int64(8));
	TestEqual(TEXT("The option's"), GetIntElement(GetElementTuple(*Class, TEXT("Maybe"), 0), 1), int64(6));
	const TSharedPtr<FVerseCodeModelFloatValue> RereadMissing = GetElement<FVerseCodeModelFloatValue>(GetTuple(*Class, TEXT("Missing")), 1);
	TestTrue(TEXT("Missing"), RereadMissing.IsValid() && RereadMissing->GetValue() == 1.5);

	// An edit a build of the unsaved sources discards.
	GetTuple(*Class, TEXT("Pair"))->TrySetElementValue<FVerseCodeModelIntValue>(0, 70);
	if (TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		TestEqual(TEXT("The build puts the source's value back"), GetIntElement(GetTuple(*Class, TEXT("Pair")), 0), int64(1));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Built from its type alone, imported as text, and renamed with the class an element names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTupleTextTest, "System.VerseCodeModel.Tuple.UnauthoredTextAndRename", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTupleTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelTupleValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(TupleSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_subject"));
	const UE::Core::FVersePath ItemPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_item"));

	const TSharedPtr<FVerseCodeModelTupleValue> Unauthored = CastNode<FVerseCodeModelTupleValue>(
		CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Tuple({ FVerseCodeModelType::Named(ItemPath), FVerseCodeModelType::OptionOf(FVerseCodeModelType::String()) })));
	if (TestNotNull(TEXT("An unauthored tuple"), Unauthored.Get()))
	{
		TestTrue(TEXT("With an archetype"), GetElement<FVerseCodeModelArchetypeValue>(Unauthored, 0).IsValid());
		const TSharedPtr<FVerseCodeModelOptionValue> Option = GetElement<FVerseCodeModelOptionValue>(Unauthored, 1);
		TestTrue(TEXT("And an unset option"), Option.IsValid() && !Option->IsSet());
	}
	const TSharedPtr<FVerseCodeModelValue> OfAny = CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Unsupported(TEXT("any")) }));
	TestTrue(TEXT("A tuple of an element with no value is unsupported"), OfAny.IsValid() && OfAny->IsA<FVerseCodeModelUnsupportedValue>());

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("tup_subject"));
	const TSharedPtr<FVerseCodeModelTupleValue> Pair = Class.IsValid() ? GetTuple(*Class, TEXT("Pair")) : nullptr;
	if (TestNotNull(TEXT("Pair"), Pair.Get()))
	{
		TestTrue(TEXT("(5, 6.5) imports"), Pair->ImportVerseText(TEXT("(5, 6.5)")).bOk);
		TestEqual(TEXT("Into the elements"), GetIntElement(Pair, 0), int64(5));
		TestFalse(TEXT("A tuple of another length does not"), Pair->CanImportVerseText(TEXT("(5, 6.5, 7)")).bOk);
		TestFalse(TEXT("Nor one of other element kinds"), Pair->CanImportVerseText(TEXT("(5, \"x\")")).bOk);
	}

	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:tuple(int, string) = (2, \"z\")")).Pin();
	if (TestNotNull(TEXT("A tuple field imports"), Extra.Get()))
	{
		const TSharedPtr<FVerseCodeModelTupleValue> Tuple = Extra.IsValid() ? CastNode<FVerseCodeModelTupleValue>(Extra->GetMutableValue().Pin()) : nullptr;
		TestTrue(TEXT("Holding (2, z)"), Tuple.IsValid() && GetIntElement(Tuple, 0) == 2);
	}

	// Renaming the class an element names.
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("tup_thing"));
	TestEqual(TEXT("Renamed"), CodeModel.RenameClass(ItemPath, TEXT("tup_thing")), NewPath);
	const TSharedPtr<FVerseCodeModelTupleValue> Item = Class.IsValid() ? GetTuple(*Class, TEXT("Item")) : nullptr;
	if (TestNotNull(TEXT("Item"), Item.Get()))
	{
		TestTrue(TEXT("The element type follows"), Item->GetDeclaredType() == FVerseCodeModelType::Tuple({ FVerseCodeModelType::Named(NewPath), FVerseCodeModelType::Int() }));
		const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = GetElement<FVerseCodeModelArchetypeValue>(Item, 0);
		TestTrue(TEXT("So does the archetype element"), Archetype.IsValid() && Archetype->GetTypeVersePath() == NewPath);
		TestFalse(TEXT("Without counting as an edit"), Item->IsModified());
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("tup_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(*FString::Printf(TEXT("The tuple is respelled: %s"), *Source), Stripped.Contains(TEXT("Item<public>:tuple(tup_thing,int)=(tup_thing{N:=2},3)")));
		TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("tup_item")));
		TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
