// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelAttribute.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelEditorTestFile.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

static TSharedPtr<const FVerseCodeModelStringValue> FindFieldMessage(FAutomationTestBase& Test, const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	if (!Test.TestNotNull(*FString::Printf(TEXT("%s is a field of the class"), FieldName), Field.Get()))
	{
		return nullptr;
	}

	Test.TestTrue(*FString::Printf(TEXT("%s is declared as message"), FieldName), Field->GetType() == FVerseCodeModelType::Message());
	const TSharedPtr<const FVerseCodeModelStringValue> Text = CastNode<FVerseCodeModelStringValue>(Field->GetValue().Pin());
	Test.TestNotNull(*FString::Printf(TEXT("%s holds its text"), FieldName), Text.Get());
	return Text;
}

/** A module's messages and a constant, and a class whose attributes name a message, take no argument, or write a literal. */
static const TCHAR* MessageArgumentSnippet = TEXT(R"(
	using { /Verse.org/Simulation }

	ma_module<public> := module:
	    ma_tip<localizes>:message = "Tip text"
	    ma_other_tip<localizes>:message = "Other text"
	    ma_max_length<public>:int = 20

	    ma_subject<public> := class:
	        @editable{ToolTip := ma_tip}
	        Slid<public>:int = 1

	        @editable
	        Other<public>:int = 2

	        @editable_text_box{MaxLength := 12}
	        Boxed<public>:string = "a"
)");

static TSharedPtr<FVerseCodeModelArchetypeValue> FindAttributeArguments(FAutomationTestBase& Test, FVerseCodeModelField& Field, const UE::Core::FVersePath& AttributeClassPath)
{
	const TSharedPtr<FVerseCodeModelArchetypeValue> Arguments = CastNode<FVerseCodeModelArchetypeValue>(Field.GetMutableAttributeValue(AttributeClassPath).Pin());
	Test.TestNotNull(*FString::Printf(TEXT("%s has the arguments of %s"), *Field.GetName().ToString(), *AttributeClassPath.ToString()), Arguments.Get());
	return Arguments;
}

/** The ToolTip argument of the member's @editable, which names a message as any initializer names a constant. */
static TSharedPtr<FVerseCodeModelExpressionValue> FindToolTipArgument(FAutomationTestBase& Test, FVerseCodeModelField& Field, const UE::Core::FVersePath& EditablePath)
{
	const TSharedPtr<FVerseCodeModelValue> Arguments = Field.GetMutableAttributeValue(EditablePath).Pin();
	FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
	const TSharedPtr<FVerseCodeModelValue> ToolTip = Archetype != nullptr ? Archetype->GetMutableElementValueByName(TEXT("ToolTip")).Pin() : nullptr;
	const FString FieldName = Field.GetName().ToString();
	Test.AddInfo(FString::Printf(TEXT("%s: arguments are %s, ToolTip is %s '%s'"), *FieldName,
		Arguments.IsValid() ? LexToString(Arguments->GetNodeKind()) : TEXT("missing"),
		ToolTip.IsValid() ? LexToString(ToolTip->GetNodeKind()) : TEXT("missing"),
		ToolTip.IsValid() ? *ToolTip->ToDisplayString() : TEXT("")));
	const TSharedPtr<FVerseCodeModelExpressionValue> Expression = CastNode<FVerseCodeModelExpressionValue>(ToolTip);
	Test.TestNotNull(*FString::Printf(TEXT("%s's ToolTip is an expression"), *FieldName), Expression.Get());
	return Expression;
}

static FString JoinMessageVersePaths(const TArray<UE::Core::FVersePath>& VersePaths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Texts.Add(VersePath.ToString());
	}
	return FString::Join(Texts, TEXT(", "));
}

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageValueChangeTest, "System.VerseCodeModel.Value.Message.RegenerateChangedText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageValueChangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			message_change_subject<public> := class:
			    Greeting<localizes><public>:message = "Hello"
			    Kept<localizes><public>:message = "Stay"
		)"), { TEXT("/Verse.org/Verse") });

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("message_change_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelStringValue> Greeting = FindFieldMessage(*this, *Class, TEXT("Greeting"));
		if (!Greeting.IsValid())
		{
			return false;
		}
		TestEqual(TEXT("A message is read as the text its source spells"), Greeting->GetValue(), FString(TEXT("Hello")));
		TestTrue(TEXT("The text is declared as message"), Greeting->GetDeclaredType() == FVerseCodeModelType::Message());

		const TSharedPtr<FVerseCodeModelField> GreetingField = Class->GetMutableField(TEXT("Greeting")).Pin();
		const TSharedPtr<FVerseCodeModelStringValue> MutableGreeting = GreetingField.IsValid() ? CastNode<FVerseCodeModelStringValue>(GreetingField->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("The text can be changed"), MutableGreeting.Get()))
		{
			return false;
		}
		TestTrue(TEXT("The text is changed"), MutableGreeting->SetValue(TEXT("Goodbye")).bOk);
		TestTrue(TEXT("The class is modified"), Class->IsModified());

		if (!Scope.RegenerateSource(*this, TEXT("message_change_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	TestTrue(TEXT("The new text is written"), UpdatedSourceText.Contains(TEXT("\"Goodbye\"")));
	TestFalse(TEXT("The old text is gone"), UpdatedSourceText.Contains(TEXT("\"Hello\"")));
	TestTrue(TEXT("The message left alone is as it was"), StripWhitespace(UpdatedSourceText).Contains(TEXT("Kept<localizes><public>:message=\"Stay\"")));

	const FVerseCodeModelTestScope Reparsed = FVerseCodeModelTestScope::MakeWithNativePaths(UpdatedSourceText, { TEXT("/Verse.org/Verse") });
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("message_change_subject")))
	{
		if (const TSharedPtr<const FVerseCodeModelStringValue> Greeting = FindFieldMessage(*this, *Class, TEXT("Greeting")))
		{
			TestEqual(TEXT("The saved message has the new text"), Greeting->GetValue(), FString(TEXT("Goodbye")));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageValueAddFieldTest, "System.VerseCodeModel.Value.Message.RegenerateAddedField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageValueAddFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			message_add_subject<public> := class:
			    Existing<public>:int = 1
		)"), { TEXT("/Verse.org/Verse") });

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("message_add_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		const TSharedRef<FVerseCodeModelValue> Title = FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("Welcome")), FVerseCodeModelType::Message());
		if (!TestTrue(TEXT("A message field is added"), Class->AddField(TEXT("Title"), Title).IsValid()))
		{
			return false;
		}

		if (!Scope.RegenerateSource(*this, TEXT("message_add_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The declaration states its type and text"), Stripped.Contains(TEXT(":message=\"Welcome\"")));
	TestTrue(TEXT("The declaration is localized"), Stripped.Contains(TEXT("<localizes>")));

	const FVerseCodeModelTestScope Reparsed = FVerseCodeModelTestScope::MakeWithNativePaths(UpdatedSourceText, { TEXT("/Verse.org/Verse") });
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("message_add_subject")))
	{
		if (const TSharedPtr<const FVerseCodeModelStringValue> Title = FindFieldMessage(*this, *Class, TEXT("Title")))
		{
			TestEqual(TEXT("The saved message has its text"), Title->GetValue(), FString(TEXT("Welcome")));
		}
	}

	return true;
}

/** An attribute argument names a module's message as an initializer names a constant: read, renamed to another, given to a bare attribute, put where a literal was. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageArgumentNameTest, "System.VerseCodeModel.Value.Message.AttributeArgument", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageArgumentNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath EditablePath = MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath ModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_subject"));
	const UE::Core::FVersePath TipPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_tip"));
	const UE::Core::FVersePath OtherTipPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_other_tip"));
	const UE::Core::FVersePath TextBoxPath = MakeVersePath(TEXT("/Verse.org/Simulation/editable_text_box"));
	const UE::Core::FVersePath MaxLengthPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_max_length"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(MessageArgumentSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
		const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Slid = Class.IsValid() ? Class->GetMutableField(TEXT("Slid")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Other = Class.IsValid() ? Class->GetMutableField(TEXT("Other")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Boxed = Class.IsValid() ? Class->GetMutableField(TEXT("Boxed")).Pin() : nullptr;
		if (!TestNotNull(TEXT("ma_module"), Module.Get()) || !TestNotNull(TEXT("Slid"), Slid.Get()) || !TestNotNull(TEXT("Other"), Other.Get()) || !TestNotNull(TEXT("Boxed"), Boxed.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelField> Tip = Module->GetField(TEXT("ma_tip")).Pin();
		const TSharedPtr<const FVerseCodeModelStringValue> TipText = Tip.IsValid() ? CastNode<FVerseCodeModelStringValue>(Tip->GetValue().Pin()) : nullptr;
		TestTrue(TEXT("A module's message is a field of the module, declared as message"), Tip.IsValid() && Tip->GetType() == FVerseCodeModelType::Message());
		TestTrue(TEXT("Which holds its text"), TipText.IsValid() && TipText->GetValue() == TEXT("Tip text"));

		TArray<UE::Core::FVersePath> Messages;
		CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Message(), ClassPath, Messages);
		AddInfo(FString::Printf(TEXT("Message constants: %s"), *JoinMessageVersePaths(Messages)));
		TestTrue(TEXT("The module's messages are what a message argument may name"), Messages.Contains(TipPath) && Messages.Contains(OtherTipPath));

		const TSharedPtr<FVerseCodeModelExpressionValue> SlidToolTip = FindToolTipArgument(*this, *Slid, EditablePath);
		if (SlidToolTip.IsValid())
		{
			TestEqual(TEXT("The argument says which message it names"), SlidToolTip->GetNamedDefinitionVersePath(), TipPath);
			const FVerseCodeModelResult Named = SlidToolTip->NameDefinition(OtherTipPath);
			AddInfo(FString::Printf(TEXT("Naming another message: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
			TestTrue(TEXT("It names another message"), Named.bOk);

			TestTrue(TEXT("The argument is in the class of the member that carries the attribute"), SlidToolTip->GetOwningClass() == Class.Get());
			const TOptional<FVerseCodeModelNodePath> ToolTipPath = SlidToolTip->GetNodePath();
			if (TestTrue(TEXT("The argument has a path"), ToolTipPath.IsSet()))
			{
				TestEqual(TEXT("Through the member and its attribute"), ToolTipPath->ToString(), FString(TEXT("Slid.@editable.ToolTip")));
				TestTrue(TEXT("Which resolves back to the argument"), Class->FindDescendant(*ToolTipPath) == SlidToolTip.Get());

				const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(ToolTipPath->RootVersePath, ToolTipPath->ToString());
				TestTrue(TEXT("As its text does"), Parsed.IsSet() && Class->FindDescendant(*Parsed) == SlidToolTip.Get());
			}
		}

		const TVerseCodeModelNodeResult<FVerseCodeModelValue> Given = Other->AddAttributeArguments(EditablePath, CodeModel.MakeValueForClass(EditablePath).ToSharedRef());
		TestTrue(TEXT("A bare @editable is given arguments"), Given.IsValid());
		if (const TSharedPtr<FVerseCodeModelArchetypeValue> OtherArguments = FindAttributeArguments(*this, *Other, EditablePath))
		{
			TestFalse(TEXT("Which write no ToolTip yet"), OtherArguments->IsMemberWritten(TEXT("ToolTip")));
			TestFalse(TEXT("A constant of another type is refused"), OtherArguments->CanNameMemberDefinition(TEXT("ToolTip"), MaxLengthPath).bOk);

			const FVerseCodeModelResult Named = OtherArguments->NameMemberDefinition(TEXT("ToolTip"), TipPath);
			AddInfo(FString::Printf(TEXT("Naming a message in new arguments: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
			TestTrue(TEXT("Whose ToolTip names a message"), Named.bOk);
			TestTrue(TEXT("Which the arguments then write"), OtherArguments->IsMemberWritten(TEXT("ToolTip")));

			const TSharedPtr<FVerseCodeModelExpressionValue> OtherToolTip = FindToolTipArgument(*this, *Other, EditablePath);
			TestTrue(TEXT("And says which it names"), OtherToolTip.IsValid() && OtherToolTip->GetNamedDefinitionVersePath() == TipPath);
		}

		if (const TSharedPtr<FVerseCodeModelArchetypeValue> BoxedArguments = FindAttributeArguments(*this, *Boxed, TextBoxPath))
		{
			const FVerseCodeModelResult Named = BoxedArguments->NameMemberDefinition(TEXT("MaxLength"), MaxLengthPath);
			AddInfo(FString::Printf(TEXT("Naming a constant where the source writes a literal: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
			TestTrue(TEXT("A literal argument is replaced by the name of a constant"), Named.bOk);
		}

		if (!TestTrue(TEXT("The class regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, UpdatedSourceText)))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	TestTrue(TEXT("The changed argument is written"), Stripped.Contains(TEXT("@editable{ToolTip:=ma_other_tip}Slid")));
	TestTrue(TEXT("The new arguments are written, the ToolTip alone"), Stripped.Contains(TEXT("@editable{ToolTip:=ma_tip}Other")));
	TestTrue(TEXT("The literal is replaced by the constant's name"), Stripped.Contains(TEXT("@editable_text_box{MaxLength:=ma_max_length}Boxed")));
	TestTrue(TEXT("The messages are left as they were"), Stripped.Contains(TEXT("ma_tip<localizes>:message=\"Tiptext\"")));

	const FVerseCodeModelTestScope Reparsed(UpdatedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = Reparsed.GetMutableCodeModel().FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelField> Other = Class.IsValid() ? Class->GetMutableField(TEXT("Other")).Pin() : nullptr;
	if (TestNotNull(TEXT("Other, rebuilt"), Other.Get()))
	{
		const TSharedPtr<FVerseCodeModelExpressionValue> OtherToolTip = FindToolTipArgument(*this, *Other, EditablePath);
		TestTrue(TEXT("Rebuilt, the new argument names its message"), OtherToolTip.IsValid() && OtherToolTip->GetNamedDefinitionVersePath() == TipPath);
		TestFalse(TEXT("Nothing left to write"), Class->IsModified());
	}

	return true;
}

/**
 * A message added to the module is named by an argument before any build. The message goes to the module's own file and
 * the argument stays in the class's file: one save writes both, and the two files compile together.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageArgumentAddTest, "System.VerseCodeModel.Value.Message.AttributeArgumentNewMessage", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageArgumentAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath EditablePath = MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath ModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_subject"));
	const UE::Core::FVersePath NewTipPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ma_module/ma_new_tip"));

	const FVerseCodeModelTestScope Scope(MessageArgumentSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelField> Slid = Class.IsValid() ? Class->GetMutableField(TEXT("Slid")).Pin() : nullptr;
	if (!TestNotNull(TEXT("ma_module"), Module.Get()) || !TestNotNull(TEXT("Slid"), Slid.Get()))
	{
		return false;
	}

	const TVerseCodeModelNodeResult<FVerseCodeModelField> Added = Module->AddField(TEXT("ma_new_tip"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("New text"), FVerseCodeModelType::Message()));
	if (!TestTrue(TEXT("A message is added to the module"), Added.IsValid()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> Messages;
	CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Message(), ClassPath, Messages);
	AddInfo(FString::Printf(TEXT("Message constants: %s"), *JoinMessageVersePaths(Messages)));
	TestTrue(TEXT("The added message is what an argument may name"), Messages.Contains(NewTipPath));

	const TSharedPtr<FVerseCodeModelValue> FreshMessage = CodeModel.MakeValueForClass(FVerseCodeModelType::Message().GetVersePath());
	TestTrue(TEXT("A value made for the message class is a text, not an archetype"),
		FreshMessage.IsValid() && FreshMessage->IsA<FVerseCodeModelStringValue>() && FreshMessage->GetDeclaredType() == FVerseCodeModelType::Message());

	if (const TSharedPtr<FVerseCodeModelExpressionValue> SlidToolTip = FindToolTipArgument(*this, *Slid, EditablePath))
	{
		const FVerseCodeModelResult Named = SlidToolTip->NameDefinition(NewTipPath);
		AddInfo(FString::Printf(TEXT("Naming the added message: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
		TestTrue(TEXT("The argument names the added message"), Named.bOk);
	}

	TMap<FString, FString> ModuleTexts;
	if (!TestTrue(TEXT("The module's file regenerates"), CodeModel.Source().RegenerateModuleSourceTexts(ModulePath, ModuleTexts)) || !TestEqual(TEXT("One file"), ModuleTexts.Num(), 1))
	{
		return false;
	}

	const FString ModuleFilePath = ModuleTexts.CreateConstIterator().Key();
	const FString ModuleText = ModuleTexts.CreateConstIterator().Value();
	AddInfo(FString::Printf(TEXT("The module's own file '%s' as a save writes it:\n%s"), *ModuleFilePath, *ModuleText));
	TestTrue(TEXT("The module's own file, in the folder of its name"), ModuleFilePath.EndsWith(TEXT("/ma_module/ma_module.verse")));
	TestTrue(TEXT("The added message is declared, localized"), StripWhitespace(ModuleText).Contains(TEXT("ma_new_tip<localizes><public>:message=\"Newtext\"")));

	FString ClassText;
	if (!TestTrue(TEXT("The class regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, ClassText)))
	{
		return false;
	}
	AddInfo(FString::Printf(TEXT("The class's file as a save writes it:\n%s"), *ClassText));
	TestTrue(TEXT("The argument names the message in the class's file"), StripWhitespace(ClassText).Contains(TEXT("@editable{ToolTip:=ma_new_tip}Slid")));

	TArray<UE::Core::FVersePath> SavedWithClass;
	CodeModel.Query().GatherSavedWith(ClassPath, SavedWithClass);
	AddInfo(FString::Printf(TEXT("Saved with the class: %s"), *JoinMessageVersePaths(SavedWithClass)));
	TestTrue(TEXT("A save of the class writes the module that declares the message it names"), SavedWithClass.Contains(ModulePath));

	TestTrue(TEXT("The two files compile together"), Scope.RecompileWithFiles(ClassText, ModuleTexts));
	return true;
}

/**
 * A member left to a default that names a constant is given the same-named constant of the module that writes the
 * archetype: the two spell alike from where each is written, and the name is still an edit a save writes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageSameSpellingTest, "System.VerseCodeModel.Value.Message.NameSameSpellingAsDefault", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageSameSpellingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath ModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mc_use"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mc_use/mc_subject"));
	const UE::Core::FVersePath DefaultTipPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mc_defs/mc_tip"));
	const UE::Core::FVersePath LocalTipPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("mc_use/mc_tip"));

	FString UpdatedSourceText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			mc_defs<public> := module:
			    mc_tip<localizes><public>:message = "Default text"

			    mc_hint<public> := class:
			        Hint<public>:message = mc_tip

			mc_use<public> := module:
			    mc_tip<localizes><public>:message = "Local text"

			    mc_subject<public> := class:
			        Shown<public>:mc_defs.mc_hint = mc_defs.mc_hint{}
		)"), { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
		const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelField> Shown = Class.IsValid() ? Class->GetMutableField(TEXT("Shown")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Shown.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Shown->GetMutableValue().Pin()) : nullptr;
		if (!TestNotNull(TEXT("mc_use"), Module.Get()) || !TestNotNull(TEXT("Shown"), Shown.Get()) || !TestNotNull(TEXT("Shown holds an archetype"), Archetype.Get()))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelValue> Default = Archetype->GetElementValueByName(TEXT("Hint")).Pin();
		const FVerseCodeModelExpressionValue* DefaultExpression = CastNode<FVerseCodeModelExpressionValue>(Default.Get());
		AddInfo(FString::Printf(TEXT("Hint left out: held as %s '%s', naming '%s'"),
			Default.IsValid() ? LexToString(Default->GetNodeKind()) : TEXT("missing"),
			Default.IsValid() ? *Default->ToDisplayString() : TEXT(""),
			DefaultExpression != nullptr ? *DefaultExpression->GetNamedDefinitionVersePath().ToString() : TEXT("not an expression")));

		// The case under test needs the default held as a name; held as anything else, the name replaces it and cannot be taken for it.
		TestTrue(TEXT("The default is held as the name of the class's module's constant"), DefaultExpression != nullptr && DefaultExpression->GetNamedDefinitionVersePath() == DefaultTipPath);
		TestFalse(TEXT("Hint is not written while left to its default"), Archetype->IsMemberWritten(TEXT("Hint")));

		const FVerseCodeModelResult Named = Archetype->NameMemberDefinition(TEXT("Hint"), LocalTipPath);
		AddInfo(FString::Printf(TEXT("Naming the writing module's message: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
		if (!TestTrue(TEXT("Hint names the writing module's message"), Named.bOk))
		{
			return false;
		}

		const TSharedPtr<const FVerseCodeModelValue> Held = Archetype->GetElementValueByName(TEXT("Hint")).Pin();
		const FVerseCodeModelExpressionValue* HeldExpression = CastNode<FVerseCodeModelExpressionValue>(Held.Get());
		AddInfo(FString::Printf(TEXT("Hint named: '%s', naming '%s', modified %d"),
			Held.IsValid() ? *Held->ToDisplayString() : TEXT(""),
			HeldExpression != nullptr ? *HeldExpression->GetNamedDefinitionVersePath().ToString() : TEXT("not an expression"),
			Held.IsValid() && Held->IsModified() ? 1 : 0));
		TestTrue(TEXT("Which it says it names"), HeldExpression != nullptr && HeldExpression->GetNamedDefinitionVersePath() == LocalTipPath);
		TestTrue(TEXT("The name is an edit, spelled like the default or not"), Held.IsValid() && Held->IsModified());
		TestTrue(TEXT("Which the archetype writes"), Archetype->IsMemberWritten(TEXT("Hint")));
		TestTrue(TEXT("And the class has to save"), Class->IsModified());

		if (!TestTrue(TEXT("The class regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, UpdatedSourceText)))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	TestTrue(TEXT("The argument is written"), StripWhitespace(UpdatedSourceText).Contains(TEXT("mc_defs.mc_hint{Hint:=mc_tip}")));

	const FVerseCodeModelTestScope Reparsed = FVerseCodeModelTestScope::MakeWithNativePaths(UpdatedSourceText, { TEXT("/Verse.org/Verse") });
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelVerseModule> Module = Reparsed.GetMutableCodeModel().FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelField> Shown = Class.IsValid() ? Class->GetMutableField(TEXT("Shown")).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Shown.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Shown->GetMutableValue().Pin()) : nullptr;
	if (TestNotNull(TEXT("Shown, rebuilt"), Archetype.Get()))
	{
		const TSharedPtr<const FVerseCodeModelValue> Held = Archetype->GetElementValueByName(TEXT("Hint")).Pin();
		const FVerseCodeModelExpressionValue* HeldExpression = CastNode<FVerseCodeModelExpressionValue>(Held.Get());
		TestTrue(TEXT("Rebuilt, Hint names the writing module's message"), HeldExpression != nullptr && HeldExpression->GetNamedDefinitionVersePath() == LocalTipPath);
		TestFalse(TEXT("Nothing left to write"), Class->IsModified());
	}

	return true;
}

/**
 * Where the message an attribute argument names may be declared: in the module, which is why the model declares a
 * tooltip there, and not in the struct or the class that carries the attribute. Each case logs what the compiler said.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageArgumentScopeTest, "System.VerseCodeModel.Value.Message.AttributeArgumentDeclaringScope", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageArgumentScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// Choice: one scope at a time, as the other tests of this file hold them.
	const auto Compiles = [](const TCHAR* SnippetText)
	{
		const FVerseCodeModelTestScope Scope(SnippetText);
		return Scope.IsValid();
	};

	const bool bModuleLevel = Compiles(TEXT(R"(
		using { /Verse.org/Simulation }

		mas_module_tip<localizes>:message = "Tip text"

		mas_module_struct<public> := struct<concrete>:
		    @editable{ToolTip := mas_module_tip}
		    Speed<public>:float = 1.0
	)"));
	AddInfo(FString::Printf(TEXT("A struct's attribute naming a message of the module: %s"), bModuleLevel ? TEXT("compiles") : TEXT("does not compile")));

	const bool bInStruct = Compiles(TEXT(R"(
		using { /Verse.org/Simulation }

		mas_in_struct<public> := struct<concrete>:
		    SpeedTip<localizes>:message = "Tip text"

		    @editable{ToolTip := SpeedTip}
		    Speed<public>:float = 1.0
	)"));
	AddInfo(FString::Printf(TEXT("A struct's attribute naming a message of the struct: %s"), bInStruct ? TEXT("compiles") : TEXT("does not compile")));

	const bool bInClass = Compiles(TEXT(R"(
		using { /Verse.org/Simulation }

		mas_in_class<public> := class:
		    SpeedTip<localizes>:message = "Tip text"

		    @editable{ToolTip := SpeedTip}
		    Speed<public>:float = 1.0
	)"));
	AddInfo(FString::Printf(TEXT("A class's attribute naming a message of the class: %s"), bInClass ? TEXT("compiles") : TEXT("does not compile")));

	// The control: without it, a struct that takes no @editable at all would read as a message declared in the wrong place.
	TestTrue(TEXT("A struct's attribute names a message of the module"), bModuleLevel);
	TestFalse(TEXT("A struct's attribute cannot name a message of the struct"), bInStruct);
	TestFalse(TEXT("A class's attribute cannot name a message of the class"), bInClass);
	return true;
}

/**
 * A message added to a folder module is declared in the module's own file, not the class's: a save of the class that
 * names it writes that file too.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageArgumentOtherFileSaveTest, "System.VerseCodeModel.Value.Message.SaveClassNamingNewMessageOfOtherFile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageArgumentOtherFileSaveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_named_subject"), TEXT(R"(using { /Verse.org/Simulation }

vcm_named_tip<localizes>:message = "Tip text"

vcm_named_subject<public> := class:
    @editable{ToolTip := vcm_named_tip}
    Slid<public>:int = 1
)"));
	if (!File.ReportCompiled(*this))
	{
		return false;
	}

	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!TestNotNull(TEXT("The editor has a code model"), Subsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
	const UE::Core::FVersePath EditablePath = MakeVersePath(TEXT("/Verse.org/Simulation/editable"));
	const UE::Core::FVersePath NewTipPath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_named_new_tip"));
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(File.GetModulePath()).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(File.GetClassPath()).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelField> Slid = Class.IsValid() ? Class->GetMutableField(TEXT("Slid")).Pin() : nullptr;
	if (!TestNotNull(TEXT("The file's module"), Module.Get()) || !TestNotNull(TEXT("Slid"), Slid.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Added = Module->AddField(TEXT("vcm_named_new_tip"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("New text"), FVerseCodeModelType::Message())).Node.Pin();
	if (!TestNotNull(TEXT("A message is added to the module"), Added.Get()))
	{
		CodeModel.DiscardEdits();
		return false;
	}

	const FString MessageFilePath = CodeModel.Source().GetSourceFilePath(Added->GetVersePath());
	AddInfo(FString::Printf(TEXT("The class is in '%s', the added message goes to '%s'"), *File.GetFilePath(), *MessageFilePath));
	const bool bOtherFile = !MessageFilePath.IsEmpty() && !FPaths::IsSamePath(MessageFilePath, File.GetFilePath());
	TestTrue(TEXT("The added message is declared in another file than the class"), bOtherFile);
	const FString ExpectedMessageFilePath = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), GetVersePathLeaf(File.GetModulePath()) + TEXT(".verse"));
	TestTrue(*FString::Printf(TEXT("Which is module_name.verse in the folder of the module: expected '%s'"), *ExpectedMessageFilePath), FPaths::IsSamePath(MessageFilePath, ExpectedMessageFilePath));

	// Choice: a file already there is put back as it was, never deleted: the folder is the tests' own, but nothing here says no other test left the module a file.
	FString TextBefore;
	const bool bFileBefore = bOtherFile && FFileHelper::LoadFileToString(TextBefore, *MessageFilePath);

	bool bNamed = false;
	if (const TSharedPtr<FVerseCodeModelExpressionValue> ToolTip = FindToolTipArgument(*this, *Slid, EditablePath))
	{
		const FVerseCodeModelResult Named = ToolTip->NameDefinition(NewTipPath);
		AddInfo(FString::Printf(TEXT("Naming the added message: %s"), Named.bOk ? TEXT("ok") : *Named.Reason.ToString()));
		bNamed = Named.bOk;
	}

	if (TestTrue(TEXT("The argument names the added message"), bNamed) && bOtherFile)
	{
		TArray<UE::Core::FVersePath> SavedWith;
		CodeModel.Query().GatherSavedWith(File.GetClassPath(), SavedWith);
		AddInfo(FString::Printf(TEXT("Saved with the class: %s"), *JoinMessageVersePaths(SavedWith)));
		TestTrue(TEXT("The module is listed as saved with the class"), SavedWith.Contains(File.GetModulePath()));

		const bool bSaved = CodeModel.Save(File.GetClassPath());
		TestTrue(TEXT("The class saves"), bSaved);

		FString ClassText;
		if (TestTrue(TEXT("The class's file reads"), FFileHelper::LoadFileToString(ClassText, *File.GetFilePath())))
		{
			AddInfo(FString::Printf(TEXT("After the save the class's file holds:\n%s"), *ClassText));
			TestTrue(TEXT("The class names the added message on disk"), StripWhitespace(ClassText).Contains(TEXT("@editable{ToolTip:=vcm_named_new_tip}Slid")));
		}

		FString MessageText;
		if (TestTrue(TEXT("The added message's file is on disk"), FFileHelper::LoadFileToString(MessageText, *MessageFilePath)))
		{
			AddInfo(FString::Printf(TEXT("After the save the message's file holds:\n%s"), *MessageText));
			TestTrue(TEXT("Which declares the message"), StripWhitespace(MessageText).Contains(TEXT("vcm_named_new_tip<localizes>")));
		}

		// The message's file is put back before the host file's own clean-up rebuilds the program.
		if (bFileBefore)
		{
			FFileHelper::SaveStringToFile(TextBefore, *MessageFilePath);
		}
		else
		{
			IFileManager::Get().Delete(*MessageFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
		}
	}

	CodeModel.DiscardEdits();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
