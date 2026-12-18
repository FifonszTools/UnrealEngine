// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Api/VerseCodeModelValidation.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

/**
 * Attribute classes for every case the tests tell apart: one for classes, one for classes and structs, one only data
 * members take. Built under the Epic root: uLang lets only code under an Epic prefix subclass `attribute`, whatever the
 * package's Verse scope.
 */
static const TCHAR* ClassAttributeSnippet = TEXT(R"(
	@attribscope_class
	ca_marker<public> := class<computes>(attribute) {}

	@attribscope_class @attribscope_struct
	ca_tagged<public> := class<computes>(attribute) {}

	@attribscope_data
	ca_data_only<public> := class<computes>(attribute) {}

	@ca_marker
	ca_plain<public> := class {}

	@ca_tagged{}
	ca_braced<public> := class {}

	ca_target<public> := class {}

	ca_shape<public> := struct {}
)");

static FString JoinVersePaths(const TArray<UE::Core::FVersePath>& VersePaths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Texts.Add(VersePath.ToString());
	}

	return FString::Join(Texts, TEXT(", "));
}

/**
 * The two forms that carry arguments: `@name{...}` with a member the source leaves unwritten, whose default the
 * program has since the class is compiled from source, and `@name(...)` through a constructor of one parameter.
 */
static const TCHAR* ClassAttributeValueSnippet = TEXT(R"(
	@attribscope_class
	ca_noted<public> := class<computes>(attribute):
	    Note<public>:string = ""
	    Level<public>:int = 0

	@attribscope_class
	ca_named_attribute<public> := class<computes>(attribute):
	    Name<public>:string

	ca_named<public><constructor>(Name:string)<computes> := ca_named_attribute:
	    Name := Name

	@ca_noted{Note := "hello"}
	ca_annotated<public> := class {}

	@ca_named("first")
	ca_labelled<public> := class {}

	ca_unmarked<public> := class {}
)");

static FString DescribeValue(const TSharedPtr<FVerseCodeModelValue>& Value)
{
	return Value.IsValid() ? FString::Printf(TEXT("%s '%s'"), LexToString(Value->GetNodeKind()), *Value->ToDisplayString()) : FString(TEXT("none"));
}

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeExtractTest, "System.VerseCodeModel.ClassAttribute.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ca_plain"));
	const TSharedPtr<FVerseCodeModelClass> Braced = Scope.FindSubjectClass(*this, TEXT("ca_braced"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("ca_target"));
	if (!Plain.IsValid() || !Braced.IsValid() || !Target.IsValid())
	{
		return false;
	}

	if (TestEqual(TEXT("A bare @attribute is read"), Plain->GetAttributes().Num(), 1))
	{
		const FVerseCodeModelAttribute& Attribute = Plain->GetAttributes()[0];
		TestEqual(TEXT("By its class"), Attribute.ClassVersePath.ToString(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic).ToString());
		TestFalse(TEXT("With no argument"), Attribute.Argument.IsSet());
	}

	if (TestEqual(TEXT("An @attribute{} is read too"), Braced->GetAttributes().Num(), 1))
	{
		TestEqual(TEXT("By its class"), Braced->GetAttributes()[0].ClassVersePath.ToString(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_tagged"), EVerseCodeModelTestRoot::Epic).ToString());
	}

	TestTrue(TEXT("A class with none has none"), Target->GetAttributes().IsEmpty());
	TestFalse(TEXT("Reading attributes modifies nothing"), Plain->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeScopeTest, "System.VerseCodeModel.ClassAttribute.Scope", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath TargetPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_target"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath ShapePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_shape"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath TaggedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_tagged"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath DataOnlyPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_data_only"), EVerseCodeModelTestRoot::Epic);

	const FVerseCodeModelAccessCheck ClassOnClass = CodeModel.Validation().CanApplyAttribute(TargetPath, MarkerPath);
	TestTrue(*FString::Printf(TEXT("@attribscope_class goes on a class: %s"), *ClassOnClass.Reason), ClassOnClass.bAllowed);

	const FVerseCodeModelAccessCheck DataOnClass = CodeModel.Validation().CanApplyAttribute(TargetPath, DataOnlyPath);
	TestFalse(TEXT("@attribscope_data alone does not go on a class"), DataOnClass.bAllowed);
	TestFalse(TEXT("And says why"), DataOnClass.Reason.IsEmpty());

	TestFalse(TEXT("@attribscope_class alone does not go on a struct"), CodeModel.Validation().CanApplyAttribute(ShapePath, MarkerPath).bAllowed);
	TestTrue(TEXT("@attribscope_struct does"), CodeModel.Validation().CanApplyAttribute(ShapePath, TaggedPath).bAllowed);
	TestFalse(TEXT("A class that is not an attribute is refused"), CodeModel.Validation().CanApplyAttribute(TargetPath, ShapePath).bAllowed);

	TArray<UE::Core::FVersePath> Candidates;
	CodeModel.Query().GatherAttributeCandidates(TargetPath, Candidates);
	const FString CandidatesText = JoinVersePaths(Candidates);
	TestTrue(*FString::Printf(TEXT("The class-scoped attributes are candidates: %s"), *CandidatesText), Candidates.Contains(MarkerPath) && Candidates.Contains(TaggedPath));
	TestFalse(*FString::Printf(TEXT("The data-only one is not: %s"), *CandidatesText), Candidates.Contains(DataOnlyPath));

	TArray<UE::Core::FVersePath> StructCandidates;
	CodeModel.Query().GatherAttributeCandidates(ShapePath, StructCandidates);
	const FString StructCandidatesText = JoinVersePaths(StructCandidates);
	TestTrue(*FString::Printf(TEXT("A struct takes the struct-scoped one: %s"), *StructCandidatesText), StructCandidates.Contains(TaggedPath));
	TestFalse(*FString::Printf(TEXT("And not the class-only one: %s"), *StructCandidatesText), StructCandidates.Contains(MarkerPath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeAddTest, "System.VerseCodeModel.ClassAttribute.Add", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath DataOnlyPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_data_only"), EVerseCodeModelTestRoot::Epic);

	FString TargetText;
	{
		const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("ca_target"));
		const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ca_plain"));
		if (!Target.IsValid() || !Plain.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("An attribute out of scope is refused"), Target->AddAttribute(DataOnlyPath).bOk);
		TestFalse(TEXT("One the class already has is refused"), Plain->AddAttribute(MarkerPath).bOk);

		TestTrue(TEXT("Added"), Target->AddAttribute(MarkerPath).bOk);
		TestFalse(TEXT("Adding again is refused"), Target->AddAttribute(MarkerPath).bOk);
		TestTrue(TEXT("Adding modifies the class"), Target->IsModified());
		TestEqual(TEXT("Held once"), Target->GetAttributes().Num(), 1);

		if (!Scope.RegenerateSource(*this, TEXT("ca_target"), TargetText))
		{
			return false;
		}

		TestTrue(TEXT("Removing an added one drops it"), Target->RemoveAttribute(MarkerPath).bOk);
		TestTrue(TEXT("Leaving none"), Target->GetAttributes().IsEmpty());
		TestFalse(TEXT("And nothing to save"), Target->IsModified());
	}

	TestTrue(*FString::Printf(TEXT("The attribute is written before the declaration: %s"), *TargetText),
		StripWhitespace(TargetText).Contains(TEXT("@ca_markerca_target<public>:=class")));

	const FVerseCodeModelTestScope Reparsed(TargetText, EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Target = Reparsed.FindSubjectClass(*this, TEXT("ca_target")))
	{
		TestTrue(TEXT("The build reads it back"), Target->GetAttributes().Num() == 1 && Target->GetAttributes()[0].ClassVersePath == MarkerPath);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeRemoveTest, "System.VerseCodeModel.ClassAttribute.Remove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath TaggedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_tagged"), EVerseCodeModelTestRoot::Epic);

	FString RemovedText;
	{
		const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ca_plain"));
		const TSharedPtr<FVerseCodeModelClass> Braced = Scope.FindSubjectClass(*this, TEXT("ca_braced"));
		if (!Plain.IsValid() || !Braced.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("Removing one the class does not have is refused"), Plain->RemoveAttribute(TaggedPath).bOk);

		TestTrue(TEXT("Removed"), Plain->RemoveAttribute(MarkerPath).bOk);
		TestFalse(TEXT("Removing again is refused"), Plain->RemoveAttribute(MarkerPath).bOk);
		TestTrue(TEXT("Removing modifies the class"), Plain->IsModified());
		TestTrue(TEXT("Gone from the list at once, as the next save writes it"), Plain->GetAttributes().IsEmpty());

		TestTrue(TEXT("Adding it back puts it back"), Plain->AddAttribute(MarkerPath).bOk);
		TestFalse(TEXT("Leaving the class as it was"), Plain->IsModified());
		TestTrue(TEXT("Listed once"), Plain->GetAttributes().Num() == 1 && Plain->GetAttributes()[0].ClassVersePath == MarkerPath);

		TestTrue(TEXT("Removed again"), Plain->RemoveAttribute(MarkerPath).bOk);
		TestTrue(TEXT("The braced form is removed too"), Braced->RemoveAttribute(TaggedPath).bOk);

		if (!Scope.GetCodeModel().Source().RegenerateClassSourceText(Plain->GetVersePath(), RemovedText))
		{
			AddError(TEXT("Not regenerated"));
			return false;
		}
	}

	const FString Stripped = StripWhitespace(RemovedText);
	TestFalse(*FString::Printf(TEXT("@ca_marker is gone: %s"), *RemovedText), Stripped.Contains(TEXT("@ca_marker")));
	TestFalse(*FString::Printf(TEXT("@ca_tagged{} is gone: %s"), *RemovedText), Stripped.Contains(TEXT("@ca_tagged")));
	TestTrue(*FString::Printf(TEXT("The declarations stay: %s"), *RemovedText),
		Stripped.Contains(TEXT("ca_plain<public>:=class{}")) && Stripped.Contains(TEXT("ca_braced<public>:=class{}")));

	const FVerseCodeModelTestScope Reparsed(RemovedText, EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Plain = Reparsed.FindSubjectClass(*this, TEXT("ca_plain")))
	{
		TestTrue(TEXT("The build reads none back"), Plain->GetAttributes().IsEmpty());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeAddedClassTest, "System.VerseCodeModel.ClassAttribute.AddedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeAddedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath AlonePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_added_alone"), EVerseCodeModelTestRoot::Epic);

	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AlonePath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Alone = CodeModel.FindClass(AlonePath).Pin();
	if (!TestNotNull(TEXT("Alone"), Alone.Get()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> Candidates;
	CodeModel.Query().GatherAttributeCandidates(AlonePath, Candidates);
	TestTrue(*FString::Printf(TEXT("A class no build has seen has candidates: %s"), *JoinVersePaths(Candidates)), Candidates.Contains(MarkerPath));

	TestTrue(TEXT("An added class takes an attribute"), Alone->AddAttribute(MarkerPath).bOk);

	FString AloneText;
	if (!TestTrue(TEXT("Alone regenerated"), CodeModel.Source().RegenerateClassSourceText(AlonePath, AloneText)))
	{
		return false;
	}

	TestTrue(*FString::Printf(TEXT("The skeleton carries the attribute: %s"), *AloneText),
		StripWhitespace(AloneText).Contains(TEXT("@ca_markerca_added_alone<public>:=class")));

	CodeModel.RemoveClass(AlonePath);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeValueExtractTest, "System.VerseCodeModel.ClassAttribute.Value.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeValueExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath NotedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_noted"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath NamedClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_named_attribute"), EVerseCodeModelTestRoot::Epic);
	const TSharedPtr<FVerseCodeModelClass> Annotated = Scope.FindSubjectClass(*this, TEXT("ca_annotated"));
	const TSharedPtr<FVerseCodeModelClass> Labelled = Scope.FindSubjectClass(*this, TEXT("ca_labelled"));
	if (!Annotated.IsValid() || !Labelled.IsValid())
	{
		return false;
	}

	// The braced form: an archetype of the attribute class, every member listed, the unwritten one at its default.
	const TSharedPtr<FVerseCodeModelValue> NotedValue = Annotated->GetMutableAttributeValue(NotedPath).Pin();
	const FVerseCodeModelArchetypeValue* Noted = CastNode<FVerseCodeModelArchetypeValue>(NotedValue.Get());
	if (!TestNotNull(*FString::Printf(TEXT("@ca_noted{...} holds an archetype: %s"), *DescribeValue(NotedValue)), Noted))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelValue> Note = Noted->GetElementValue(Noted->GetElementIndex(TEXT("Note"))).Pin();
	const TSharedPtr<const FVerseCodeModelValue> Level = Noted->GetElementValue(Noted->GetElementIndex(TEXT("Level"))).Pin();
	const FVerseCodeModelStringValue* NoteString = CastNode<FVerseCodeModelStringValue>(Note.Get());
	const FVerseCodeModelIntValue* LevelInt = CastNode<FVerseCodeModelIntValue>(Level.Get());
	TestTrue(TEXT("The written member is read"), NoteString != nullptr && NoteString->GetValue() == TEXT("hello"));
	TestTrue(TEXT("The unwritten one has the default the class declares"), LevelInt != nullptr && LevelInt->GetValue() == 0);

	// The call form: the constructor's parameter, the attribute named by the constructor.
	if (TestEqual(TEXT("@ca_named(...) is read"), Labelled->GetAttributes().Num(), 1))
	{
		const FVerseCodeModelAttribute& Attribute = Labelled->GetAttributes()[0];
		TestEqual(TEXT("By its class"), Attribute.ClassVersePath.ToString(), NamedClassPath.ToString());
		TestEqual(TEXT("Naming the constructor it calls"), Attribute.VersePath.ToString(),
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_named"), EVerseCodeModelTestRoot::Epic).ToString());

		const FVerseCodeModelStringValue* Name = CastNode<FVerseCodeModelStringValue>(Attribute.Value.Get());
		TestTrue(*FString::Printf(TEXT("Holding the argument: %s"), *DescribeValue(Attribute.Value)), Name != nullptr && Name->GetValue() == TEXT("first"));
	}

	TArray<const FVerseCodeModelNode*> Children;
	Annotated->GetChildNodes(Children);
	TestTrue(TEXT("The class lists the arguments among its children"), Children.Contains(NotedValue.Get()));
	TestTrue(TEXT("And holds them as their parent"), NotedValue->GetParentNode() == Annotated.Get());

	const TOptional<FVerseCodeModelNodePath> ArgumentsPath = NotedValue->GetNodePath();
	if (TestTrue(TEXT("The arguments have a node path"), ArgumentsPath.IsSet()))
	{
		TestEqual(TEXT("Which names the attribute"), ArgumentsPath->ToString(), FString(TEXT("@ca_noted")));
		TestTrue(TEXT("And resolves back to them"), Annotated->FindDescendant(*ArgumentsPath) == NotedValue.Get());
	}

	TestFalse(TEXT("Reading arguments modifies nothing"), Annotated->IsModified() || Labelled->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeValueEditTest, "System.VerseCodeModel.ClassAttribute.Value.Edit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeValueEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath NotedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_noted"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath NamedClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_named_attribute"), EVerseCodeModelTestRoot::Epic);

	FString EditedText;
	{
		const FVerseCodeModelTestScope Scope(ClassAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Annotated = Scope.FindSubjectClass(*this, TEXT("ca_annotated"));
		const TSharedPtr<FVerseCodeModelClass> Labelled = Scope.FindSubjectClass(*this, TEXT("ca_labelled"));
		if (!Annotated.IsValid() || !Labelled.IsValid())
		{
			return false;
		}

		FVerseCodeModelArchetypeValue* Noted = CastNode<FVerseCodeModelArchetypeValue>(Annotated->GetMutableAttributeValue(NotedPath).Pin().Get());
		FVerseCodeModelStringValue* Name = CastNode<FVerseCodeModelStringValue>(Labelled->GetMutableAttributeValue(NamedClassPath).Pin().Get());
		if (!TestNotNull(TEXT("Braced arguments"), Noted) || !TestNotNull(TEXT("Call argument"), Name))
		{
			return false;
		}

		FVerseCodeModelStringValue* Note = CastNode<FVerseCodeModelStringValue>(Noted->GetMutableElementValue(Noted->GetElementIndex(TEXT("Note"))).Pin().Get());
		FVerseCodeModelIntValue* Level = CastNode<FVerseCodeModelIntValue>(Noted->GetMutableElementValue(Noted->GetElementIndex(TEXT("Level"))).Pin().Get());
		if (!TestNotNull(TEXT("Note"), Note) || !TestNotNull(TEXT("Level"), Level))
		{
			return false;
		}

		TestTrue(TEXT("A written member is edited"), Note->SetValue(TEXT("bye")).bOk);
		TestTrue(TEXT("An unwritten one is set"), Level->SetValue(5).bOk);
		TestTrue(TEXT("The call argument is edited"), Name->SetValue(TEXT("second")).bOk);
		TestTrue(TEXT("Editing arguments modifies the class"), Annotated->IsModified() && Labelled->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("ca_annotated"), EditedText))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(EditedText);
	TestTrue(*FString::Printf(TEXT("The written member is patched: %s"), *EditedText), Stripped.Contains(TEXT("Note:=\"bye\"")));
	TestTrue(*FString::Printf(TEXT("The unwritten one is added: %s"), *EditedText), Stripped.Contains(TEXT("Level:=5")));
	TestTrue(*FString::Printf(TEXT("The call argument is patched: %s"), *EditedText), Stripped.Contains(TEXT("@ca_named(\"second\")ca_labelled")));

	const FVerseCodeModelTestScope Reparsed(EditedText, EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Annotated = Reparsed.FindSubjectClass(*this, TEXT("ca_annotated"));
	const TSharedPtr<FVerseCodeModelClass> Labelled = Reparsed.FindSubjectClass(*this, TEXT("ca_labelled"));
	if (Annotated.IsValid() && Labelled.IsValid())
	{
		const FVerseCodeModelArchetypeValue* Noted = CastNode<FVerseCodeModelArchetypeValue>(Annotated->GetMutableAttributeValue(NotedPath).Pin().Get());
		const FVerseCodeModelIntValue* Level = Noted != nullptr ? CastNode<FVerseCodeModelIntValue>(Noted->GetElementValue(Noted->GetElementIndex(TEXT("Level"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The build reads the set member back"), Level != nullptr && Level->GetValue() == 5);

		const FVerseCodeModelStringValue* Name = CastNode<FVerseCodeModelStringValue>(Labelled->GetMutableAttributeValue(NamedClassPath).Pin().Get());
		TestTrue(TEXT("And the call argument"), Name != nullptr && Name->GetValue() == TEXT("second"));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeValueAddTest, "System.VerseCodeModel.ClassAttribute.Value.Add", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeValueAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath NotedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_noted"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath NamedClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_named_attribute"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_added_noted"), EVerseCodeModelTestRoot::Epic);

	// The arguments of a new `@ca_noted{...}`: an archetype of the attribute class at its declared defaults, then edited.
	const auto MakeNotedArguments = [this](const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& AttributeClassVersePath, const TCHAR* MemberName, TFunctionRef<bool(FVerseCodeModelValue&)> Edit)
	{
		const TSharedPtr<FVerseCodeModelValue> Arguments = CodeModel.MakeValueForClass(AttributeClassVersePath);
		FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
		const TSharedPtr<FVerseCodeModelValue> Member = Archetype != nullptr ? Archetype->GetMutableElementValue(Archetype->GetElementIndex(MemberName)).Pin() : nullptr;
		TestTrue(*FString::Printf(TEXT("An archetype of the attribute class, %s edited: %s"), MemberName, *DescribeValue(Arguments)), Member.IsValid() && Edit(*Member));
		return Arguments;
	};

	FString AddedText;
	FString AddedClassText;
	{
		const FVerseCodeModelTestScope Scope(ClassAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Unmarked = Scope.FindSubjectClass(*this, TEXT("ca_unmarked"));
		const TSharedPtr<FVerseCodeModelClass> Annotated = Scope.FindSubjectClass(*this, TEXT("ca_annotated"));
		if (!Unmarked.IsValid() || !Annotated.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> Arguments = MakeNotedArguments(CodeModel, NotedPath, TEXT("Note"),
			[](FVerseCodeModelValue& Note) { FVerseCodeModelStringValue* String = CastNode<FVerseCodeModelStringValue>(&Note); return String != nullptr && String->SetValue(TEXT("added")); });
		if (!Arguments.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("Arguments of another class are refused"), Unmarked->AddAttribute(NamedClassPath, Arguments.ToSharedRef()).IsValid());
		TestFalse(TEXT("An attribute the source writes is refused: its arguments are edited instead"),
			Annotated->AddAttribute(NotedPath, CodeModel.MakeValueForClass(NotedPath).ToSharedRef()).IsValid());

		const TSharedPtr<FVerseCodeModelValue> Held = Unmarked->AddAttribute(NotedPath, Arguments.ToSharedRef()).Pin();
		TestTrue(TEXT("Added with arguments, handing back the class's own copy"), Held.IsValid() && Held != Arguments && Held->Equals(*Arguments));
		TestTrue(TEXT("The same one GetMutableAttributeValue reaches"), Held == Unmarked->GetMutableAttributeValue(NotedPath).Pin());

		FVerseCodeModelArchetypeValue* Given = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
		FVerseCodeModelStringValue* GivenNote = Given != nullptr ? CastNode<FVerseCodeModelStringValue>(Given->GetMutableElementValue(Given->GetElementIndex(TEXT("Note"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The given value is the caller's to edit still"), GivenNote != nullptr && GivenNote->SetValue(TEXT("not kept")));
		TestTrue(TEXT("Without touching the attribute's"), Held.IsValid() && !Held->Equals(*Arguments));

		TestFalse(TEXT("Adding again is refused"), Unmarked->AddAttribute(NotedPath, CodeModel.MakeValueForClass(NotedPath).ToSharedRef()).IsValid());
		TestTrue(TEXT("Adding modifies the class"), Unmarked->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("ca_unmarked"), AddedText))
		{
			return false;
		}

		// A class no build has seen writes it into its skeleton the same way.
		if (!TestTrue(TEXT("Class added"), CodeModel.AddClass(AddedPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
		const TSharedPtr<FVerseCodeModelValue> AddedArguments = MakeNotedArguments(CodeModel, NotedPath, TEXT("Level"),
			[](FVerseCodeModelValue& Level) { FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(&Level); return Int != nullptr && Int->SetValue(3); });
		if (!TestNotNull(TEXT("Added class"), Added.Get()) || !AddedArguments.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("An added class takes an attribute with arguments"), Added->AddAttribute(NotedPath, AddedArguments.ToSharedRef()).IsValid());
		TestTrue(TEXT("Added class regenerated"), CodeModel.Source().RegenerateClassSourceText(AddedPath, AddedClassText));
		CodeModel.RemoveClass(AddedPath);
	}

	// Only what differs from the declared defaults is written.
	const FString Stripped = StripWhitespace(AddedText);
	TestTrue(*FString::Printf(TEXT("Written as @ca_noted{...} before the declaration: %s"), *AddedText), Stripped.Contains(TEXT("@ca_noted{Note:=\"added\"}ca_unmarked<public>:=class")));
	TestTrue(*FString::Printf(TEXT("The added class's skeleton carries it: %s"), *AddedClassText), StripWhitespace(AddedClassText).Contains(TEXT("@ca_noted{Level:=3}ca_added_noted<public>:=class")));

	const FVerseCodeModelTestScope Reparsed(AddedText, EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Unmarked = Reparsed.FindSubjectClass(*this, TEXT("ca_unmarked")))
	{
		const FVerseCodeModelArchetypeValue* Noted = CastNode<FVerseCodeModelArchetypeValue>(Unmarked->GetMutableAttributeValue(NotedPath).Pin().Get());
		const FVerseCodeModelStringValue* Note = Noted != nullptr ? CastNode<FVerseCodeModelStringValue>(Noted->GetElementValue(Noted->GetElementIndex(TEXT("Note"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The build reads the arguments back"), Note != nullptr && Note->GetValue() == TEXT("added"));
		TestFalse(TEXT("As the source's now"), Unmarked->IsModified());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeValueRestoreTest, "System.VerseCodeModel.ClassAttribute.Value.Restore", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeValueRestoreTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath NamedClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_named_attribute"), EVerseCodeModelTestRoot::Epic);
	const TSharedPtr<FVerseCodeModelClass> Labelled = Scope.FindSubjectClass(*this, TEXT("ca_labelled"));
	if (!Labelled.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> Edited = Labelled->GetMutableAttributeValue(NamedClassPath).Pin();
	FVerseCodeModelStringValue* EditedName = CastNode<FVerseCodeModelStringValue>(Edited.Get());
	if (!TestNotNull(TEXT("Call argument"), EditedName))
	{
		return false;
	}

	TestTrue(TEXT("Edited"), EditedName->SetValue(TEXT("second")).bOk);
	TestTrue(TEXT("Removed"), Labelled->RemoveAttribute(NamedClassPath).bOk);
	TestTrue(TEXT("Its arguments are gone with it"), !Labelled->GetMutableAttributeValue(NamedClassPath).IsValid());

	TestTrue(TEXT("Put back"), Labelled->AddAttribute(NamedClassPath).bOk);
	const TSharedPtr<FVerseCodeModelValue> Restored = Labelled->GetMutableAttributeValue(NamedClassPath).Pin();
	const FVerseCodeModelStringValue* RestoredName = CastNode<FVerseCodeModelStringValue>(Restored.Get());
	TestTrue(*FString::Printf(TEXT("With the source's arguments, not the edit: %s"), *DescribeValue(Restored)), RestoredName != nullptr && RestoredName->GetValue() == TEXT("first"));
	TestTrue(TEXT("A copy of its own"), Restored.IsValid() && Restored != Edited);
	TestFalse(TEXT("Leaving the class as it was"), Labelled->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeValueEpicAttributeTest, "System.VerseCodeModel.ClassAttribute.Value.EpicAttribute", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeValueEpicAttributeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// One of Epic's own attribute classes, from the editor's packages: the program holds the defaults its members declare.
	const TCHAR* PanelSnippet = TEXT(R"(
		using { /Verse.org/Simulation }

		@editable_text_box{MultiLine := true}
		ca_text_panel<public> := class {}
	)");

	FString EditedText;
	{
		const FVerseCodeModelTestScope Scope(PanelSnippet, TArray<FString>(), EVerseCodeModelTestRoot::Epic, EVerseCodeModelPackageMode::ReuseEditorDigests);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Panel = Scope.FindSubjectClass(*this, TEXT("ca_text_panel"));
		if (!Panel.IsValid() || !TestEqual(TEXT("The attribute is read"), Panel->GetAttributes().Num(), 1))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> ArgumentsValue = Panel->GetMutableAttributeValue(Panel->GetAttributes()[0].ClassVersePath).Pin();
		FVerseCodeModelArchetypeValue* Arguments = CastNode<FVerseCodeModelArchetypeValue>(ArgumentsValue.Get());
		if (!TestNotNull(*FString::Printf(TEXT("Its arguments are an archetype: %s"), *DescribeValue(ArgumentsValue)), Arguments))
		{
			return false;
		}

		const FVerseCodeModelLogicValue* MultiLine = CastNode<FVerseCodeModelLogicValue>(Arguments->GetElementValue(Arguments->GetElementIndex(TEXT("MultiLine"))).Pin().Get());
		TestTrue(TEXT("The written member is read"), MultiLine != nullptr && MultiLine->GetValue());

		const TSharedPtr<FVerseCodeModelValue> MaxLengthValue = Arguments->GetMutableElementValue(Arguments->GetElementIndex(TEXT("MaxLength"))).Pin();
		FVerseCodeModelIntValue* MaxLength = CastNode<FVerseCodeModelIntValue>(MaxLengthValue.Get());
		if (!TestTrue(*FString::Printf(TEXT("An unwritten member has the default editable_text_box declares: %s"), *DescribeValue(MaxLengthValue)),
				MaxLength != nullptr && MaxLength->GetValue() == -1))
		{
			return false;
		}

		TestTrue(TEXT("And can be set"), MaxLength->SetValue(100).bOk);
		if (!Scope.RegenerateSource(*this, TEXT("ca_text_panel"), EditedText))
		{
			return false;
		}
	}

	TestTrue(*FString::Printf(TEXT("The set member is written into the braces: %s"), *EditedText),
		StripWhitespace(EditedText).Contains(TEXT("MaxLength:=100")));

	const FVerseCodeModelTestScope Reparsed(EditedText, TArray<FString>(), EVerseCodeModelTestRoot::Epic, EVerseCodeModelPackageMode::ReuseEditorDigests);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Panel = Reparsed.FindSubjectClass(*this, TEXT("ca_text_panel")))
	{
		const FVerseCodeModelArchetypeValue* Arguments = Panel->GetAttributes().Num() == 1
			? CastNode<FVerseCodeModelArchetypeValue>(Panel->GetAttributes()[0].Value.Get())
			: nullptr;
		const FVerseCodeModelIntValue* MaxLength = Arguments != nullptr
			? CastNode<FVerseCodeModelIntValue>(Arguments->GetElementValue(Arguments->GetElementIndex(TEXT("MaxLength"))).Pin().Get())
			: nullptr;
		TestTrue(TEXT("The build reads it back"), MaxLength != nullptr && MaxLength->GetValue() == 100);
	}

	return true;
}

namespace UE::VerseCodeModel::Tests
{

/** `@name(...)` through a constructor of two parameters, which passes its arguments as a tuple. */
static const TCHAR* ClassAttributeParametersSnippet = TEXT(R"(
	@attribscope_class
	ca_pair_attribute<public> := class<computes>(attribute):
	    Name<public>:string
	    Count<public>:int

	ca_pair<public><constructor>(Name:string, Count:int)<computes> := ca_pair_attribute:
	    Name := Name
	    Count := Count

	@ca_pair("first", 3)
	ca_paired<public> := class:
	    Value<public>:int = 1
)");

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeParametersTest, "System.VerseCodeModel.ClassAttribute.Parameters", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeParametersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath PairClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_pair_attribute"), EVerseCodeModelTestRoot::Epic);

	// An attribute's constructor is only declared in source under an Epic root.
	const FVerseCodeModelTestScope Scope(ClassAttributeParametersSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Paired = Scope.FindSubjectClass(*this, TEXT("ca_paired"));
	if (!Paired.IsValid())
	{
		return false;
	}

	const auto TestRead = [this, &Paired](const TCHAR* When, const TCHAR* ExpectedName, int64 ExpectedCount)
	{
		if (!TestEqual(*FString::Printf(TEXT("%s: one attribute"), When), Paired->GetAttributes().Num(), 1))
		{
			return;
		}

		const FVerseCodeModelAttribute& Attribute = Paired->GetAttributes()[0];
		const FVerseCodeModelTupleValue* Arguments = CastNode<FVerseCodeModelTupleValue>(Attribute.Value.Get());
		if (!TestNotNull(*FString::Printf(TEXT("%s: the arguments are a tuple: %s"), When, *DescribeValue(Attribute.Value)), Arguments)
			|| !TestEqual(*FString::Printf(TEXT("%s: one element per parameter"), When), Arguments->GetElementNum(), 2))
		{
			return;
		}

		const TSharedPtr<const FVerseCodeModelValue> NameValue = Arguments->GetElementValue(0).Pin();
		const TSharedPtr<const FVerseCodeModelValue> CountValue = Arguments->GetElementValue(1).Pin();
		const FVerseCodeModelStringValue* Name = CastNode<FVerseCodeModelStringValue>(NameValue.Get());
		const FVerseCodeModelIntValue* Count = CastNode<FVerseCodeModelIntValue>(CountValue.Get());
		TestTrue(*FString::Printf(TEXT("%s: the first parameter, a string"), When), Name != nullptr && Name->GetValue() == ExpectedName);
		TestTrue(*FString::Printf(TEXT("%s: the second, an int"), When), Count != nullptr && Count->GetValue() == ExpectedCount);
		TestTrue(*FString::Printf(TEXT("%s: each declared as its parameter"), When), CountValue.IsValid() && CountValue->GetDeclaredType() == FVerseCodeModelType::Int());
	};

	TestRead(TEXT("Read"), TEXT("first"), 3);
	TestFalse(TEXT("Reading modifies nothing"), Paired->IsModified());

	const TSharedPtr<FVerseCodeModelValue> ArgumentsValue = Paired->GetMutableAttributeValue(PairClassPath).Pin();
	FVerseCodeModelTupleValue* Arguments = CastNode<FVerseCodeModelTupleValue>(ArgumentsValue.Get());
	if (!TestNotNull(TEXT("The arguments to edit"), Arguments))
	{
		return false;
	}

	// An edit put back is no edit.
	TestTrue(TEXT("The count is edited"), Arguments->TrySetElementValue<FVerseCodeModelIntValue>(1, 9).bOk);
	TestTrue(TEXT("Editing an argument modifies the class"), Paired->IsModified());
	TestTrue(TEXT("The count is put back"), Arguments->TrySetElementValue<FVerseCodeModelIntValue>(1, 3).bOk);
	TestFalse(TEXT("Not modified once put back"), Paired->IsModified());

	TestTrue(TEXT("The name is edited"), Arguments->TrySetElementValue<FVerseCodeModelStringValue>(0, TEXT("second")).bOk);
	TestTrue(TEXT("The count is edited"), Arguments->TrySetElementValue<FVerseCodeModelIntValue>(1, 4).bOk);

	FString Text;
	if (!Scope.RegenerateSource(*this, TEXT("ca_paired"), Text))
	{
		return false;
	}

	TestTrue(*FString::Printf(TEXT("Each argument is patched in place: %s"), *Text), StripWhitespace(Text).Contains(TEXT("@ca_pair(\"second\",4)ca_paired")));

	if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Text)))
	{
		TestTrue(TEXT("The same node after the build"), CodeModel.FindClass(Paired->GetVersePath()).Pin() == Paired);
		TestRead(TEXT("After the build"), TEXT("second"), 4);
		TestFalse(TEXT("Nothing left to write"), Paired->IsModified());
	}

	// One argument alone, then a build of the unchanged source puts it back.
	const TSharedPtr<FVerseCodeModelValue> BuiltArgumentsValue = Paired->GetMutableAttributeValue(PairClassPath).Pin();
	FVerseCodeModelTupleValue* BuiltArguments = CastNode<FVerseCodeModelTupleValue>(BuiltArgumentsValue.Get());
	if (TestNotNull(TEXT("The arguments after the build"), BuiltArguments)
		&& TestTrue(TEXT("The count alone is edited"), BuiltArguments->TrySetElementValue<FVerseCodeModelIntValue>(1, 7).bOk))
	{
		FString OneEdited;
		if (Scope.RegenerateSource(*this, TEXT("ca_paired"), OneEdited))
		{
			TestTrue(*FString::Printf(TEXT("Only the count is patched: %s"), *OneEdited), StripWhitespace(OneEdited).Contains(TEXT("@ca_pair(\"second\",7)ca_paired")));
		}

		if (TestTrue(TEXT("A build of the saved source"), Scope.RecompileWithTexts(Text)))
		{
			TestRead(TEXT("After a build without the edit"), TEXT("second"), 4);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeCanAddTest, "System.VerseCodeModel.ClassAttribute.CanAdd", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeCanAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(ClassAttributeSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("ca_plain"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("ca_target"));
	const TSharedPtr<FVerseCodeModelClass> Shape = Scope.FindSubjectClass(*this, TEXT("ca_shape"));
	if (!Plain.IsValid() || !Target.IsValid() || !Shape.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath TaggedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_tagged"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath DataOnlyPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ca_data_only"), EVerseCodeModelTestRoot::Epic);

	TestTrue(TEXT("A class-scoped attribute on a class"), Target->CanAddAttribute(MarkerPath).bOk);
	TestTrue(TEXT("A struct-scoped one on a struct"), Shape->CanAddAttribute(TaggedPath).bOk);

	// Each refusal, and the mutator agreeing with it.
	const TPair<const TCHAR*, FVerseCodeModelResult> Refusals[] =
	{
		{ TEXT("A data-only attribute on a class"), Target->CanAddAttribute(DataOnlyPath) },
		{ TEXT("A class-only attribute on a struct"), Shape->CanAddAttribute(MarkerPath) },
		{ TEXT("A class that is not an attribute"), Target->CanAddAttribute(Shape->GetVersePath()) },
		{ TEXT("No path"), Target->CanAddAttribute(UE::Core::FVersePath()) },
		{ TEXT("An attribute the class already has"), Plain->CanAddAttribute(MarkerPath) },
	};
	for (const TPair<const TCHAR*, FVerseCodeModelResult>& Refusal : Refusals)
	{
		TestFalse(Refusal.Key, Refusal.Value.bOk);
		TestFalse(*FString::Printf(TEXT("%s: says why"), Refusal.Key), Refusal.Value.Reason.IsEmpty());
	}
	TestFalse(TEXT("AddAttribute refuses the data-only attribute too"), Target->AddAttribute(DataOnlyPath).bOk);
	TestFalse(TEXT("Nothing refused changed the class"), Target->IsModified() || Shape->IsModified() || Plain->IsModified());

	// The model's view: once the attribute is taken off, it can be put back.
	TestTrue(TEXT("The attribute is taken off"), Plain->RemoveAttribute(MarkerPath).bOk);
	TestTrue(TEXT("Then it can be added again"), Plain->CanAddAttribute(MarkerPath).bOk);

	if (TestTrue(TEXT("The target is removed"), CodeModel.RemoveClass(Target->GetVersePath()).bOk))
	{
		TestFalse(TEXT("A class on its way out takes no attribute"), Target->CanAddAttribute(MarkerPath).bOk);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
