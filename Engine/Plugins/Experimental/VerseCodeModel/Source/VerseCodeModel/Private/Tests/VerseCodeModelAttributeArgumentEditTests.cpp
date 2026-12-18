// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelAttribute.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

static FString DescribeResult(const FVerseCodeModelResult& Result)
{
	return Result.bOk ? FString(TEXT("ok")) : FString::Printf(TEXT("refused: %s"), *Result.Reason.ToString());
}

static FString JoinCandidatePaths(const TArray<UE::Core::FVersePath>& VersePaths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Texts.Add(VersePath.ToString());
	}
	return FString::Join(Texts, TEXT(", "));
}

} // namespace UE::VerseCodeModel::Tests

/**
 * CanNameMemberDefinition and NameMemberDefinition agree on a constant of a module the writing module does not import,
 * and a name that is taken gives source that compiles.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNameMemberOutOfScopeTest, "System.VerseCodeModel.Value.NameMember.ConstantOfModuleNotImported", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNameMemberOutOfScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath ModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("nm_near"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("nm_near/nm_subject"));
	const UE::Core::FVersePath FarLimitPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("nm_far/nm_far_limit"));

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		nm_far<public> := module:
		    nm_far_limit<public>:int = 7

		nm_near<public> := module:
		    nm_near_limit<public>:int = 3

		    nm_part<public> := class:
		        Limit<public>:int = 0

		    nm_subject<public> := class:
		        Part<public>:nm_part = nm_part{}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Module.IsValid() ? Module->GetClass(ClassPath).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelField> Part = Class.IsValid() ? Class->GetMutableField(TEXT("Part")).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Part.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Part->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("nm_near"), Module.Get()) || !TestNotNull(TEXT("Part holds an archetype"), Archetype.Get()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> Candidates;
	CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Int(), ClassPath, Candidates);
	AddInfo(FString::Printf(TEXT("Int constants the class may name: %s"), *JoinCandidatePaths(Candidates)));

	const FVerseCodeModelResult Can = Archetype->CanNameMemberDefinition(TEXT("Limit"), FarLimitPath);
	const FVerseCodeModelResult Named = Archetype->NameMemberDefinition(TEXT("Limit"), FarLimitPath);
	AddInfo(FString::Printf(TEXT("The constant of the module not imported: listed %d, CanNameMemberDefinition %s, NameMemberDefinition %s"),
		Candidates.Contains(FarLimitPath) ? 1 : 0, *DescribeResult(Can), *DescribeResult(Named)));
	TestEqual(TEXT("NameMemberDefinition does what CanNameMemberDefinition said"), Named.bOk, Can.bOk);
	if (!Named.bOk)
	{
		return true;
	}

	// The snippet is one file, which holds both modules: the class's regenerated file is what a build reads.
	FString Text;
	if (!TestTrue(TEXT("The class regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, Text)))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("As a save writes it:\n%s"), *Text));
	TestTrue(TEXT("The name written compiles"), Scope.RecompileWithTexts(Text));
	return true;
}

/** An edit to an argument of an attribute on a function the source declares is either refused or written by a save. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionAttributeArgumentEditTest, "System.VerseCodeModel.FunctionAttribute.ArgumentEditIsSavedOrRefused", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionAttributeArgumentEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const UE::Core::FVersePath NotedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("fa_noted"), EVerseCodeModelTestRoot::Epic);

	FString UpdatedSourceText;
	FVerseCodeModelResult Edited = FVerseCodeModelResult::Ok();
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			@attribscope_function
			fa_noted<public> := class<computes>(attribute):
			    Level<public>:int = 0

			fa_subject<public> := class:
			    @fa_noted{Level := 1}
			    Run<public>():void = {}
		)"), EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("fa_subject"));
		const TSharedPtr<FVerseCodeModelFunction> Run = Class.IsValid() ? Class->GetMutableFunction(TEXT("Run")).Pin() : nullptr;
		if (!TestNotNull(TEXT("Run"), Run.Get()))
		{
			return false;
		}

		AddInfo(FString::Printf(TEXT("Run carries %d attribute(s)"), Run->GetAttributes().Num()));
		const FVerseCodeModelAttribute* const Held = Run->GetAttributes().FindByPredicate(
			[&NotedPath](const FVerseCodeModelAttribute& Attribute)
			{
				return Attribute.ClassVersePath == NotedPath;
			});
		if (!TestTrue(TEXT("The function's attribute is read with its arguments"), Held != nullptr && Held->Value.IsValid()))
		{
			return false;
		}

		// The model writes no attribute of an existing function back, so the way to edit their arguments hands out none.
		const TSharedPtr<FVerseCodeModelArchetypeValue> Arguments = CastNode<FVerseCodeModelArchetypeValue>(Run->GetMutableAttributeValue(NotedPath).Pin());
		const TSharedPtr<FVerseCodeModelIntValue> Level = Arguments.IsValid() ? CastNode<FVerseCodeModelIntValue>(Arguments->GetMutableElementValueByName(TEXT("Level")).Pin()) : nullptr;
		Edited = Level.IsValid() ? Level->SetValue(int64(5)) : FVerseCodeModelResult::Refused(FText::FromString(TEXT("The function hands out no arguments to edit")));
		AddInfo(FString::Printf(TEXT("Arguments to edit: %s. Setting Level to 5: %s; function modified %d, class modified %d"),
			Arguments.IsValid() ? TEXT("handed out") : TEXT("none"), *DescribeResult(Edited), Run->IsModified() ? 1 : 0, Class->IsModified() ? 1 : 0));
		if (Edited.bOk)
		{
			TestTrue(TEXT("An edit that is taken leaves the class to save"), Class->IsModified());
		}
		else
		{
			TestFalse(TEXT("An edit that is refused leaves the class as it was"), Class->IsModified());
		}

		if (!Scope.RegenerateSource(*this, TEXT("fa_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	if (Edited.bOk)
	{
		TestTrue(TEXT("An edit that is taken is written"), Stripped.Contains(TEXT("@fa_noted{Level:=5}Run")));
	}
	else
	{
		TestTrue(TEXT("An edit that is refused leaves the source as it was"), Stripped.Contains(TEXT("@fa_noted{Level:=1}Run")));
	}

	return true;
}

/** A field the source declares with another type, given the type `message`: refused, or written as a declaration that compiles. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelMessageRetypeTest, "System.VerseCodeModel.Value.Message.RetypeExistingField", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelMessageRetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString UpdatedSourceText;
	bool bRetyped = false;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			mr_subject<public> := class:
			    Title<public>:string = "Welcome"
		)"), { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("mr_subject"));
		const TSharedPtr<FVerseCodeModelField> Title = Class.IsValid() ? Class->GetMutableField(TEXT("Title")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelValue> Message = Scope.GetCodeModel().MakeValueForClass(FVerseCodeModelType::Message().GetVersePath());
		if (!TestNotNull(TEXT("Title"), Title.Get()) || !TestNotNull(TEXT("A value for message"), Message.Get()))
		{
			return false;
		}

		bRetyped = Title->ChangeType(Message.ToSharedRef());
		AddInfo(FString::Printf(TEXT("ChangeType to message: %s; the field's type is now %s"), bRetyped ? TEXT("taken") : TEXT("refused"), *Title->GetType().ToDisplayText()));

		if (!Scope.RegenerateSource(*this, TEXT("mr_subject"), UpdatedSourceText))
		{
			return false;
		}
	}
	AddInfo(UpdatedSourceText);

	const FString Stripped = StripWhitespace(UpdatedSourceText);
	if (!bRetyped)
	{
		TestTrue(TEXT("Refused, the declaration is as it was"), Stripped.Contains(TEXT("Title<public>:string=\"Welcome\"")));
		return true;
	}

	TestTrue(TEXT("The declaration states message"), Stripped.Contains(TEXT(":message=")));
	TestTrue(TEXT("And is localized, which a message has to be"), Stripped.Contains(TEXT("<localizes>")));

	const FVerseCodeModelTestScope Reparsed = FVerseCodeModelTestScope::MakeWithNativePaths(UpdatedSourceText, { TEXT("/Verse.org/Verse") });
	Reparsed.ReportCompiled(*this);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
