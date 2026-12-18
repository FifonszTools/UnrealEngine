// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

/**
 * A field carrying `@name{...}`, one with an initializer and none, and one with no initializer. Built under the Epic
 * root: uLang lets only code under an Epic prefix subclass `attribute`, whatever the package's Verse scope.
 */
static const TCHAR* FieldAttributeValueSnippet = TEXT(R"(
	@attribscope_data
	fa_bound<public> := class<computes>(attribute):
	    Parameter<public>:string = ""
	    Scale<public>:int = 1

	@attribscope_data
	fa_other<public> := class<computes>(attribute):
	    Label<public>:string = ""

	@attribscope_class
	fa_class_only<public> := class<computes>(attribute) {}

	fa_subject<public> := class:
	    @fa_bound{Parameter := "Rate"}
	    Bound<public>:int = 1

	    Plain<public>:int = 2

	    Bare<public>:int
)");

static TSharedPtr<FVerseCodeModelValue> MakeBoundArguments(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& BoundPath, const TCHAR* Parameter, int64 Scale)
{
	const TSharedPtr<FVerseCodeModelValue> Arguments = CodeModel.MakeValueForClass(BoundPath);
	FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
	FVerseCodeModelStringValue* ParameterValue = Archetype != nullptr ? CastNode<FVerseCodeModelStringValue>(Archetype->GetMutableElementValue(Archetype->GetElementIndex(TEXT("Parameter"))).Pin().Get()) : nullptr;
	FVerseCodeModelIntValue* ScaleValue = Archetype != nullptr ? CastNode<FVerseCodeModelIntValue>(Archetype->GetMutableElementValue(Archetype->GetElementIndex(TEXT("Scale"))).Pin().Get()) : nullptr;
	const bool bIsEdited = ParameterValue != nullptr && ScaleValue != nullptr && ParameterValue->SetValue(Parameter).bOk && ScaleValue->SetValue(Scale).bOk;
	return Test.TestTrue(TEXT("An archetype of the attribute class is made and edited"), bIsEdited) ? Arguments : nullptr;
}

/** The one attribute Field carries, when it is `@fa_bound{...}` with these arguments. */
static bool TestBoundAttribute(FAutomationTestBase& Test, const FVerseCodeModelField& Field, const UE::Core::FVersePath& BoundPath, const TCHAR* Parameter, int64 Scale)
{
	const FString FieldName = Field.GetName().ToString();
	if (!Test.TestEqual(*FString::Printf(TEXT("%s carries one attribute"), *FieldName), Field.GetAttributes().Num(), 1))
	{
		return false;
	}

	const FVerseCodeModelAttribute& Attribute = Field.GetAttributes()[0];
	Test.TestTrue(*FString::Printf(TEXT("%s's attribute is named by its class"), *FieldName), Attribute.VersePath == BoundPath && Attribute.ClassVersePath == BoundPath);
	Test.TestFalse(*FString::Printf(TEXT("%s's attribute holds no call argument"), *FieldName), Attribute.Argument.IsSet());

	const FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Attribute.Value.Get());
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s's attribute holds an archetype"), *FieldName), Archetype))
	{
		return false;
	}

	const FVerseCodeModelStringValue* ParameterValue = CastNode<FVerseCodeModelStringValue>(Archetype->GetElementValue(Archetype->GetElementIndex(TEXT("Parameter"))).Pin().Get());
	const FVerseCodeModelIntValue* ScaleValue = CastNode<FVerseCodeModelIntValue>(Archetype->GetElementValue(Archetype->GetElementIndex(TEXT("Scale"))).Pin().Get());
	Test.TestTrue(*FString::Printf(TEXT("%s's Parameter is %s"), *FieldName, Parameter), ParameterValue != nullptr && ParameterValue->GetValue() == Parameter);
	Test.TestTrue(*FString::Printf(TEXT("%s's Scale is %lld"), *FieldName, Scale), ScaleValue != nullptr && ScaleValue->GetValue() == Scale);
	return true;
}

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldAttributeValueExtractTest, "System.VerseCodeModel.FieldAttribute.Value.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldAttributeValueExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(FieldAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath BoundPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("fa_bound"), EVerseCodeModelTestRoot::Epic);
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("fa_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	// The unwritten member is read at the default the attribute class declares.
	const TSharedPtr<const FVerseCodeModelField> Bound = Subject->GetField(TEXT("Bound")).Pin();
	if (TestNotNull(TEXT("Bound"), Bound.Get()))
	{
		TestBoundAttribute(*this, *Bound, BoundPath, TEXT("Rate"), 1);
	}

	const TSharedPtr<const FVerseCodeModelField> Plain = Subject->GetField(TEXT("Plain")).Pin();
	TestTrue(TEXT("A field with no attribute lists none"), Plain.IsValid() && Plain->GetAttributes().IsEmpty());
	TestFalse(TEXT("Reading arguments modifies nothing"), Subject->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldAttributeValueRegenerateTest, "System.VerseCodeModel.FieldAttribute.Value.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldAttributeValueRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath BoundPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("fa_bound"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath OtherPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("fa_other"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath ClassOnlyPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("fa_class_only"), EVerseCodeModelTestRoot::Epic);

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(FieldAttributeValueSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("fa_subject"));
		if (!Subject.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelField> Bound = Subject->GetMutableField(TEXT("Bound")).Pin();
		const TSharedPtr<FVerseCodeModelField> Plain = Subject->GetMutableField(TEXT("Plain")).Pin();
		const TSharedPtr<FVerseCodeModelField> Bare = Subject->GetMutableField(TEXT("Bare")).Pin();
		if (!TestNotNull(TEXT("Bound"), Bound.Get()) || !TestNotNull(TEXT("Plain"), Plain.Get()) || !TestNotNull(TEXT("Bare"), Bare.Get()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelValue> Changed = MakeBoundArguments(*this, CodeModel, BoundPath, TEXT("Speed"), 3);
		const TSharedPtr<FVerseCodeModelValue> ForPlain = MakeBoundArguments(*this, CodeModel, BoundPath, TEXT("Life"), 1);
		const TSharedPtr<FVerseCodeModelValue> Defaults = CodeModel.MakeValueForClass(BoundPath);
		if (!Changed.IsValid() || !ForPlain.IsValid() || !TestTrue(TEXT("Default arguments are made"), Defaults.IsValid()))
		{
			return false;
		}

		TestTrue(TEXT("A field may take an attribute a data member carries"), Plain->CanAddAttribute(BoundPath).bOk);
		TestFalse(TEXT("An attribute only classes carry is refused"), Plain->CanAddAttribute(ClassOnlyPath).bOk);
		TestFalse(TEXT("One the field already has is refused"), Bound->CanAddAttribute(BoundPath).bOk);
		TestFalse(TEXT("Arguments of another class are refused"), Plain->AddAttribute(OtherPath, Changed.ToSharedRef()).IsValid());
		TestFalse(TEXT("Arguments that are not an archetype are refused"), Plain->AddAttribute(BoundPath, FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid());
		TestTrue(TEXT("A refusal adds nothing"), Plain->GetAttributes().IsEmpty());

		TestTrue(TEXT("The braced attribute is taken out"), Bound->RemoveAttribute(BoundPath).bOk);
		TestTrue(TEXT("The class is modified"), Subject->IsModified());
		TestFalse(TEXT("One the source writes is not added with arguments: its own are edited instead"), Bound->AddAttribute(BoundPath, Changed.ToSharedRef()).IsValid());
		TestTrue(TEXT("It is put back as the source writes it"), Bound->AddAttribute(BoundPath).bOk);
		TestBoundAttribute(*this, *Bound, BoundPath, TEXT("Rate"), 1);
		TestFalse(TEXT("Which leaves nothing to write"), Subject->IsModified());

		// Edited where they are, as a class's attribute's arguments are.
		FVerseCodeModelArchetypeValue* Held = CastNode<FVerseCodeModelArchetypeValue>(Bound->GetMutableAttributeValue(BoundPath).Pin().Get());
		FVerseCodeModelStringValue* HeldParameter = Held != nullptr ? CastNode<FVerseCodeModelStringValue>(Held->GetMutableElementValue(Held->GetElementIndex(TEXT("Parameter"))).Pin().Get()) : nullptr;
		FVerseCodeModelIntValue* HeldScale = Held != nullptr ? CastNode<FVerseCodeModelIntValue>(Held->GetMutableElementValue(Held->GetElementIndex(TEXT("Scale"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The source's arguments are edited in place"), HeldParameter != nullptr && HeldScale != nullptr && HeldParameter->SetValue(TEXT("Speed")).bOk && HeldScale->SetValue(3).bOk);
		TestTrue(TEXT("Which modifies the class"), Subject->IsModified());
		TestFalse(TEXT("A field with none has no arguments to edit"), Plain->GetMutableAttributeValue(BoundPath).IsValid());

		const TSharedPtr<FVerseCodeModelValue> PlainHeld = Plain->AddAttribute(BoundPath, ForPlain.ToSharedRef()).Pin();
		TestTrue(TEXT("A field with none takes one, handing back its own copy"), PlainHeld.IsValid() && PlainHeld != ForPlain && PlainHeld->Equals(*ForPlain));
		TestTrue(TEXT("The same one GetMutableAttributeValue reaches"), PlainHeld == Plain->GetMutableAttributeValue(BoundPath).Pin());
		TestTrue(TEXT("A field with no initializer takes one with every argument at its default"), Bare->AddAttribute(BoundPath, Defaults.ToSharedRef()).IsValid());

		// The field keeps a copy: the caller's value is its own to edit still.
		FVerseCodeModelArchetypeValue* Given = CastNode<FVerseCodeModelArchetypeValue>(ForPlain.Get());
		FVerseCodeModelStringValue* GivenParameter = Given != nullptr ? CastNode<FVerseCodeModelStringValue>(Given->GetMutableElementValue(Given->GetElementIndex(TEXT("Parameter"))).Pin().Get()) : nullptr;
		TestTrue(TEXT("The given value is edited afterwards"), GivenParameter != nullptr && GivenParameter->SetValue(TEXT("not kept")).bOk);
		TestBoundAttribute(*this, *Plain, BoundPath, TEXT("Life"), 1);

		const TSharedPtr<FVerseCodeModelField> Added = Subject->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
		const TSharedPtr<FVerseCodeModelValue> ForAdded = MakeBoundArguments(*this, CodeModel, BoundPath, TEXT("New"), 2);
		if (!TestNotNull(TEXT("A field is added"), Added.Get()) || !ForAdded.IsValid())
		{
			return false;
		}
		TestTrue(TEXT("An added field takes one"), Added->AddAttribute(BoundPath, ForAdded.ToSharedRef()).IsValid());

		if (!Scope.RegenerateSource(*this, TEXT("fa_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	// Only what differs from the declared defaults is written.
	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestFalse(TEXT("The old arguments are gone"), Stripped.Contains(TEXT("\"Rate\"")));
	TestTrue(TEXT("The new arguments are written"), Stripped.Contains(TEXT("Parameter:=\"Speed\"")) && Stripped.Contains(TEXT("Scale:=3")));
	TestTrue(TEXT("A field with none is given one"), Stripped.Contains(TEXT("@fa_bound{Parameter:=\"Life\"}Plain<public>:int=2")));
	TestTrue(TEXT("Arguments all at their defaults are written empty"), Stripped.Contains(TEXT("@fa_bound{}Bare<public>:int")));
	TestTrue(TEXT("An added field is declared with its attribute"), Stripped.Contains(TEXT("Parameter:=\"New\"")) && Stripped.Contains(TEXT("Scale:=2")));
	TestFalse(TEXT("The value edited after the add is not written"), Stripped.Contains(TEXT("not kept")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText, EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Reparsed.FindSubjectClass(*this, TEXT("fa_subject")))
	{
		const TSharedPtr<const FVerseCodeModelField> Bound = Subject->GetField(TEXT("Bound")).Pin();
		const TSharedPtr<const FVerseCodeModelField> Plain = Subject->GetField(TEXT("Plain")).Pin();
		const TSharedPtr<const FVerseCodeModelField> Bare = Subject->GetField(TEXT("Bare")).Pin();
		const TSharedPtr<const FVerseCodeModelField> Added = Subject->GetField(TEXT("Added")).Pin();
		if (TestNotNull(TEXT("Reparsed Bound"), Bound.Get()))
		{
			TestBoundAttribute(*this, *Bound, BoundPath, TEXT("Speed"), 3);
		}
		if (TestNotNull(TEXT("Reparsed Plain"), Plain.Get()))
		{
			TestBoundAttribute(*this, *Plain, BoundPath, TEXT("Life"), 1);
		}
		if (TestNotNull(TEXT("Reparsed Bare"), Bare.Get()))
		{
			TestBoundAttribute(*this, *Bare, BoundPath, TEXT(""), 1);
		}
		if (TestNotNull(TEXT("Reparsed Added"), Added.Get()))
		{
			TestBoundAttribute(*this, *Added, BoundPath, TEXT("New"), 2);
		}

		TestFalse(TEXT("Nothing left to write"), Subject->IsModified());
	}

	return true;
}

namespace UE::VerseCodeModel::Tests
{

/** A parametric @editable, one attribute with arguments and one bare. */
static const TCHAR* ParametricAttributeSnippet = TEXT(R"(
	using { /Verse.org/Simulation }

	fa_editables<public> := class:
	    @editable_slider(float){MinValue := option{1.0}}
	    Slid<public>:float = 2.0

	    @editable_text_box{MultiLine := true}
	    Grouped<public>:string = "a"

	    @editable_text_box
	    Bare<public>:string = "b"
)");

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldAttributeParametricTest, "System.VerseCodeModel.FieldAttribute.Value.Parametric", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldAttributeParametricTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath SliderPath = MakeVersePath(TEXT("/Verse.org/Simulation/editable_slider"));
	const UE::Core::FVersePath EditablePath = MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath TextBoxPath = MakeVersePath(TEXT("/Verse.org/Simulation/editable_text_box"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(ParametricAttributeSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("fa_editables"));
		const TSharedPtr<FVerseCodeModelField> Slid = Subject.IsValid() ? Subject->GetMutableField(TEXT("Slid")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Grouped = Subject.IsValid() ? Subject->GetMutableField(TEXT("Grouped")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Bare = Subject.IsValid() ? Subject->GetMutableField(TEXT("Bare")).Pin() : nullptr;
		if (!TestNotNull(TEXT("Slid"), Slid.Get()) || !TestNotNull(TEXT("Grouped"), Grouped.Get()) || !TestNotNull(TEXT("Bare"), Bare.Get())
			|| !TestEqual(TEXT("Slid carries one attribute"), Slid->GetAttributes().Num(), 1)
			|| !TestEqual(TEXT("Grouped carries one attribute"), Grouped->GetAttributes().Num(), 1))
		{
			return false;
		}

		const FVerseCodeModelAttribute& Slider = Slid->GetAttributes()[0];
		TestTrue(TEXT("A parametric attribute is named by the parametric class's path"), Slider.VersePath == SliderPath && Slider.ClassVersePath == SliderPath);
		const FVerseCodeModelArchetypeValue* SliderArguments = CastNode<FVerseCodeModelArchetypeValue>(Slider.Value.Get());
		if (TestNotNull(TEXT("Its arguments are an archetype"), SliderArguments))
		{
			TestTrue(TEXT("Declared with its type argument"), SliderArguments->GetDeclaredType() == FVerseCodeModelType::Named(SliderPath, { FVerseCodeModelType::Float() }));
		}

		TestTrue(TEXT("A braced attribute holds its arguments"), CastNode<FVerseCodeModelArchetypeValue>(Grouped->GetAttributes()[0].Value.Get()) != nullptr);
		TestFalse(TEXT("Reading arguments modifies nothing"), Subject->IsModified());

		const auto MakeTextBoxArguments = [&TextBoxPath]()
		{
			TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Arguments;
			Arguments.Emplace(TEXT("MaxLength"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(12));
			return FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(TextBoxPath, MoveTemp(Arguments), true);
		};

		TestFalse(TEXT("Arguments for an attribute the member does not hold are refused"), Bare->CanAddAttributeArguments(SliderPath, Scope.GetCodeModel().MakeValueForClass(SliderPath).ToSharedRef()).bOk);
		TestFalse(TEXT("So are arguments of another class"), Bare->CanAddAttributeArguments(TextBoxPath, Scope.GetCodeModel().MakeValueForClass(SliderPath).ToSharedRef()).bOk);
		TestTrue(TEXT("Arguments of its class are taken"), Bare->CanAddAttributeArguments(TextBoxPath, MakeTextBoxArguments()).bOk);
		TestFalse(TEXT("A bare attribute has no arguments to take off"), Bare->CanRemoveAttributeArguments(TextBoxPath).bOk);
		TestFalse(TEXT("And taking them off is refused"), Bare->RemoveAttributeArguments(TextBoxPath).bOk);
		TestFalse(TEXT("Which leaves the class unmodified"), Subject->IsModified());

		TestFalse(TEXT("An attribute with arguments takes no more"), Grouped->CanAddAttributeArguments(TextBoxPath, MakeTextBoxArguments()).bOk);
		TestTrue(TEXT("Its arguments can be taken off"), Grouped->CanRemoveAttributeArguments(TextBoxPath).bOk);
		TestTrue(TEXT("And are"), Grouped->RemoveAttributeArguments(TextBoxPath).bOk && !Grouped->GetAttributes()[0].Value.IsValid());
		TestFalse(TEXT("Leaving none to take off"), Grouped->CanRemoveAttributeArguments(TextBoxPath).bOk);
		TestTrue(TEXT("The class is modified"), Subject->IsModified());
		TestTrue(TEXT("Put back as the source writes it"), Grouped->RemoveAttribute(TextBoxPath).bOk && Grouped->AddAttribute(TextBoxPath).bOk);
		TestFalse(TEXT("The class is unmodified again"), Subject->IsModified());

		const TVerseCodeModelNodeResult<FVerseCodeModelValue> Given = Bare->AddAttributeArguments(TextBoxPath, MakeTextBoxArguments());
		TestTrue(TEXT("A bare attribute is given arguments, the member's copy returned"), Given.IsValid() && Given.Pin() == Bare->GetMutableAttributeValue(TextBoxPath).Pin());
		TestTrue(TEXT("Taking them off again is accepted"), Bare->RemoveAttributeArguments(TextBoxPath).bOk);
		TestFalse(TEXT("And leaves the class as the source writes it"), Subject->IsModified());

		TestTrue(TEXT("Given again for the save"), Bare->AddAttributeArguments(TextBoxPath, MakeTextBoxArguments()).IsValid());
		TestTrue(TEXT("A braced attribute is swapped for a bare one of another class"), Slid->RemoveAttribute(SliderPath).bOk && Slid->AddAttribute(EditablePath).bOk);
		TestTrue(TEXT("The class is modified"), Subject->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("fa_editables"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The bare attribute is written with its arguments"), Stripped.Contains(TEXT("@editable_text_box{MaxLength:=12}Bare<public>:string=\"b\"")));
	TestTrue(TEXT("The slider is gone, its arguments with it"), Stripped.Contains(TEXT("@editableSlid<public>:float=2.0")) && !Stripped.Contains(TEXT("editable_slider")));
	TestTrue(TEXT("The kept attribute keeps its arguments"), Stripped.Contains(TEXT("@editable_text_box{MultiLine:=true}Grouped")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Reparsed.FindSubjectClass(*this, TEXT("fa_editables")))
	{
		const TSharedPtr<const FVerseCodeModelField> Bare = Subject->GetField(TEXT("Bare")).Pin();
		const FVerseCodeModelArchetypeValue* BareArguments = Bare.IsValid() && Bare->GetAttributes().Num() == 1 ? CastNode<FVerseCodeModelArchetypeValue>(Bare->GetAttributes()[0].Value.Get()) : nullptr;
		const FVerseCodeModelIntValue* MaxLength = BareArguments != nullptr ? CastNode<FVerseCodeModelIntValue>(BareArguments->GetElementValueByName(TEXT("MaxLength")).Pin().Get()) : nullptr;
		TestTrue(TEXT("Rebuilt, the arguments are read back"), MaxLength != nullptr && MaxLength->GetValue() == 12);
		TestFalse(TEXT("Nothing left to write"), Subject->IsModified());
	}

	return true;
}

namespace UE::VerseCodeModel::Tests
{

/** Fields a subclass overrides or a concrete subclass inherits, and an override that is final. */
static const TCHAR* FieldFinalSnippet = TEXT(R"(
	using { /Verse.org/Simulation }

	fb_base<public> := class:
	    Kept<public>:int = 1
	    Overridden<public>:int = 2
	    Bare<public>:int = 3

	fb_sub<public> := class(fb_base):
	    Overridden<override>:int = 4
	    Sealed<public>:int = 5

	fb_concrete<public> := class<concrete>(fb_sub) {}

	fb_leaf<public> := class(fb_sub):
	    Sealed<override><final>:int = 6
)");

/** A field with no value, whose var states a level and which carries an attribute. */
static const TCHAR* FieldInitializerRemovalsSnippet = TEXT(R"(
	using { /Verse.org/Simulation }

	fi_subject<public> := class:
	    @editable
	    var<private> Loose<public>:int
	    Other<public>:int = 1
)");

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldFinalTest, "System.VerseCodeModel.FieldAttribute.Final", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldFinalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(FieldFinalSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("fb_base"));
		const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("fb_sub"));
		const TSharedPtr<FVerseCodeModelClass> Leaf = Scope.FindSubjectClass(*this, TEXT("fb_leaf"));
		const TSharedPtr<FVerseCodeModelField> Kept = Base.IsValid() ? Base->GetMutableField(TEXT("Kept")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Overridden = Base.IsValid() ? Base->GetMutableField(TEXT("Overridden")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Bare = Base.IsValid() ? Base->GetMutableField(TEXT("Bare")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Sealed = Sub.IsValid() ? Sub->GetMutableField(TEXT("Sealed")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> LeafSealed = Leaf.IsValid() ? Leaf->GetMutableField(TEXT("Sealed")).Pin() : nullptr;
		if (!TestNotNull(TEXT("Kept"), Kept.Get()) || !TestNotNull(TEXT("Overridden"), Overridden.Get()) || !TestNotNull(TEXT("Bare"), Bare.Get())
			|| !TestNotNull(TEXT("Sealed"), Sealed.Get()) || !TestNotNull(TEXT("The leaf's Sealed"), LeafSealed.Get()))
		{
			return false;
		}

		const EVerseCodeModelMemberSpecifier Final = EVerseCodeModelMemberSpecifier::Final;
		TestEqual(TEXT("Final is spelled as Verse writes it"), FString(LexToString(Final)), FString(TEXT("final")));
		TestTrue(TEXT("A field nothing overrides can be final"), Kept->CanAddSpecifier(Final).bOk);
		TestFalse(TEXT("A field a subclass overrides cannot"), Overridden->CanAddSpecifier(Final).bOk);
		TestFalse(TEXT("Nor a subclass's field its own subclass overrides"), Sealed->CanAddSpecifier(Final).bOk);
		TestFalse(TEXT("A field that is not final has no final to take off"), Kept->CanRemoveSpecifier(Final).bOk);

		TestTrue(TEXT("Kept is made final"), Kept->AddSpecifier(Final).bOk);
		TestTrue(TEXT("Which it then is"), Kept->IsFinal() && Kept->HasSpecifier(Final) && Kept->GetSpecifiers() == TArray<EVerseCodeModelMemberSpecifier>{ Final });
		TestTrue(TEXT("The class is modified"), Base->IsModified());
		TestTrue(TEXT("Making it final again is accepted"), Kept->CanAddSpecifier(Final).bOk && Kept->AddSpecifier(Final).bOk);
		TestEqual(TEXT("And holds it once"), Kept->GetSpecifiers().Num(), 1);
		TestFalse(TEXT("A final field keeps its value"), Kept->CanRemoveInitializer().bOk);
		TestTrue(TEXT("Its final can be taken off"), Kept->CanRemoveSpecifier(Final).bOk && Kept->RemoveSpecifier(Final).bOk && !Kept->IsFinal());
		TestFalse(TEXT("Not twice"), Kept->RemoveSpecifier(Final).bOk);
		TestFalse(TEXT("Which leaves the class as the source writes it"), Base->IsModified());

		TestFalse(TEXT("A field with a value takes no initializer"), Kept->CanAddInitializer().bOk);
		TestFalse(TEXT("A field a concrete subclass inherits keeps its value"), Bare->CanRemoveInitializer().bOk);
		TestTrue(TEXT("One overridden above the concrete subclass may lose it"), Overridden->CanRemoveInitializer().bOk);
		TestTrue(TEXT("And does"), Overridden->RemoveInitializer().bOk && Overridden->GetInitializer() == EVerseCodeModelFieldInitializer::Missing);
		TestFalse(TEXT("Not twice"), Overridden->CanRemoveInitializer().bOk);
		TestFalse(TEXT("Then the override covering the concrete subclass cannot be dropped"), Sub->ClearFieldOverride(TEXT("Overridden")).IsValid());
		TestTrue(TEXT("A field without a value may be given one"), Overridden->CanAddInitializer().bOk);
		TestTrue(TEXT("Its value is given back"), Overridden->AddInitializer().bOk && Overridden->GetInitializer() == EVerseCodeModelFieldInitializer::Declared);

		const UE::Core::FVersePath CategoryPath = MakeVersePath(TEXT("/Verse.org/Simulation/category"));
		if (TestTrue(TEXT("A category is written with a text argument"), Kept->AddAttribute(CategoryPath, FString(TEXT("Stats"))).bOk))
		{
			const UE::Core::FVersePath CategoryClassPath = Kept->GetAttributes().Last().ClassVersePath;
			TestFalse(TEXT("Which takes no arguments"), Kept->CanAddAttributeArguments(CategoryClassPath, FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(CategoryClassPath, TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>>(), true)).bOk);
			TestFalse(TEXT("And has none to take off"), Kept->CanRemoveAttributeArguments(CategoryClassPath).bOk);
			TestTrue(TEXT("The category is taken off again"), Kept->RemoveAttribute(CategoryPath).bOk);
		}

		TestTrue(TEXT("An override is read as final"), LeafSealed->IsFinal());
		const FString Exported = StripWhitespace(LeafSealed->ExportVerseText().Get(FString()));
		TestTrue(TEXT("And exported as final"), Exported.Contains(TEXT("Sealed<override><final>:int=6")));
		TestTrue(TEXT("Its final can be taken off"), LeafSealed->RemoveSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
		TestTrue(TEXT("The leaf is modified"), Leaf->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("fb_leaf"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The override keeps <override> alone"), Stripped.Contains(TEXT("Sealed<override>:int=6")) && !Stripped.Contains(TEXT("<final>")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Leaf = Reparsed.FindSubjectClass(*this, TEXT("fb_leaf")))
	{
		const TSharedPtr<FVerseCodeModelField> LeafSealed = Leaf->GetMutableField(TEXT("Sealed")).Pin();
		TestTrue(TEXT("Rebuilt, the override is not final"), LeafSealed.IsValid() && !LeafSealed->IsFinal());
		TestTrue(TEXT("And can be made final again"), LeafSealed.IsValid() && LeafSealed->CanAddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldInitializerRemovalsTest, "System.VerseCodeModel.FieldAttribute.InitializerWithRemovals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldInitializerRemovalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(FieldInitializerRemovalsSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("fi_subject"));
		const TSharedPtr<FVerseCodeModelField> Loose = Subject.IsValid() ? Subject->GetMutableField(TEXT("Loose")).Pin() : nullptr;
		if (!TestNotNull(TEXT("Loose"), Loose.Get()) || !TestEqual(TEXT("Loose carries one attribute"), Loose->GetAttributes().Num(), 1))
		{
			return false;
		}

		const UE::Core::FVersePath EditablePath = Loose->GetAttributes()[0].VersePath;
		TestTrue(TEXT("The level is taken off the var"), Loose->ClearVarAccess());
		TestTrue(TEXT("The attribute is taken out"), Loose->RemoveAttribute(EditablePath).bOk);
		TestTrue(TEXT("The field is given a value"), Loose->AddInitializer().bOk);

		if (!Scope.RegenerateSource(*this, TEXT("fi_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The field has a value"), Stripped.Contains(TEXT("varLoose<public>:int=")));
	TestFalse(TEXT("Its var states no level"), Stripped.Contains(TEXT("var<private>")));
	TestFalse(TEXT("Its attribute is gone"), Stripped.Contains(TEXT("@editable")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Reparsed.FindSubjectClass(*this, TEXT("fi_subject")))
	{
		const TSharedPtr<FVerseCodeModelField> Loose = Subject->GetMutableField(TEXT("Loose")).Pin();
		TestTrue(TEXT("Rebuilt, the field declares a value"), Loose.IsValid() && Loose->GetInitializer() == EVerseCodeModelFieldInitializer::Declared);
		TestTrue(TEXT("Carries no attribute"), Loose.IsValid() && Loose->GetAttributes().IsEmpty());
		TestTrue(TEXT("And its var states no level"), Loose.IsValid() && !Loose->GetVarAccess().IsExplicit());
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
