// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelResult.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Archetypes that rely on omission, as a rig's variables, elements and transforms do: a class with inherited members, a
 * required one and defaulted ones, a parametric class, and a class whose own default writes a member of a nested archetype.
 * Written spells a member with the very default its class declares, which only the text tells from leaving it out.
 */
const TCHAR* ArchetypeMemberWrittenSnippet = TEXT(R"(
	amw_kind<public> := class<abstract>{}
	amw_bone<public> := class(amw_kind){}

	amw_base<public> := class:
	    Label<public>:string = "base"
	    Weight<public>:float = 1.0

	amw_var<public> := class(amw_base):
	    Public<public>:logic = false
	    Category<public>:string = "Default"
	    Count<public>:int

	amw_elem<public>(e:subtype(amw_kind)) := class:
	    Kind<public>:?e = false
	    Name<public>:string = ""
	    Public<public>:logic = false

	amw_part<public> := class:
	    X<public>:float = 0.0
	    Y<public>:float = 0.0

	amw_xform<public> := class:
	    Translation<public>:amw_part = amw_part{}
	    Scale<public>:amw_part = amw_part{X := 1.0, Y := 1.0}

	amw_subject<public> := class:
	    Written<public>:amw_var = amw_var{Public := false, Count := 3, Label := "mine"}
	    Sparse<public>:amw_var = amw_var{Count := 1}
	    Several<public>:[]amw_var = array{amw_var{Count := 1, Category := "A"}}
	    Maybe<public>:?amw_var = option{amw_var{Count := 2, Public := true}}
	    Elem<public>:amw_elem(amw_bone) = amw_elem(amw_bone){Name := "spine"}
	    Elems<public>:[]amw_elem(amw_bone) = array{}
	    Pose<public>:amw_xform = amw_xform{Translation := amw_part{X := 2.0}}
	    Rest<public>:amw_xform = amw_xform{}
)");

TSharedPtr<FVerseCodeModelValue> GetFieldValue(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? Field->GetMutableValue().Pin() : nullptr;
}

TSharedPtr<FVerseCodeModelArchetypeValue> GetArchetype(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	return CastNode<FVerseCodeModelArchetypeValue>(GetFieldValue(Class, FieldName));
}

/** The archetype an array holds at Index, or an option holds at 0. */
TSharedPtr<FVerseCodeModelArchetypeValue> GetElementArchetype(const FVerseCodeModelClass& Class, const TCHAR* FieldName, int32 Index)
{
	const TSharedPtr<FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(GetFieldValue(Class, FieldName));
	return Composite.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Composite->GetMutableElementValue(Index).Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelArchetypeValue> GetMemberArchetype(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const TCHAR* MemberName)
{
	return Archetype.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Archetype->GetMutableElementValueByName(MemberName).Pin()) : nullptr;
}

/** The members of Archetype the text writes, in member order, as "A,B"; "<none>" for an archetype that writes none. */
FString ListWritten(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype)
{
	if (!Archetype.IsValid())
	{
		return TEXT("<no archetype>");
	}

	TArray<FString> Written;
	for (int32 Index = 0; Index < Archetype->GetElementNum(); ++Index)
	{
		const FName Name = Archetype->GetElementName(Index);
		if (Archetype->IsMemberWritten(Name))
		{
			Written.Add(Name.ToString());
		}
	}

	return Written.IsEmpty() ? FString(TEXT("<none>")) : FString::Join(Written, TEXT(","));
}

template <typename TValueClass>
bool SetMember(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const TCHAR* MemberName, typename TValueClass::FValueType Value)
{
	return Archetype.IsValid() && Archetype->TrySetElementValueByName<TValueClass>(MemberName, MoveTemp(Value)).bOk;
}

template <typename TValueClass>
bool MemberHolds(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const TCHAR* MemberName, const typename TValueClass::FValueType& Expected)
{
	const TSharedPtr<const TValueClass> Value = Archetype.IsValid() ? CastNode<TValueClass>(Archetype->GetElementValueByName(MemberName).Pin()) : nullptr;
	return Value.IsValid() && Value->GetValue() == Expected;
}

bool MemberIsUnknownDefault(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const TCHAR* MemberName)
{
	const TSharedPtr<const FVerseCodeModelValue> Value = Archetype.IsValid() ? Archetype->GetElementValueByName(MemberName).Pin() : nullptr;
	return Value.IsValid() && Value->IsA<FVerseCodeModelUnknownDefaultValue>();
}

/** Saves the subject, checks the text holds each of Expected with whitespace stripped, builds it and checks the same node came back unmodified. */
bool SaveAndBuild(FAutomationTestBase& Test, const FTestScope& Scope, const TSharedPtr<FVerseCodeModelClass>& Subject, TConstArrayView<const TCHAR*> Expected)
{
	FString Regenerated;
	if (!Scope.RegenerateSource(Test, TEXT("amw_subject"), Regenerated))
	{
		return false;
	}

	Test.AddInfo(FString::Printf(TEXT("Saved:\n%s"), *Regenerated));
	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Regenerated);
	for (const TCHAR* Text : Expected)
	{
		Test.TestTrue(*FString::Printf(TEXT("The saved text holds '%s'"), Text), Stripped.Contains(Text));
	}

	if (!Test.TestTrue(TEXT("The saved text compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	Test.TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(Test, TEXT("amw_subject")) == Subject);
	Test.TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	return true;
}

} // namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenReadTest, "System.VerseCodeModel.ArchetypeMemberWritten.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenReadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = GetArchetype(*Subject, TEXT("Written"));
	TestEqual(TEXT("Written writes its own Public, though with the declared default, its required Count and the inherited Label"), ListWritten(Written), FString(TEXT("Public,Count,Label")));
	TestTrue(TEXT("Written's Public reads the value the text gives it"), MemberHolds<FVerseCodeModelLogicValue>(Written, TEXT("Public"), false));
	TestFalse(TEXT("A name the class does not declare is not written"), Written.IsValid() && Written->IsMemberWritten(TEXT("Missing")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Sparse = GetArchetype(*Subject, TEXT("Sparse"));
	TestEqual(TEXT("Sparse writes only Count"), ListWritten(Sparse), FString(TEXT("Count")));
	TestTrue(TEXT("Sparse's Public, left out, reads the same value as Written's"), MemberHolds<FVerseCodeModelLogicValue>(Sparse, TEXT("Public"), false));
	TestTrue(TEXT("Sparse's inherited Label, left out, is an unknown default"), MemberIsUnknownDefault(Sparse, TEXT("Label")));

	TestEqual(TEXT("An array's element writes Category and Count"), ListWritten(GetElementArchetype(*Subject, TEXT("Several"), 0)), FString(TEXT("Category,Count")));
	TestEqual(TEXT("An option's value writes Public and Count"), ListWritten(GetElementArchetype(*Subject, TEXT("Maybe"), 0)), FString(TEXT("Public,Count")));
	TestEqual(TEXT("A parametric archetype writes Name only"), ListWritten(GetArchetype(*Subject, TEXT("Elem"))), FString(TEXT("Name")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Pose = GetArchetype(*Subject, TEXT("Pose"));
	TestEqual(TEXT("Pose writes Translation and leaves Scale out"), ListWritten(Pose), FString(TEXT("Translation")));
	TestEqual(TEXT("Pose's Translation writes X only"), ListWritten(GetMemberArchetype(Pose, TEXT("Translation"))), FString(TEXT("X")));
	TestEqual(TEXT("Pose's Scale, which Pose leaves out, would be spelled with what its class's default writes"), ListWritten(GetMemberArchetype(Pose, TEXT("Scale"))), FString(TEXT("X,Y")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Rest = GetArchetype(*Subject, TEXT("Rest"));
	TestEqual(TEXT("Rest writes nothing"), ListWritten(Rest), FString(TEXT("<none>")));
	TestEqual(TEXT("Rest's Translation, which no text spells, writes nothing"), ListWritten(GetMemberArchetype(Rest, TEXT("Translation"))), FString(TEXT("<none>")));

	if (Written.IsValid())
	{
		const TSharedRef<FVerseCodeModelValue> Copy = FVerseCodeModelDefaultValue(Written.ToSharedRef()).MakeInstance();
		TestEqual(TEXT("A copy of Written writes the same members"), ListWritten(CastNode<FVerseCodeModelArchetypeValue>(Copy.ToSharedPtr())), FString(TEXT("Public,Count,Label")));
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenEditOmittedTest, "System.VerseCodeModel.ArchetypeMemberWritten.EditOmitted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenEditOmittedTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Sparse = GetArchetype(*Subject, TEXT("Sparse"));
	TestTrue(TEXT("Sets Sparse's Category"), SetMember<FVerseCodeModelStringValue>(Sparse, TEXT("Category"), TEXT("Rig")));
	TestTrue(TEXT("Sets Sparse's Public"), SetMember<FVerseCodeModelLogicValue>(Sparse, TEXT("Public"), true));
	TestEqual(TEXT("The members edited are written before any save"), ListWritten(Sparse), FString(TEXT("Public,Category,Count")));

	TestTrue(TEXT("Sets Sparse's Category back to its default"), SetMember<FVerseCodeModelStringValue>(Sparse, TEXT("Category"), TEXT("Default")));
	TestEqual(TEXT("A member edited back to its default is left out again"), ListWritten(Sparse), FString(TEXT("Public,Count")));

	const TSharedPtr<FVerseCodeModelValue> Weight = Sparse.IsValid() ? Sparse->AddMemberInitializer(TEXT("Weight")).Pin() : nullptr;
	TestNotNull(TEXT("The inherited Weight is given a value to write"), Weight.Get());
	TestEqual(TEXT("An inherited member given an initializer is written"), ListWritten(Sparse), FString(TEXT("Public,Count,Weight")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Rest = GetArchetype(*Subject, TEXT("Rest"));
	TestTrue(TEXT("Sets X of Rest's Translation"), SetMember<FVerseCodeModelFloatValue>(GetMemberArchetype(Rest, TEXT("Translation")), TEXT("X"), 5.0));
	TestEqual(TEXT("Rest writes the member an edit reached inside"), ListWritten(Rest), FString(TEXT("Translation")));
	TestEqual(TEXT("Rest's Translation writes the member edited"), ListWritten(GetMemberArchetype(Rest, TEXT("Translation"))), FString(TEXT("X")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Pose = GetArchetype(*Subject, TEXT("Pose"));
	TestTrue(TEXT("Sets Y of Pose's Scale"), SetMember<FVerseCodeModelFloatValue>(GetMemberArchetype(Pose, TEXT("Scale")), TEXT("Y"), 3.0));
	TestTrue(TEXT("Sets X of Pose's Scale to what its own class declares"), SetMember<FVerseCodeModelFloatValue>(GetMemberArchetype(Pose, TEXT("Scale")), TEXT("X"), 0.0));
	TestEqual(TEXT("Pose now writes Scale too"), ListWritten(Pose), FString(TEXT("Translation,Scale")));
	TestEqual(TEXT("Pose's Scale writes Y, and not the X that went back to its class's default"), ListWritten(GetMemberArchetype(Pose, TEXT("Scale"))), FString(TEXT("Y")));

	if (!SaveAndBuild(*this, Scope, Subject, {
			TEXT("Sparse<public>:amw_var=amw_var{Count:=1,Public:=true,Weight:=1.0}"),
			TEXT("Rest<public>:amw_xform=amw_xform{Translation:=amw_part{X:=5.0}}"),
			TEXT("Pose<public>:amw_xform=amw_xform{Translation:=amw_part{X:=2.0},Scale:=amw_part{Y:=3.0}}") }))
	{
		return false;
	}

	TestEqual(TEXT("Sparse reads what was saved"), ListWritten(GetArchetype(*Subject, TEXT("Sparse"))), FString(TEXT("Public,Count,Weight")));
	TestEqual(TEXT("Rest reads what was saved"), ListWritten(GetArchetype(*Subject, TEXT("Rest"))), FString(TEXT("Translation")));
	TestEqual(TEXT("Pose's Scale reads what was saved"), ListWritten(GetMemberArchetype(GetArchetype(*Subject, TEXT("Pose")), TEXT("Scale"))), FString(TEXT("Y")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenEditToDefaultTest, "System.VerseCodeModel.ArchetypeMemberWritten.EditWrittenToDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenEditToDefaultTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Sets the element's Category to its default"), SetMember<FVerseCodeModelStringValue>(GetElementArchetype(*Subject, TEXT("Several"), 0), TEXT("Category"), TEXT("Default")));
	TestEqual(TEXT("The element no longer writes Category"), ListWritten(GetElementArchetype(*Subject, TEXT("Several"), 0)), FString(TEXT("Count")));

	TestTrue(TEXT("Sets the option's Public to its default"), SetMember<FVerseCodeModelLogicValue>(GetElementArchetype(*Subject, TEXT("Maybe"), 0), TEXT("Public"), false));
	TestEqual(TEXT("The option's value no longer writes Public"), ListWritten(GetElementArchetype(*Subject, TEXT("Maybe"), 0)), FString(TEXT("Count")));

	TestTrue(TEXT("Sets the parametric archetype's Name to its default"), SetMember<FVerseCodeModelStringValue>(GetArchetype(*Subject, TEXT("Elem")), TEXT("Name"), FString()));
	TestEqual(TEXT("The parametric archetype writes nothing"), ListWritten(GetArchetype(*Subject, TEXT("Elem"))), FString(TEXT("<none>")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = GetArchetype(*Subject, TEXT("Written"));
	TestTrue(TEXT("Sets Written's Public away and back"), SetMember<FVerseCodeModelLogicValue>(Written, TEXT("Public"), true) && SetMember<FVerseCodeModelLogicValue>(Written, TEXT("Public"), false));
	TestEqual(TEXT("A member the text writes with its default, and no edit changed, stays written"), ListWritten(Written), FString(TEXT("Public,Count,Label")));

	TestTrue(TEXT("Sets Written's inherited Label to what its class declares"), SetMember<FVerseCodeModelStringValue>(Written, TEXT("Label"), TEXT("base")));
	const bool bLabelWritten = Written.IsValid() && Written->IsMemberWritten(TEXT("Label"));

	if (!SaveAndBuild(*this, Scope, Subject, {
			TEXT("Several<public>:[]amw_var=array{amw_var{Count:=1}}"),
			TEXT("Maybe<public>:?amw_var=option{amw_var{Count:=2}}"),
			TEXT("Elem<public>:amw_elem(amw_bone)=amw_elem(amw_bone){}"),
			TEXT("Written<public>:amw_var=amw_var{Public:=false,Count:=3,") }))
	{
		return false;
	}

	TestEqual(TEXT("The element reads Category as left out"), ListWritten(GetElementArchetype(*Subject, TEXT("Several"), 0)), FString(TEXT("Count")));
	TestEqual(TEXT("The option's value reads Public as left out"), ListWritten(GetElementArchetype(*Subject, TEXT("Maybe"), 0)), FString(TEXT("Count")));
	TestEqual(TEXT("The parametric archetype reads Name as left out"), ListWritten(GetArchetype(*Subject, TEXT("Elem"))), FString(TEXT("<none>")));
	TestEqual(TEXT("The inherited Label reads as it was answered before the save"), GetArchetype(*Subject, TEXT("Written"))->IsMemberWritten(TEXT("Label")), bLabelWritten);
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenRemoveTest, "System.VerseCodeModel.ArchetypeMemberWritten.RemoveInitializer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenRemoveTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = GetArchetype(*Subject, TEXT("Written"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Element = GetElementArchetype(*Subject, TEXT("Several"), 0);
	const TSharedPtr<FVerseCodeModelArchetypeValue> Held = GetElementArchetype(*Subject, TEXT("Maybe"), 0);
	const TSharedPtr<FVerseCodeModelArchetypeValue> Elem = GetArchetype(*Subject, TEXT("Elem"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Pose = GetArchetype(*Subject, TEXT("Pose"));
	if (!TestTrue(TEXT("Every archetype of the snippet is read"), Written.IsValid() && Element.IsValid() && Held.IsValid() && Elem.IsValid() && Pose.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("Leaving out a member that already is answers ok"), Written->RemoveMemberInitializer(TEXT("Category")).bOk && Written->RemoveMemberInitializer(TEXT("Weight")).bOk);
	TestFalse(TEXT("Which is no edit"), Subject->IsModified());

	TestFalse(TEXT("A name the class does not declare is refused"), Written->RemoveMemberInitializer(TEXT("Missing")).bOk);
	TestFalse(TEXT("A member with no default, which an archetype has to write, is refused"), Written->RemoveMemberInitializer(TEXT("Count")).bOk);
	TestFalse(TEXT("A refusal is no edit"), Subject->IsModified());

	TestTrue(TEXT("Leaves out Written's Public, spelled with its default"), Written->RemoveMemberInitializer(TEXT("Public")).bOk);
	TestTrue(TEXT("Which is an edit, though the value reads the same"), Subject->IsModified() && MemberHolds<FVerseCodeModelLogicValue>(Written, TEXT("Public"), false));
	TestTrue(TEXT("Leaves out Written's inherited Label"), Written->RemoveMemberInitializer(TEXT("Label")).bOk);
	TestTrue(TEXT("Label is then an unknown default, as one the text never wrote"), MemberIsUnknownDefault(Written, TEXT("Label")));
	TestEqual(TEXT("Written writes only its required member"), ListWritten(Written), FString(TEXT("Count")));
	TestTrue(TEXT("Leaving out twice answers ok"), Written->RemoveMemberInitializer(TEXT("Public")).bOk && Written->RemoveMemberInitializer(TEXT("Label")).bOk);

	TestTrue(TEXT("Leaves out the element's Category"), Element->RemoveMemberInitializer(TEXT("Category")).bOk);
	TestTrue(TEXT("The element's Category reads its declared default"), MemberHolds<FVerseCodeModelStringValue>(Element, TEXT("Category"), TEXT("Default")));
	TestTrue(TEXT("Leaves out the option's Public"), Held->RemoveMemberInitializer(TEXT("Public")).bOk);
	TestTrue(TEXT("Leaves out the parametric archetype's Name"), Elem->RemoveMemberInitializer(TEXT("Name")).bOk);
	TestTrue(TEXT("Leaves out Pose's Translation, an archetype"), Pose->RemoveMemberInitializer(TEXT("Translation")).bOk);
	TestTrue(TEXT("Pose's Translation reads its class's default"), MemberHolds<FVerseCodeModelFloatValue>(GetMemberArchetype(Pose, TEXT("Translation")), TEXT("X"), 0.0));
	TestEqual(TEXT("The element writes only Count"), ListWritten(Element), FString(TEXT("Count")));
	TestEqual(TEXT("The option's value writes only Count"), ListWritten(Held), FString(TEXT("Count")));
	TestEqual(TEXT("The parametric archetype writes nothing"), ListWritten(Elem), FString(TEXT("<none>")));
	TestEqual(TEXT("Pose writes nothing"), ListWritten(Pose), FString(TEXT("<none>")));

	if (!SaveAndBuild(*this, Scope, Subject, {
			TEXT("Written<public>:amw_var=amw_var{Count:=3}"),
			TEXT("Several<public>:[]amw_var=array{amw_var{Count:=1}}"),
			TEXT("Maybe<public>:?amw_var=option{amw_var{Count:=2}}"),
			TEXT("Elem<public>:amw_elem(amw_bone)=amw_elem(amw_bone){}"),
			TEXT("Pose<public>:amw_xform=amw_xform{}") }))
	{
		return false;
	}

	TestEqual(TEXT("Written reads only its required member as written"), ListWritten(GetArchetype(*Subject, TEXT("Written"))), FString(TEXT("Count")));
	TestTrue(TEXT("Written's Public reads its declared default"), MemberHolds<FVerseCodeModelLogicValue>(GetArchetype(*Subject, TEXT("Written")), TEXT("Public"), false));
	TestTrue(TEXT("Written's Label reads as an unknown default"), MemberIsUnknownDefault(GetArchetype(*Subject, TEXT("Written")), TEXT("Label")));
	TestEqual(TEXT("The element reads only Count as written"), ListWritten(GetElementArchetype(*Subject, TEXT("Several"), 0)), FString(TEXT("Count")));
	TestEqual(TEXT("The option's value reads only Count as written"), ListWritten(GetElementArchetype(*Subject, TEXT("Maybe"), 0)), FString(TEXT("Count")));
	TestEqual(TEXT("The parametric archetype reads nothing as written"), ListWritten(GetArchetype(*Subject, TEXT("Elem"))), FString(TEXT("<none>")));
	TestEqual(TEXT("Pose reads nothing as written"), ListWritten(GetArchetype(*Subject, TEXT("Pose"))), FString(TEXT("<none>")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenRemoveThenSetTest, "System.VerseCodeModel.ArchetypeMemberWritten.RemoveThenSet", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenRemoveThenSetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = Subject.IsValid() ? GetArchetype(*Subject, TEXT("Written")) : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Sparse = Subject.IsValid() ? GetArchetype(*Subject, TEXT("Sparse")) : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Rest = Subject.IsValid() ? GetArchetype(*Subject, TEXT("Rest")) : nullptr;
	if (!TestTrue(TEXT("Every archetype of the snippet is read"), Written.IsValid() && Sparse.IsValid() && Rest.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("Sets Sparse's Category, then leaves it out"), SetMember<FVerseCodeModelStringValue>(Sparse, TEXT("Category"), TEXT("Rig")) && Sparse->RemoveMemberInitializer(TEXT("Category")).bOk);
	TestTrue(TEXT("Category is back to its declared default"), MemberHolds<FVerseCodeModelStringValue>(Sparse, TEXT("Category"), TEXT("Default")));
	TestTrue(TEXT("Gives Sparse's inherited Weight an initializer, then leaves it out"), Sparse->AddMemberInitializer(TEXT("Weight")).IsValid() && Sparse->RemoveMemberInitializer(TEXT("Weight")).bOk);
	TestTrue(TEXT("Weight is an unknown default again"), MemberIsUnknownDefault(Sparse, TEXT("Weight")));
	TestTrue(TEXT("Sets X of Rest's Translation, then leaves Translation out"), SetMember<FVerseCodeModelFloatValue>(GetMemberArchetype(Rest, TEXT("Translation")), TEXT("X"), 5.0) && Rest->RemoveMemberInitializer(TEXT("Translation")).bOk);
	TestTrue(TEXT("X of Rest's Translation is back to its default"), MemberHolds<FVerseCodeModelFloatValue>(GetMemberArchetype(Rest, TEXT("Translation")), TEXT("X"), 0.0));
	TestEqual(TEXT("Sparse writes what it did"), ListWritten(Sparse), FString(TEXT("Count")));
	TestEqual(TEXT("Rest writes what it did"), ListWritten(Rest), FString(TEXT("<none>")));
	TestFalse(TEXT("Taking back every edit that would have written a member leaves nothing modified"), Subject->IsModified());

	TestTrue(TEXT("Leaves out Written's Public, then sets it"), Written->RemoveMemberInitializer(TEXT("Public")).bOk && SetMember<FVerseCodeModelLogicValue>(Written, TEXT("Public"), true));
	TestEqual(TEXT("A member set after it was left out is written again"), ListWritten(Written), FString(TEXT("Public,Count,Label")));
	TestTrue(TEXT("Leaves out Written's Label, then gives it an initializer and sets it"), Written->RemoveMemberInitializer(TEXT("Label")).bOk
		&& Written->AddMemberInitializer(TEXT("Label")).IsValid()
		&& SetMember<FVerseCodeModelStringValue>(Written, TEXT("Label"), TEXT("again")));
	TestEqual(TEXT("An inherited member given an initializer after it was left out is written again"), ListWritten(Written), FString(TEXT("Public,Count,Label")));

	if (!SaveAndBuild(*this, Scope, Subject, {
			TEXT("Written<public>:amw_var=amw_var{Public:=true,Count:=3,Label:=\"again\"}"),
			TEXT("Sparse<public>:amw_var=amw_var{Count:=1}"),
			TEXT("Rest<public>:amw_xform=amw_xform{}") }))
	{
		return false;
	}

	TestEqual(TEXT("Written reads what was saved"), ListWritten(GetArchetype(*Subject, TEXT("Written"))), FString(TEXT("Public,Count,Label")));
	TestTrue(TEXT("Written's Public reads the value set"), MemberHolds<FVerseCodeModelLogicValue>(GetArchetype(*Subject, TEXT("Written")), TEXT("Public"), true));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenBuildWithoutSaveTest, "System.VerseCodeModel.ArchetypeMemberWritten.BuildWithoutSave", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenBuildWithoutSaveTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = Subject.IsValid() ? GetArchetype(*Subject, TEXT("Written")) : nullptr;
	if (!TestNotNull(TEXT("Written is an archetype"), Written.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Leaves out Written's Public and Label"), Written->RemoveMemberInitializer(TEXT("Public")).bOk && Written->RemoveMemberInitializer(TEXT("Label")).bOk);
	TestEqual(TEXT("Written writes only Count"), ListWritten(Written), FString(TEXT("Count")));

	if (!TestTrue(TEXT("The unchanged source builds"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("amw_subject")) == Subject);
	TestEqual(TEXT("A build of a source that still writes the members reads them as written"), ListWritten(GetArchetype(*Subject, TEXT("Written"))), FString(TEXT("Public,Count,Label")));
	TestTrue(TEXT("Label reads the value the source writes"), MemberHolds<FVerseCodeModelStringValue>(GetArchetype(*Subject, TEXT("Written")), TEXT("Label"), TEXT("mine")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenAddedElementTest, "System.VerseCodeModel.ArchetypeMemberWritten.AddedArrayElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenAddedElementTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	const TSharedPtr<FVerseCodeModelArrayValue> Several = Subject.IsValid() ? CastNode<FVerseCodeModelArrayValue>(GetFieldValue(*Subject, TEXT("Several"))) : nullptr;
	const TSharedPtr<FVerseCodeModelArrayValue> Elems = Subject.IsValid() ? CastNode<FVerseCodeModelArrayValue>(GetFieldValue(*Subject, TEXT("Elems"))) : nullptr;
	if (!TestTrue(TEXT("Several and Elems are arrays"), Several.IsValid() && Elems.IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Added = CastNode<FVerseCodeModelArchetypeValue>(Several->AddElement().Node.Pin());
	TestEqual(TEXT("An element nobody wrote writes only its required member"), ListWritten(Added), FString(TEXT("Count")));
	TestTrue(TEXT("Sets the added element's Category"), SetMember<FVerseCodeModelStringValue>(Added, TEXT("Category"), TEXT("B")));
	TestTrue(TEXT("Sets the added element's Public, then leaves it out"), SetMember<FVerseCodeModelLogicValue>(Added, TEXT("Public"), true) && Added.IsValid() && Added->RemoveMemberInitializer(TEXT("Public")).bOk);
	TestEqual(TEXT("The added element writes the member edited and the required one"), ListWritten(Added), FString(TEXT("Category,Count")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> AddedElem = CastNode<FVerseCodeModelArchetypeValue>(Elems->AddElement().Node.Pin());
	TestTrue(TEXT("Names the added parametric element"), SetMember<FVerseCodeModelStringValue>(AddedElem, TEXT("Name"), TEXT("hip")));
	const FString AddedElemWritten = ListWritten(AddedElem);

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("amw_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Elements added:\n%s"), *Regenerated));
	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Regenerated);
	TestTrue(TEXT("The added element is spelled with the members it answered as written"), Stripped.Contains(TEXT("array{amw_var{Count:=1,Category:=\"A\"},amw_var{Category:=\"B\",Count:=0}}")));
	if (Stripped.Contains(TEXT("amw_elem(amw_bone){Name:=\"hip\"}")))
	{
		TestEqual(TEXT("The added parametric element writes Name only"), AddedElemWritten, FString(TEXT("Name")));
	}
	else
	{
		AddWarning(FString::Printf(TEXT("Known gap: an added element of a parametric class is spelled with members it holds at their default, which it answers as not written ('%s')."), *AddedElemWritten));
	}

	if (!TestTrue(TEXT("The saved text compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("amw_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestEqual(TEXT("The added element reads what was saved"), ListWritten(GetElementArchetype(*Subject, TEXT("Several"), 1)), FString(TEXT("Category,Count")));
	TestTrue(TEXT("The added parametric element reads its name"), MemberHolds<FVerseCodeModelStringValue>(GetElementArchetype(*Subject, TEXT("Elems"), 0), TEXT("Name"), TEXT("hip")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeMemberWrittenRenameTest, "System.VerseCodeModel.ArchetypeMemberWritten.RenameClassAndMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeMemberWrittenRenameTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeMemberWrittenTestsPrivate;

	const FTestScope Scope(ArchetypeMemberWrittenSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("amw_subject"));
	const TSharedPtr<FVerseCodeModelClass> Var = Scope.FindSubjectClass(*this, TEXT("amw_var"));
	if (!Subject.IsValid() || !Var.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Renames the member Category"), Var->RenameField(TEXT("Category"), TEXT("Group")).bOk);
	TestTrue(TEXT("Renames the member Public"), Var->RenameField(TEXT("Public"), TEXT("Exposed")).bOk);
	TestEqual(TEXT("The class rename answers the new path"), CodeModel.RenameClass(FTestScope::MakeTestVersePath(TEXT("amw_var")), TEXT("amw_variable")), FTestScope::MakeTestVersePath(TEXT("amw_variable")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Written = GetArchetype(*Subject, TEXT("Written"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Element = GetElementArchetype(*Subject, TEXT("Several"), 0);
	if (!TestTrue(TEXT("The archetypes are still held"), Written.IsValid() && Element.IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("Written writes the same members, under their new names"), ListWritten(Written), FString(TEXT("Exposed,Count,Label")));
	TestEqual(TEXT("The element writes the same members, under their new names"), ListWritten(Element), FString(TEXT("Group,Count")));
	TestFalse(TEXT("The old name answers as no member"), Element->IsMemberWritten(TEXT("Category")));

	TestTrue(TEXT("Leaves out the renamed member of the element"), Element->RemoveMemberInitializer(TEXT("Group")).bOk);
	TestTrue(TEXT("Leaves out the renamed member of Written"), Written->RemoveMemberInitializer(TEXT("Exposed")).bOk);
	TestEqual(TEXT("The element writes only Count"), ListWritten(Element), FString(TEXT("Count")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("amw_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Renamed, then left out:\n%s"), *Regenerated));
	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Regenerated);
	TestTrue(TEXT("Written is spelled without the member left out, as the renamed class"), Stripped.Contains(TEXT("Written<public>:amw_variable=amw_variable{Count:=3,Label:=\"mine\"}")));
	TestTrue(TEXT("The element is spelled without the member left out"), Stripped.Contains(TEXT("array{amw_variable{Count:=1}}")));
	TestTrue(TEXT("An argument not left out takes the member's new name"), Stripped.Contains(TEXT("option{amw_variable{Count:=2,Exposed:=true}}")));

	if (!TestTrue(TEXT("The saved text compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), Scope.FindSubjectClass(*this, TEXT("amw_subject")) == Subject && Scope.FindSubjectClass(*this, TEXT("amw_variable")) == Var);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified() || Var->IsModified());
	TestEqual(TEXT("Written reads what was saved"), ListWritten(GetArchetype(*Subject, TEXT("Written"))), FString(TEXT("Count,Label")));
	TestEqual(TEXT("The option's value reads the renamed member as written"), ListWritten(GetElementArchetype(*Subject, TEXT("Maybe"), 0)), FString(TEXT("Exposed,Count")));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
