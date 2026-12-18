// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Two parametric classes, one over a subtype of a kind and one over any type, and the places an archetype gives them
 * arguments its holder's declared type does not: under a supertype instantiation, in an array and in an option.
 * Kind pins e to covariance, which is what makes `atarg_elem(atarg_bone)` an `atarg_elem(atarg_kind)`.
 */
const TCHAR* ArchetypeTypeArgumentSnippet = TEXT(R"(
	atarg_kind<public> := class<abstract>{}
	atarg_bone<public> := class(atarg_kind){}
	atarg_control<public> := class(atarg_kind){}

	atarg_elem<public>(e:subtype(atarg_kind)) := class:
	    Kind<public>:?e = false
	    Name<public>:string = ""

	atarg_var<public>(t:type) := class:
	    var Value<public>:t
	    Category<public>:string = "Default"

	atarg_plain<public> := class:
	    Count<public>:int = 1

	atarg_subject<public> := class:
	    Bone<public>:atarg_elem(atarg_bone) = atarg_elem(atarg_bone){Name := "spine"}
	    Any<public>:atarg_elem(atarg_kind) = atarg_elem(atarg_bone){Name := "any"}
	    Several<public>:[]atarg_elem(atarg_kind) = array{atarg_elem(atarg_bone){Name := "a"}, atarg_elem(atarg_control){Name := "b"}}
	    Maybe<public>:?atarg_elem(atarg_kind) = option{atarg_elem(atarg_control){Name := "c"}}
	    Flag<public>:atarg_var(logic) = atarg_var(logic){Value := true}
	    Plain<public>:atarg_plain = atarg_plain{}
)");

FVerseCodeModelType MakeKind(const TCHAR* Name)
{
	return FVerseCodeModelType::Named(FTestScope::MakeTestVersePath(Name));
}

FVerseCodeModelType MakeElemOf(const TCHAR* KindName)
{
	return FVerseCodeModelType::Named(FTestScope::MakeTestVersePath(TEXT("atarg_elem")), { MakeKind(KindName) });
}

FVerseCodeModelType MakeVarOf(FVerseCodeModelType TypeArgument)
{
	return FVerseCodeModelType::Named(FTestScope::MakeTestVersePath(TEXT("atarg_var")), { MoveTemp(TypeArgument) });
}

TSharedPtr<FVerseCodeModelValue> GetFieldValue(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? Field->GetMutableValue().Pin() : nullptr;
}

TSharedPtr<FVerseCodeModelArchetypeValue> GetArchetype(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	return CastNode<FVerseCodeModelArchetypeValue>(GetFieldValue(Class, FieldName));
}

TSharedPtr<FVerseCodeModelArchetypeValue> GetElementArchetype(const FVerseCodeModelClass& Class, const TCHAR* FieldName, int32 Index)
{
	const TSharedPtr<FVerseCodeModelCompositeValue> Composite = CastNode<FVerseCodeModelCompositeValue>(GetFieldValue(Class, FieldName));
	return Composite.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Composite->GetMutableElementValue(Index).Pin()) : nullptr;
}

/** Whether the archetype there instantiates Expected, with any failure reported under What. */
void TestInstantiatedType(FAutomationTestBase& Test, const TCHAR* What, const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const FVerseCodeModelType& Expected)
{
	if (Test.TestNotNull(*FString::Printf(TEXT("%s holds an archetype"), What), Archetype.Get()))
	{
		Test.TestEqual(*FString::Printf(TEXT("%s instantiates its class with its arguments, as text"), What), Archetype->GetInstantiatedType().ToDisplayText(), Expected.ToDisplayText());
		Test.TestTrue(*FString::Printf(TEXT("%s instantiates its class with its arguments, structurally"), What), Archetype->GetInstantiatedType() == Expected);
		Test.TestTrue(*FString::Printf(TEXT("%s names the parametric class by its path"), What), Archetype->GetTypeVersePath() == Expected.GetVersePath());
	}
}

FString GetStringMember(const TSharedPtr<FVerseCodeModelArchetypeValue>& Archetype, const TCHAR* MemberName)
{
	const TSharedPtr<const FVerseCodeModelStringValue> String = Archetype.IsValid() ? CastNode<FVerseCodeModelStringValue>(Archetype->GetElementValueByName(MemberName).Pin()) : nullptr;
	return String.IsValid() ? String->GetValue() : FString(TEXT("<no string member>"));
}

} // namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentExtractTest, "System.VerseCodeModel.ArchetypeTypeArguments.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentExtractTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	TestInstantiatedType(*this, TEXT("Bone"), GetArchetype(*Subject, TEXT("Bone")), MakeElemOf(TEXT("atarg_bone")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Any = GetArchetype(*Subject, TEXT("Any"));
	TestInstantiatedType(*this, TEXT("Any"), Any, MakeElemOf(TEXT("atarg_bone")));
	if (Any.IsValid())
	{
		TestTrue(TEXT("Any is declared with the argument its declaration spells, not the archetype's"), Any->GetDeclaredType() == MakeElemOf(TEXT("atarg_kind")));
		TestEqual(TEXT("Any displays the class with its argument"), Any->ToDisplayString(), FString(TEXT("atarg_elem(atarg_bone){Kind := false, Name := \"any\"}")));

		const TSharedRef<FVerseCodeModelValue> Copy = FVerseCodeModelDefaultValue(Any.ToSharedRef()).MakeInstance();
		TestInstantiatedType(*this, TEXT("A copy of Any"), CastNode<FVerseCodeModelArchetypeValue>(Copy.ToSharedPtr()), MakeElemOf(TEXT("atarg_bone")));
		TestTrue(TEXT("A copy of Any equals it"), Copy->Equals(*Any));
	}

	TestInstantiatedType(*this, TEXT("Several[0]"), GetElementArchetype(*Subject, TEXT("Several"), 0), MakeElemOf(TEXT("atarg_bone")));
	TestInstantiatedType(*this, TEXT("Several[1]"), GetElementArchetype(*Subject, TEXT("Several"), 1), MakeElemOf(TEXT("atarg_control")));
	TestInstantiatedType(*this, TEXT("Maybe"), GetElementArchetype(*Subject, TEXT("Maybe"), 0), MakeElemOf(TEXT("atarg_control")));
	TestInstantiatedType(*this, TEXT("Flag"), GetArchetype(*Subject, TEXT("Flag")), MakeVarOf(FVerseCodeModelType::Logic()));

	const TSharedPtr<FVerseCodeModelArchetypeValue> First = GetElementArchetype(*Subject, TEXT("Several"), 0);
	const TSharedPtr<FVerseCodeModelArchetypeValue> Second = GetElementArchetype(*Subject, TEXT("Several"), 1);
	if (First.IsValid() && Second.IsValid())
	{
		TestTrue(TEXT("Second is given Name a for the comparison"), Second->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Name"), TEXT("a")).bOk);
		TestFalse(TEXT("Archetypes of the same class and members differ when their type arguments do"), First->Equals(*Second));
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Plain = GetArchetype(*Subject, TEXT("Plain"));
	TestInstantiatedType(*this, TEXT("Plain"), Plain, MakeKind(TEXT("atarg_plain")));
	TestTrue(TEXT("A class that takes no type argument is instantiated with none"), Plain.IsValid() && Plain->GetInstantiatedType().GetTypeArguments().IsEmpty());

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentSubstituteTest, "System.VerseCodeModel.ArchetypeTypeArguments.SubstituteTypeParameters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentSubstituteTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::FModelBuilder;

	const FVerseCodeModelType K = FVerseCodeModelType::Unsupported(TEXT("k"));
	const FVerseCodeModelType V = FVerseCodeModelType::Unsupported(TEXT("v"));
	const TArray<FVerseCodeModelType> TypeParameters = { K, V };
	const TArray<FVerseCodeModelType> Arguments = { FVerseCodeModelType::Int(), MakeKind(TEXT("atarg_bone")) };

	const auto Substitute = [&TypeParameters, &Arguments](const FVerseCodeModelType& Type)
	{
		return FModelBuilder::SubstituteTypeParameters(Type, TypeParameters, Arguments);
	};

	TestTrue(TEXT("A parameter is its argument"), Substitute(K) == FVerseCodeModelType::Int());
	TestTrue(TEXT("Each parameter is the argument at its position"), Substitute(V) == MakeKind(TEXT("atarg_bone")));
	TestTrue(TEXT("The formers over a parameter stay over its argument"),
		Substitute(FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(V))) == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(MakeKind(TEXT("atarg_bone")))));
	TestTrue(TEXT("A subtype keeps its constraint"),
		Substitute(FVerseCodeModelType::SubtypeOf(V, EVerseCodeModelSubtypeConstraint::Castable)) == FVerseCodeModelType::SubtypeOf(MakeKind(TEXT("atarg_bone")), EVerseCodeModelSubtypeConstraint::Castable));
	TestTrue(TEXT("A parameter given as a type argument is substituted"), Substitute(MakeVarOf(K)) == MakeVarOf(FVerseCodeModelType::Int()));
	TestTrue(TEXT("So are a map's key and value"), Substitute(FVerseCodeModelType::Map(K, V)) == FVerseCodeModelType::Map(FVerseCodeModelType::Int(), MakeKind(TEXT("atarg_bone"))));
	TestTrue(TEXT("And a tuple's elements"), Substitute(FVerseCodeModelType::Tuple({ K, FVerseCodeModelType::Float() })) == FVerseCodeModelType::Tuple({ FVerseCodeModelType::Int(), FVerseCodeModelType::Float() }));
	TestTrue(TEXT("A type naming no parameter is returned as it is"), Substitute(FVerseCodeModelType::ArrayOf(FVerseCodeModelType::String())) == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::String()));
	TestTrue(TEXT("Text that only resembles a parameter is not one"), Substitute(FVerseCodeModelType::Unsupported(TEXT("kv"))) == FVerseCodeModelType::Unsupported(TEXT("kv")));

	const TArray<FVerseCodeModelType> CharArgument = { FVerseCodeModelType::Char8() };
	TestTrue(TEXT("An array of a parameter given char is a string"),
		FModelBuilder::SubstituteTypeParameters(FVerseCodeModelType::ArrayOf(K), TypeParameters, CharArgument) == FVerseCodeModelType::String());
	TestTrue(TEXT("A parameter with no argument given stays"), FModelBuilder::SubstituteTypeParameters(V, TypeParameters, CharArgument) == V);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentMakeUnauthoredTest, "System.VerseCodeModel.ArchetypeTypeArguments.MakeUnauthoredValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentMakeUnauthoredTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FVerseCodeModelType LogicVar = MakeVarOf(FVerseCodeModelType::Logic());
	const TSharedPtr<FVerseCodeModelArchetypeValue> Var = CastNode<FVerseCodeModelArchetypeValue>(CodeModel.MakeUnauthoredValue(LogicVar));
	TestInstantiatedType(*this, TEXT("The value of atarg_var(logic)"), Var, LogicVar);
	if (!Var.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("It is declared as what it instantiates"), Var->GetDeclaredType() == LogicVar);
	TestTrue(TEXT("It can be instantiated"), Var->CanInstantiate());
	const TSharedPtr<const FVerseCodeModelLogicValue> Value = CastNode<FVerseCodeModelLogicValue>(Var->GetElementValueByName(TEXT("Value")).Pin());
	if (TestNotNull(TEXT("The member declared with the type parameter is a value of the argument"), Value.Get()))
	{
		TestFalse(TEXT("Holding the argument's own unauthored value"), Value->GetValue());
		TestTrue(TEXT("Declared as the argument"), Value->GetDeclaredType() == FVerseCodeModelType::Logic());
	}
	TestEqual(TEXT("A member that names no type parameter keeps the class's default"), GetStringMember(Var, TEXT("Category")), FString(TEXT("Default")));

	const TSharedPtr<FVerseCodeModelArchetypeValue> Elem = CastNode<FVerseCodeModelArchetypeValue>(CodeModel.MakeUnauthoredValue(MakeElemOf(TEXT("atarg_bone"))));
	TestInstantiatedType(*this, TEXT("The value of atarg_elem(atarg_bone)"), Elem, MakeElemOf(TEXT("atarg_bone")));
	const TSharedPtr<const FVerseCodeModelOptionValue> Kind = Elem.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Elem->GetElementValueByName(TEXT("Kind")).Pin()) : nullptr;
	if (TestNotNull(TEXT("A member declared as an option of the type parameter is an option"), Kind.Get()))
	{
		TestTrue(TEXT("Of the argument"), Kind->GetDeclaredType() == FVerseCodeModelType::OptionOf(MakeKind(TEXT("atarg_bone"))));
		TestFalse(TEXT("Unset"), Kind->IsSet());
	}

	const TSharedPtr<FVerseCodeModelArrayValue> Elems = CastNode<FVerseCodeModelArrayValue>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::ArrayOf(MakeElemOf(TEXT("atarg_control")))));
	if (TestNotNull(TEXT("An array of a parametric class has a value"), Elems.Get()))
	{
		TestInstantiatedType(*this, TEXT("An element added to it"), CastNode<FVerseCodeModelArchetypeValue>(Elems->AddElement().Node.Pin()), MakeElemOf(TEXT("atarg_control")));
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Nested = CastNode<FVerseCodeModelArchetypeValue>(CodeModel.MakeUnauthoredValue(MakeVarOf(MakeVarOf(FVerseCodeModelType::Int()))));
	TestInstantiatedType(*this, TEXT("The value of atarg_var(atarg_var(int))"), Nested, MakeVarOf(MakeVarOf(FVerseCodeModelType::Int())));
	TestInstantiatedType(*this, TEXT("Its member declared with the type parameter"),
		Nested.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Nested->GetMutableElementValueByName(TEXT("Value")).Pin()) : nullptr, MakeVarOf(FVerseCodeModelType::Int()));

	if (!TestTrue(TEXT("Adds a field holding atarg_var(logic)"), Subject->AddField(TEXT("MadeVar"), Var.ToSharedRef()).IsValid())
		|| !TestTrue(TEXT("Adds a field holding atarg_elem(atarg_bone)"), Subject->AddField(TEXT("MadeElem"), Elem.ToSharedRef()).IsValid())
		|| !TestTrue(TEXT("Adds a field holding []atarg_elem(atarg_control), with an element"), Subject->AddField(TEXT("MadeElems"), Elems.ToSharedRef()).IsValid()))
	{
		return false;
	}

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("atarg_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Unauthored parametric archetypes written:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The archetype is written with its type argument, and the member the class gives no default"), Stripped.Contains(TEXT("MadeVar<public>:atarg_var(logic)=atarg_var(logic){Value:=false}")));
	TestTrue(TEXT("A class argument is written by its name"), Stripped.Contains(TEXT("MadeElem<public>:atarg_elem(atarg_bone)=atarg_elem(atarg_bone){")));
	TestTrue(TEXT("An array's element is written with its type argument"), Stripped.Contains(TEXT("MadeElems<public>:[]atarg_elem(atarg_control)=array{atarg_elem(atarg_control){")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("atarg_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestInstantiatedType(*this, TEXT("MadeVar, read back"), GetArchetype(*Subject, TEXT("MadeVar")), LogicVar);
	TestInstantiatedType(*this, TEXT("MadeElem, read back"), GetArchetype(*Subject, TEXT("MadeElem")), MakeElemOf(TEXT("atarg_bone")));
	TestInstantiatedType(*this, TEXT("MadeElems[0], read back"), GetElementArchetype(*Subject, TEXT("MadeElems"), 0), MakeElemOf(TEXT("atarg_control")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentEditMemberTest, "System.VerseCodeModel.ArchetypeTypeArguments.EditMemberKeepsSpelling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentEditMemberTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Any = GetArchetype(*Subject, TEXT("Any"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Second = GetElementArchetype(*Subject, TEXT("Several"), 1);
	const TSharedPtr<FVerseCodeModelArchetypeValue> Maybe = GetElementArchetype(*Subject, TEXT("Maybe"), 0);
	const TSharedPtr<FVerseCodeModelArchetypeValue> Flag = GetArchetype(*Subject, TEXT("Flag"));
	if (!TestTrue(TEXT("Any, Several[1], Maybe and Flag hold archetypes"), Any.IsValid() && Second.IsValid() && Maybe.IsValid() && Flag.IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("Patches a member the source writes, under a supertype declaration"), Any->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Name"), TEXT("edited")).bOk);
	TestTrue(TEXT("Patches a member of an array's element"), Second->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Name"), TEXT("second")).bOk);
	TestTrue(TEXT("Patches a member of an option's value"), Maybe->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Name"), TEXT("held")).bOk);
	TestTrue(TEXT("Sets a member the source does not write"), Flag->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Category"), TEXT("Rig")).bOk);

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("atarg_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Parametric archetypes edited:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("Any keeps its declared type and its archetype's own argument"), Stripped.Contains(TEXT("Any<public>:atarg_elem(atarg_kind)=atarg_elem(atarg_bone){Name:=\"edited\"}")));
	TestTrue(TEXT("Each element keeps its argument"), Stripped.Contains(TEXT("array{atarg_elem(atarg_bone){Name:=\"a\"},atarg_elem(atarg_control){Name:=\"second\"}}")));
	TestTrue(TEXT("The option's value keeps its argument"), Stripped.Contains(TEXT("option{atarg_elem(atarg_control){Name:=\"held\"}}")));
	TestTrue(TEXT("The added member goes into the archetype as it is spelled"), Stripped.Contains(TEXT("atarg_var(logic){Value:=true,Category:=\"Rig\"}")));
	TestTrue(TEXT("An archetype nothing edited is left as it was"), Stripped.Contains(TEXT("Bone<public>:atarg_elem(atarg_bone)=atarg_elem(atarg_bone){Name:=\"spine\"}")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("atarg_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestEqual(TEXT("Any reads the edit"), GetStringMember(GetArchetype(*Subject, TEXT("Any")), TEXT("Name")), FString(TEXT("edited")));
	TestInstantiatedType(*this, TEXT("Any, read back"), GetArchetype(*Subject, TEXT("Any")), MakeElemOf(TEXT("atarg_bone")));
	TestEqual(TEXT("Several[1] reads the edit"), GetStringMember(GetElementArchetype(*Subject, TEXT("Several"), 1), TEXT("Name")), FString(TEXT("second")));
	TestEqual(TEXT("Maybe reads the edit"), GetStringMember(GetElementArchetype(*Subject, TEXT("Maybe"), 0), TEXT("Name")), FString(TEXT("held")));
	TestEqual(TEXT("Flag reads the added member"), GetStringMember(GetArchetype(*Subject, TEXT("Flag")), TEXT("Category")), FString(TEXT("Rig")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentAddElementTest, "System.VerseCodeModel.ArchetypeTypeArguments.AddArrayElement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentAddElementTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	const TSharedPtr<FVerseCodeModelArrayValue> Several = Subject.IsValid() ? CastNode<FVerseCodeModelArrayValue>(GetFieldValue(*Subject, TEXT("Several"))) : nullptr;
	if (!TestNotNull(TEXT("Several is an array"), Several.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Added = CastNode<FVerseCodeModelArchetypeValue>(Several->AddElement().Node.Pin());
	TestInstantiatedType(*this, TEXT("The added element"), Added, MakeElemOf(TEXT("atarg_kind")));
	if (!Added.IsValid() || !TestTrue(TEXT("Names the added element"), Added->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Name"), TEXT("added")).bOk))
	{
		return false;
	}

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("atarg_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Parametric element added:\n%s"), *Regenerated));
	TestTrue(TEXT("The added element is written with the argument the array's declared type gives"), StripWhitespace(Regenerated).Contains(TEXT("atarg_elem(atarg_control){Name:=\"b\"},atarg_elem(atarg_kind){Kind:=false,Name:=\"added\"}}")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("atarg_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestInstantiatedType(*this, TEXT("Several[2], read back"), GetElementArchetype(*Subject, TEXT("Several"), 2), MakeElemOf(TEXT("atarg_kind")));
	TestEqual(TEXT("Several[2] reads its name"), GetStringMember(GetElementArchetype(*Subject, TEXT("Several"), 2), TEXT("Name")), FString(TEXT("added")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentRenameTest, "System.VerseCodeModel.ArchetypeTypeArguments.RenameTypeArgumentClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentRenameTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	const TSharedPtr<FVerseCodeModelClass> Bone = Scope.FindSubjectClass(*this, TEXT("atarg_bone"));
	if (!Subject.IsValid() || !Bone.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelArchetypeValue> Any = GetArchetype(*Subject, TEXT("Any"));
	const UE::Core::FVersePath NewPath = FTestScope::MakeTestVersePath(TEXT("atarg_joint"));
	TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(FTestScope::MakeTestVersePath(TEXT("atarg_bone")), TEXT("atarg_joint")), NewPath);

	TestInstantiatedType(*this, TEXT("Bone, after the rename"), GetArchetype(*Subject, TEXT("Bone")), MakeElemOf(TEXT("atarg_joint")));
	TestInstantiatedType(*this, TEXT("Any, after the rename"), Any, MakeElemOf(TEXT("atarg_joint")));
	TestTrue(TEXT("Any is the same value, declared as it was"), GetArchetype(*Subject, TEXT("Any")) == Any && Any.IsValid() && Any->GetDeclaredType() == MakeElemOf(TEXT("atarg_kind")));
	TestInstantiatedType(*this, TEXT("Several[0], after the rename"), GetElementArchetype(*Subject, TEXT("Several"), 0), MakeElemOf(TEXT("atarg_joint")));
	TestInstantiatedType(*this, TEXT("Several[1], which names another class"), GetElementArchetype(*Subject, TEXT("Several"), 1), MakeElemOf(TEXT("atarg_control")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("atarg_subject"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("Type argument class renamed:\n%s"), *Regenerated));
	const FString Stripped = StripWhitespace(Regenerated);
	TestTrue(TEXT("The class takes the new name"), Stripped.Contains(TEXT("atarg_joint<public>:=class(atarg_kind){}")));
	TestTrue(TEXT("A declared type and its archetype spell the new name as their argument"), Stripped.Contains(TEXT("Bone<public>:atarg_elem(atarg_joint)=atarg_elem(atarg_joint){Name:=\"spine\"}")));
	TestTrue(TEXT("An archetype under a supertype declaration spells it"), Stripped.Contains(TEXT("Any<public>:atarg_elem(atarg_kind)=atarg_elem(atarg_joint){Name:=\"any\"}")));
	TestTrue(TEXT("An array's element spells it"), Stripped.Contains(TEXT("array{atarg_elem(atarg_joint){Name:=\"a\"},")));
	TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("atarg_bone")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class nodes are back after the build"), Scope.FindSubjectClass(*this, TEXT("atarg_subject")) == Subject && Scope.FindSubjectClass(*this, TEXT("atarg_joint")) == Bone);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified() || Bone->IsModified());
	TestInstantiatedType(*this, TEXT("Any, read back"), GetArchetype(*Subject, TEXT("Any")), MakeElemOf(TEXT("atarg_joint")));
	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelArchetypeTypeArgumentImportTest, "System.VerseCodeModel.ArchetypeTypeArguments.ImportValueText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelArchetypeTypeArgumentImportTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelArchetypeTypeArgumentTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(ArchetypeTypeArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("atarg_subject"));
	const TSharedPtr<FVerseCodeModelArchetypeValue> Any = Subject.IsValid() ? GetArchetype(*Subject, TEXT("Any")) : nullptr;
	if (!TestNotNull(TEXT("Any holds an archetype"), Any.Get()))
	{
		return false;
	}

	TestFalse(TEXT("Text instantiating the class with another argument is not the archetype's to take"), Any->CanImportVerseText(TEXT("atarg_elem(atarg_control){Name := \"other\"}")).bOk);
	TestEqual(TEXT("Any is as it was"), GetStringMember(Any, TEXT("Name")), FString(TEXT("any")));

	if (!TestTrue(TEXT("Text instantiating the class with the archetype's argument is applied"), Any->ImportVerseText(TEXT("atarg_elem(atarg_bone){Name := \"imported\"}")).bOk))
	{
		return false;
	}
	TestEqual(TEXT("Any holds the text's member"), GetStringMember(Any, TEXT("Name")), FString(TEXT("imported")));

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("atarg_subject"), Regenerated))
	{
		return false;
	}

	TestTrue(*FString::Printf(TEXT("The import is written into the archetype as it is spelled: %s"), *Regenerated),
		StripWhitespace(Regenerated).Contains(TEXT("Any<public>:atarg_elem(atarg_kind)=atarg_elem(atarg_bone){Name:=\"imported\"}")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("atarg_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	TestEqual(TEXT("Any reads the import"), GetStringMember(GetArchetype(*Subject, TEXT("Any")), TEXT("Name")), FString(TEXT("imported")));
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
