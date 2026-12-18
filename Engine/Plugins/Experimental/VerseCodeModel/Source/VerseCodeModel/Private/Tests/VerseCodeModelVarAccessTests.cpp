// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelAccess.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFieldVarAccessTest, "System.VerseCodeModel.Field.VarAccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFieldVarAccessTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const auto IsVarAccess = [](const FVerseCodeModelClass& Class, const TCHAR* Name, EVerseCodeModelAccess Level)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(Name).Pin();
		return Field.IsValid() && Field->GetVarAccess().IsExplicit() && Field->GetVarAccess().GetLevel() == Level;
	};
	const auto StatesNoVarAccess = [](const FVerseCodeModelClass& Class, const TCHAR* Name)
	{
		const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(Name).Pin();
		return Field.IsValid() && !Field->GetVarAccess().IsExplicit();
	};

	// Levels read from the source, then stated, changed and added, saved, and read back from the saved source.
	FString StatedSourceText;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			va_subject<public> := class:
			    var<private> Guarded<public>:int = 1
			    var Open<public>:int = 2
			    Fixed<public>:int = 3
		)"));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("va_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("The level a var states is read"), IsVarAccess(*Class, TEXT("Guarded"), EVerseCodeModelAccess::Private));
		TestTrue(TEXT("A var that states none reads as stating none"), StatesNoVarAccess(*Class, TEXT("Open")));
		TestTrue(TEXT("So does a field that is not a var"), StatesNoVarAccess(*Class, TEXT("Fixed")));
		TestFalse(TEXT("Reading the levels modifies nothing"), Class->IsModified());

		const TSharedPtr<FVerseCodeModelField> Guarded = Class->GetMutableField(TEXT("Guarded")).Pin();
		const TSharedPtr<FVerseCodeModelField> Open = Class->GetMutableField(TEXT("Open")).Pin();
		const TSharedPtr<FVerseCodeModelField> Fixed = Class->GetMutableField(TEXT("Fixed")).Pin();
		if (!TestTrue(TEXT("The fields are found"), Guarded.IsValid() && Open.IsValid() && Fixed.IsValid()))
		{
			return false;
		}

		TestFalse(TEXT("A field that is not a var is refused a level"), Fixed->SetVarAccess(EVerseCodeModelAccess::Private));
		TestFalse(TEXT("Which modifies nothing"), Class->IsModified());

		TestTrue(TEXT("A stated level is changed"), Guarded->SetVarAccess(EVerseCodeModelAccess::Protected));
		TestTrue(TEXT("Changing it modifies the class"), Class->IsModified());
		TestTrue(TEXT("A var that states none is given one"), Open->SetVarAccess(EVerseCodeModelAccess::Private));
		TestTrue(TEXT("A field made a var"), Fixed->SetStorage(EVerseCodeModelFieldStorage::Var));
		TestTrue(TEXT("Is given one with its var"), Fixed->SetVarAccess(EVerseCodeModelAccess::Internal));

		const TSharedPtr<FVerseCodeModelField> Added = Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(4))).Pin();
		if (TestTrue(TEXT("A field is added"), Added.IsValid()))
		{
			TestTrue(TEXT("As a var"), Added->SetStorage(EVerseCodeModelFieldStorage::Var));
			TestTrue(TEXT("With a level"), Added->SetVarAccess(EVerseCodeModelAccess::Private));
		}

		if (!Scope.RegenerateSource(*this, TEXT("va_subject"), StatedSourceText))
		{
			return false;
		}
	}
	AddInfo(StatedSourceText);

	const FString StatedStripped = StripWhitespace(StatedSourceText);
	TestTrue(TEXT("The changed level is written in place of the one the source stated"), StatedStripped.Contains(TEXT("var<protected>Guarded<public>:int=1")));
	TestTrue(TEXT("The level given to a var that stated none is written"), StatedStripped.Contains(TEXT("var<private>Open<public>:int=2")));
	TestTrue(TEXT("The level of a field made a var is written with its var"), StatedStripped.Contains(TEXT("var<internal>Fixed<public>:int=3")));
	TestTrue(TEXT("The level of an added var is written"), StatedStripped.Contains(TEXT("var<private>Added")));

	FString ClearedSourceText;
	{
		const FVerseCodeModelTestScope Scope(StatedSourceText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("va_subject"));
		if (!Class.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("The saved level of Guarded is read"), IsVarAccess(*Class, TEXT("Guarded"), EVerseCodeModelAccess::Protected));
		TestTrue(TEXT("The saved level of Open is read"), IsVarAccess(*Class, TEXT("Open"), EVerseCodeModelAccess::Private));
		TestTrue(TEXT("The saved level of Fixed is read"), IsVarAccess(*Class, TEXT("Fixed"), EVerseCodeModelAccess::Internal));
		TestTrue(TEXT("The saved level of Added is read"), IsVarAccess(*Class, TEXT("Added"), EVerseCodeModelAccess::Private));

		const TSharedPtr<FVerseCodeModelField> Guarded = Class->GetMutableField(TEXT("Guarded")).Pin();
		const TSharedPtr<FVerseCodeModelField> Open = Class->GetMutableField(TEXT("Open")).Pin();
		if (!TestTrue(TEXT("The fields are found again"), Guarded.IsValid() && Open.IsValid()))
		{
			return false;
		}

		TestTrue(TEXT("A level is taken off"), Guarded->ClearVarAccess());
		TestTrue(TEXT("A var made a value"), Open->SetStorage(EVerseCodeModelFieldStorage::Value));
		TestFalse(TEXT("States no level"), Open->GetVarAccess().IsExplicit());

		if (!Scope.RegenerateSource(*this, TEXT("va_subject"), ClearedSourceText))
		{
			return false;
		}
	}
	AddInfo(ClearedSourceText);

	const FString ClearedStripped = StripWhitespace(ClearedSourceText);
	TestTrue(TEXT("The level taken off is gone, its var kept"), ClearedStripped.Contains(TEXT("varGuarded<public>:int=1")));
	TestTrue(TEXT("The var made a value is written without var or level"), ClearedStripped.Contains(TEXT("Open<public>:int=2")) && !ClearedStripped.Contains(TEXT("varOpen")) && !ClearedStripped.Contains(TEXT("var<private>Open")));
	TestTrue(TEXT("The levels left alone stay"), ClearedStripped.Contains(TEXT("var<internal>Fixed<public>:int=3")));

	const FVerseCodeModelTestScope Reparsed(ClearedSourceText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.FindSubjectClass(*this, TEXT("va_subject")))
	{
		TestTrue(TEXT("Reparsed, Guarded states no level"), StatesNoVarAccess(*Class, TEXT("Guarded")));
		TestTrue(TEXT("Reparsed, Fixed keeps its level"), IsVarAccess(*Class, TEXT("Fixed"), EVerseCodeModelAccess::Internal));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
