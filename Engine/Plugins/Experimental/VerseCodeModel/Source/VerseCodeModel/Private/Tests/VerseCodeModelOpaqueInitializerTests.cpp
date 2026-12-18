// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Tests/VerseCodeModelEditorTestFile.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

// Initializers the catalog has no value for: a named constant, a call, arithmetic, alone and inside an array, a map, an
// option and an archetype. Each test edits around them, or spells them again, and checks that the source still spells
// them afterwards. They are held as FVerseCodeModelExpressionValue.

namespace UE::VerseCodeModel::OpaqueInitializerTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const SubjectSnippet = TEXT(R"(
	init_gap_limit<public>:float = 3.5

	init_gap_thing<public> := class:
	    Weight<public>:int = 1

	init_gap_holder<public> := class:
	    Limit<public>:float = init_gap_limit
	    Count<public>:int = 2

	init_gap_subject<public> := class:
	    Limit<public>:float = init_gap_limit
	    Count<public>:int = Abs(-4)
	    Scaled<public>:float = 0.01 * (init_gap_limit / 180.0)
	    Limits<public>:[]float = array{1.0, init_gap_limit, 2.0}
	    Counts<public>:[string]int = map{"a" => Abs(-4), "b" => 2}
	    MaybeLimit<public>:?float = option{init_gap_limit}
	    Holder<public>:init_gap_holder = init_gap_holder{Count := Abs(-4)}
	    Unset<public>:init_gap_holder = init_gap_holder{}
	    Weighed<public>:int = Abs(init_gap_thing{}.Weight)
	    Other<public>:int = 1

	init_gap_child<public> := class(init_gap_subject):
	    Extra<public>:int = 0

	init_gap_target<public> := class:
	    Existing<public>:int = 0
)");

/** Each initializer of the subject the catalog has no value for, as the source spells it with whitespace stripped. */
static const TCHAR* const SpelledInitializers[] = {
	TEXT("Limit<public>:float=init_gap_limit"),
	TEXT("Count<public>:int=Abs(-4)"),
	TEXT("Scaled<public>:float=0.01*(init_gap_limit/180.0)"),
	TEXT("array{1.0,init_gap_limit,2.0}"),
	TEXT("map{\"a\"=>Abs(-4),\"b\"=>2}"),
	TEXT("option{init_gap_limit}"),
	TEXT("init_gap_holder{Count:=Abs(-4)}"),
	TEXT("Abs(init_gap_thing{}.Weight)"),
};

/** That the model kept the user's initializer. */
static void CheckKept(FAutomationTestBase& Test, bool bKept, const FString& What)
{
	Test.TestTrue(*What, bKept);
}

static bool Spells(const FString& Source, const FString& Text)
{
	return StripWhitespace(Source).Contains(StripWhitespace(Text), ESearchCase::CaseSensitive);
}

/** Every initializer of SpelledInitializers that Source still spells; a defect for each it lost. Context says after what. */
static void CheckSpellsAll(FAutomationTestBase& Test, const FString& Source, const FString& Context, TConstArrayView<const TCHAR*> Exceptions = {})
{
	for (const TCHAR* Initializer : SpelledInitializers)
	{
		if (Exceptions.Contains(Initializer))
		{
			continue;
		}

		CheckKept(Test, Spells(Source, Initializer), FString::Printf(TEXT("%s, the source still spells '%s'"), *Context, Initializer));
	}
}

static TSharedPtr<FVerseCodeModelField> FindMutableField(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* Name)
{
	const TSharedPtr<FVerseCodeModelField> Field = Class.GetMutableField(Name).Pin();
	Test.TestNotNull(*FString::Printf(TEXT("'%s' is a field"), Name), Field.Get());
	return Field;
}

template <typename TValueClass>
static TSharedPtr<TValueClass> FindMutableValue(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* Name)
{
	const TSharedPtr<FVerseCodeModelField> Field = FindMutableField(Test, Class, Name);
	const TSharedPtr<TValueClass> Value = Field.IsValid() ? CastNode<TValueClass>(Field->GetMutableValue().Pin()) : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds a %s"), Name, Value.IsValid() ? LexToString(Value->GetNodeKind()) : TEXT("value of the kind expected")), Value.Get());
	return Value;
}

/**
 * Regenerates the subject's file, checks what it spells, then compiles it as a save would have written it. False, with
 * the failure reported, when it did not regenerate or did not compile.
 */
static bool RegenerateAndRecompile(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, const FString& Context, FString& OutSource)
{
	if (!Scope.RegenerateSource(Test, TEXT("init_gap_subject"), OutSource))
	{
		return false;
	}

	Test.AddInfo(FString::Printf(TEXT("%s, the file regenerates as:\n%s"), *Context, *OutSource));
	return Test.TestTrue(*FString::Printf(TEXT("%s, the regenerated source compiles"), *Context), Scope.RecompileWithTexts(OutSource));
}

static void LogValue(FAutomationTestBase& Test, const FString& Where, const FVerseCodeModelValue& Value)
{
	FString AstNodeName;
	if (const FVerseCodeModelUnsupportedValue* Unsupported = CastNode<FVerseCodeModelUnsupportedValue>(&Value))
	{
		AstNodeName = FString::Printf(TEXT(", AST node '%s'"), *Unsupported->GetAstNodeName());
	}

	const TOptional<FString> Text = Value.ToVerseText();
	Test.AddInfo(FString::Printf(TEXT("%s reads as %s%s, shown as '%s', spelled as '%s'"),
		*Where, LexToString(Value.GetNodeKind()), *AstNodeName, *Value.ToDisplayString(), Text.IsSet() ? **Text : TEXT("<nothing>")));
}

} // namespace UE::VerseCodeModel::OpaqueInitializerTests

/** What each initializer reads as, and whether what a client is shown names what the source spells (finding 1). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerReadTest, "System.VerseCodeModel.OpaqueInitializer.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	struct FShown
	{
		const TCHAR* Field;
		const TCHAR* Text;
	};
	const FShown Expected[] = {
		{ TEXT("Limit"), TEXT("init_gap_limit") },
		{ TEXT("Count"), TEXT("Abs(-4)") },
		{ TEXT("Scaled"), TEXT("init_gap_limit") },
		{ TEXT("Limits"), TEXT("init_gap_limit") },
		{ TEXT("Counts"), TEXT("Abs(-4)") },
		{ TEXT("MaybeLimit"), TEXT("init_gap_limit") },
		{ TEXT("Holder"), TEXT("Abs(-4)") },
		{ TEXT("Weighed"), TEXT("init_gap_thing") },
	};

	for (const FShown& Shown : Expected)
	{
		const TSharedPtr<FVerseCodeModelField> Field = FindMutableField(*this, *Subject, Shown.Field);
		const TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr;
		if (!TestNotNull(TEXT("The field holds a value"), Value.Get()))
		{
			continue;
		}

		LogValue(*this, Shown.Field, *Value);
		if (const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(Value.Get()))
		{
			for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
			{
				if (const TSharedPtr<const FVerseCodeModelValue> Element = Composite->GetElementValue(Index).Pin())
				{
					LogValue(*this, FString::Printf(TEXT("%s.%s"), Shown.Field, *Composite->GetElementName(Index).ToString()), *Element);
				}
			}
		}

		CheckKept(*this, Value->ToDisplayString().Contains(Shown.Text, ESearchCase::CaseSensitive),
			FString::Printf(TEXT("'%s' is shown with the text its source spells, '%s'; it shows '%s'"), Shown.Field, Shown.Text, *Value->ToDisplayString()));
		const FString Exported = Value->ExportVerseText().Get(FString());
		CheckKept(*this, !Exported.IsEmpty(), FString::Printf(TEXT("'%s' can be spelled again: ExportValueText gives '%s'"), Shown.Field, *Exported));
	}

	return true;
}

/** `1 + 2` and `-(7)`: what the extractor is handed for them, folded or not (finding 5). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerFoldingTest, "System.VerseCodeModel.OpaqueInitializer.Folding", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerFoldingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		init_gap_folding<public> := class:
		    Computed<public>:int = 1 + 2
		    Negative<public>:int = -(7)
		    Plain<public>:int = -7
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("init_gap_folding"));
	if (!Class.IsValid())
	{
		return false;
	}

	for (const TCHAR* Name : { TEXT("Computed"), TEXT("Negative"), TEXT("Plain") })
	{
		const TSharedPtr<FVerseCodeModelField> Field = FindMutableField(*this, *Class, Name);
		if (const TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr)
		{
			LogValue(*this, Name, *Value);
		}
	}

	// What the compiler hands over: `-(7)` folded into the literal -7, as `-7` is; `1 + 2` not folded.
	const TSharedPtr<const FVerseCodeModelIntValue> Negative = CastNode<FVerseCodeModelIntValue>(Class->GetField(TEXT("Negative")).Pin()->GetValue().Pin());
	TestTrue(TEXT("-(7) reaches the extractor folded, as the int -7"), Negative.IsValid() && Negative->GetValue() == -7);
	TestFalse(TEXT("1 + 2 reaches the extractor unfolded: it is not read as the int 3"), Class->GetField(TEXT("Computed")).Pin()->GetValue().Pin()->IsA<FVerseCodeModelIntValue>());

	return true;
}

/** A regeneration with no edit, then with an edit of another member, then a build of what it wrote. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerRegenerateTest, "System.VerseCodeModel.OpaqueInitializer.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("init_gap_subject"));
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("init_gap_subject"), Source))
	{
		CheckSpellsAll(*this, Source, TEXT("With no edit"));
	}

	const TSharedPtr<FVerseCodeModelIntValue> Other = FindMutableValue<FVerseCodeModelIntValue>(*this, *Subject, TEXT("Other"));
	if (!Other.IsValid() || !TestTrue(TEXT("Other is set"), Other->SetValue(2).bOk))
	{
		return false;
	}

	if (RegenerateAndRecompile(*this, Scope, TEXT("After an edit of another member"), Source))
	{
		CheckSpellsAll(*this, Source, TEXT("After an edit of another member"));
		TestTrue(TEXT("The edit is written"), Spells(Source, TEXT("Other<public>:int=2")));
		TestTrue(TEXT("The handle survives the build"), CodeModel.FindClass(SubjectPath).Pin() == Subject);
		TestFalse(TEXT("Nothing is left to write"), Subject->IsModified());
	}

	return true;
}

/** Edits of the elements beside an initializer of an array, a map and an archetype: a set, a move, an insert, a removal. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerSiblingEditsTest, "System.VerseCodeModel.OpaqueInitializer.SiblingEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerSiblingEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	struct FEditCase
	{
		const TCHAR* Name;
		const TCHAR* Field;
		const TCHAR* Expected;
		TFunction<bool(FAutomationTestBase&, FVerseCodeModelValue&)> Edit;
	};

	const auto SetFloat = [](FAutomationTestBase& Test, FVerseCodeModelValue* Value, double NewValue)
	{
		FVerseCodeModelFloatValue* Float = CastNode<FVerseCodeModelFloatValue>(Value);
		return Test.TestNotNull(TEXT("The element is a float"), Float) && Test.TestTrue(TEXT("The element is set"), Float->SetValue(NewValue).bOk);
	};
	const auto SetInt = [](FAutomationTestBase& Test, FVerseCodeModelValue* Value, int64 NewValue)
	{
		FVerseCodeModelIntValue* Int = CastNode<FVerseCodeModelIntValue>(Value);
		return Test.TestNotNull(TEXT("The element is an int"), Int) && Test.TestTrue(TEXT("The element is set"), Int->SetValue(NewValue).bOk);
	};

	const FEditCase Cases[] = {
		{ TEXT("An array element set beside it"), TEXT("Limits"), TEXT("array{1.5,init_gap_limit,2.0}"),
			[SetFloat](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				FVerseCodeModelArrayValue& Array = static_cast<FVerseCodeModelArrayValue&>(Value);
				return SetFloat(Test, Array.GetMutableElementValue(0).Pin().Get(), 1.5);
			} },
		{ TEXT("Its array element moved"), TEXT("Limits"), TEXT("array{init_gap_limit,1.0,2.0}"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				return Test.TestTrue(TEXT("Moved"), static_cast<FVerseCodeModelArrayValue&>(Value).MoveElement(1, 0).bOk);
			} },
		{ TEXT("An array element inserted before it"), TEXT("Limits"), TEXT("array{0.5,1.0,init_gap_limit,2.0}"),
			[SetFloat](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				const TVerseCodeModelNodeResult<FVerseCodeModelValue> Inserted = static_cast<FVerseCodeModelArrayValue&>(Value).InsertElement(0);
				return Test.TestTrue(TEXT("Inserted"), Inserted.IsValid()) && SetFloat(Test, Inserted.Pin().Get(), 0.5);
			} },
		{ TEXT("An array element removed before it"), TEXT("Limits"), TEXT("array{init_gap_limit,2.0}"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				return Test.TestTrue(TEXT("Removed"), static_cast<FVerseCodeModelArrayValue&>(Value).RemoveElementAt(0).bOk);
			} },
		{ TEXT("A map value set beside it"), TEXT("Counts"), TEXT("map{\"a\"=>Abs(-4),\"b\"=>3}"),
			[SetInt](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				return SetInt(Test, static_cast<FVerseCodeModelMapValue&>(Value).GetMutableEntryValue(1).Pin().Get(), 3);
			} },
		{ TEXT("Its map entry moved"), TEXT("Counts"), TEXT("map{\"b\"=>2,\"a\"=>Abs(-4)}"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				return Test.TestTrue(TEXT("Moved"), static_cast<FVerseCodeModelMapValue&>(Value).MoveEntry(1, 0).bOk);
			} },
		{ TEXT("A map entry inserted before it"), TEXT("Counts"), TEXT("\"a\"=>Abs(-4),\"b\"=>2}"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				const TVerseCodeModelNodeResult<FVerseCodeModelTupleValue> Inserted = static_cast<FVerseCodeModelMapValue&>(Value).InsertEntry(0);
				FVerseCodeModelStringValue* Key = Inserted.IsValid() ? CastNode<FVerseCodeModelStringValue>(Inserted.Pin()->GetMutableElementValue(0).Pin().Get()) : nullptr;
				return Test.TestNotNull(TEXT("Inserted, keyed by a string"), Key) && Test.TestTrue(TEXT("The key is set"), Key->SetValue(TEXT("c")).bOk);
			} },
		{ TEXT("A map entry removed after it"), TEXT("Counts"), TEXT("map{\"a\"=>Abs(-4)}"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				return Test.TestTrue(TEXT("Removed"), static_cast<FVerseCodeModelMapValue&>(Value).RemoveEntryAt(1).bOk);
			} },
		{ TEXT("An archetype member given a value beside it"), TEXT("Holder"), TEXT("Count:=Abs(-4)"),
			[](FAutomationTestBase& Test, FVerseCodeModelValue& Value)
			{
				// The member the archetype leaves out holds what the class declares, an expression, given another here.
				FVerseCodeModelArchetypeValue& Archetype = static_cast<FVerseCodeModelArchetypeValue&>(Value);
				FVerseCodeModelExpressionValue* Limit = CastNode<FVerseCodeModelExpressionValue>(Archetype.GetMutableElementValueByName(TEXT("Limit")).Pin().Get());
				const TSharedPtr<FVerseCodeModelExpr> Replacement = FVerseCodeModelExpr::ParseExprText(TEXT("init_gap_limit * 2.0"));
				return Test.TestNotNull(TEXT("The member holds the declared expression"), Limit)
					&& Test.TestTrue(TEXT("The member is given another"), Replacement.IsValid() && Limit->SetExpression(Replacement.ToSharedRef()).bOk);
			} },
	};

	for (const FEditCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
		const TSharedPtr<FVerseCodeModelField> Field = Subject.IsValid() ? FindMutableField(*this, *Subject, Case.Field) : nullptr;
		const TSharedPtr<FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetMutableValue().Pin() : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("%s: the field holds a composite"), Case.Name), CastNode<FVerseCodeModelCompositeValue>(Value.Get())))
		{
			continue;
		}

		if (!Case.Edit(*this, *Value))
		{
			continue;
		}

		FString Source;
		const bool bRegenerated = Scope.GetCodeModel().Source().RegenerateClassSourceText(Subject->GetVersePath(), Source);
		CheckKept(*this, bRegenerated, FString::Printf(TEXT("%s: the class regenerates"), Case.Name));
		if (!bRegenerated)
		{
			continue;
		}

		AddInfo(FString::Printf(TEXT("%s: the file regenerates as:\n%s"), Case.Name, *Source));
		const bool bKept = Spells(Source, Case.Expected);
		CheckKept(*this, bKept, FString::Printf(TEXT("%s: the source spells '%s'"), Case.Name, Case.Expected));
		if (bKept)
		{
			TestTrue(*FString::Printf(TEXT("%s: the regenerated source compiles"), Case.Name), Scope.RecompileWithTexts(Source));
		}
	}

	return true;
}

/** ExportClassText into ImportClassText, and a copy of each value into AddField of another class. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerCopyTest, "System.VerseCodeModel.OpaqueInitializer.Copy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerCopyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("init_gap_subject"));
		if (!Scope.FindSubjectClass(*this, TEXT("init_gap_subject")).IsValid())
		{
			return false;
		}

		const FString Exported = CodeModel.Text().ExportClassText(SubjectPath);
		AddInfo(FString::Printf(TEXT("The class exports as:\n%s"), *Exported));
		CheckKept(*this, !Exported.IsEmpty(), TEXT("The class exports"));
		CheckSpellsAll(*this, Exported, TEXT("Exported"));

		const UE::Core::FVersePath PastedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("init_gap_pasted"));
		FString PastedText = Exported.Replace(TEXT("init_gap_subject"), TEXT("init_gap_pasted"), ESearchCase::CaseSensitive);
		const FVerseCodeModelResult Imported = CodeModel.Text().ImportClassText(PastedText, PastedPath);
		CheckKept(*this, Imported.bOk, FString::Printf(TEXT("The export imports as another class: %s"), *Imported.Reason.ToString()));
		if (Imported.bOk)
		{
			FString Source;
			if (TestTrue(TEXT("The imported class regenerates"), CodeModel.Source().RegenerateClassSourceText(PastedPath, Source)))
			{
				AddInfo(FString::Printf(TEXT("The imported class regenerates as:\n%s"), *Source));
				const int32 PastedAt = Source.Find(TEXT("init_gap_pasted<public>"), ESearchCase::CaseSensitive);
				CheckSpellsAll(*this, PastedAt != INDEX_NONE ? Source.Mid(PastedAt) : FString(), TEXT("Imported"));
				// The imported class is added in a file of its own, which a scope cannot compile: it is compiled after the file it was copied from.
				FString SubjectSource;
				if (TestTrue(TEXT("The subject regenerates"), CodeModel.Source().RegenerateClassSourceText(SubjectPath, SubjectSource)))
				{
					CheckKept(*this, Scope.RecompileWithTexts(SubjectSource + TEXT("\n") + Source), TEXT("The imported class compiles beside the class it was copied from"));
				}
			}
		}
	}

	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
		const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("init_gap_target"));
		if (!Subject.IsValid() || !Target.IsValid())
		{
			return false;
		}

		for (const TCHAR* Name : { TEXT("Limit"), TEXT("Count"), TEXT("Scaled"), TEXT("Limits"), TEXT("Counts"), TEXT("MaybeLimit"), TEXT("Holder"), TEXT("Weighed") })
		{
			const TSharedPtr<FVerseCodeModelField> Field = FindMutableField(*this, *Subject, Name);
			const TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr;
			if (!Value.IsValid())
			{
				continue;
			}

			const TSharedRef<FVerseCodeModelValue> Copy = FVerseCodeModelDefaultValue(Value.ToSharedRef()).MakeInstance();
			const TVerseCodeModelNodeResult<FVerseCodeModelField> Added = Target->AddField(FName(Name), Copy);
			CheckKept(*this, Added.IsValid(), FString::Printf(TEXT("A copy of '%s' is added to another class: %s"), Name, Added.IsValid() ? TEXT("added") : *Added.Reason.ToString()));
		}

		FString Source;
		const bool bTargetRegenerated = Scope.GetCodeModel().Source().RegenerateClassSourceText(Target->GetVersePath(), Source);
		CheckKept(*this, bTargetRegenerated, TEXT("The class the copies were added to regenerates"));
		if (bTargetRegenerated)
		{
			AddInfo(FString::Printf(TEXT("The target regenerates as:\n%s"), *Source));
			const int32 TargetAt = Source.Find(TEXT("init_gap_target<public>"), ESearchCase::CaseSensitive);
			CheckSpellsAll(*this, TargetAt != INDEX_NONE ? Source.Mid(TargetAt) : FString(), TEXT("Copied into another class"));
			TestTrue(TEXT("The file with the copies compiles"), Scope.RecompileWithTexts(Source));
		}
	}

	return true;
}

/** An override of the field in a subclass, ChangeType, and DiscardEdits after edits around it. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerOverrideTest, "System.VerseCodeModel.OpaqueInitializer.OverrideAndRetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Child = Scope.FindSubjectClass(*this, TEXT("init_gap_child"));
		if (!Child.IsValid())
		{
			return false;
		}

		for (const TCHAR* Name : { TEXT("Limit"), TEXT("Count"), TEXT("Limits") })
		{
			const TVerseCodeModelNodeResult<FVerseCodeModelField> Override = Child->RequestFieldOverride(FName(Name));
			CheckKept(*this, Override.IsValid(), FString::Printf(TEXT("'%s' is overridden in a subclass: %s"), Name, Override.IsValid() ? TEXT("overridden") : *Override.Reason.ToString()));
			if (Override.IsValid())
			{
				LogValue(*this, FString::Printf(TEXT("The override of '%s'"), Name), *Override.Pin()->GetValue().Pin());
			}
		}

		FString Source;
		const bool bChildRegenerated = Scope.GetCodeModel().Source().RegenerateClassSourceText(Child->GetVersePath(), Source);
		CheckKept(*this, bChildRegenerated, TEXT("The subclass that overrides the fields regenerates"));
		if (bChildRegenerated)
		{
			AddInfo(FString::Printf(TEXT("With the overrides the file regenerates as:\n%s"), *Source));
			CheckKept(*this, Spells(Source, TEXT("Limit<override>:float=init_gap_limit")), TEXT("The override of Limit is written with its initializer"));
			CheckKept(*this, Scope.RecompileWithTexts(Source), TEXT("The file with the overrides compiles"));
		}
	}

	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
		const TSharedPtr<FVerseCodeModelField> Limit = Subject.IsValid() ? FindMutableField(*this, *Subject, TEXT("Limit")) : nullptr;
		if (!Limit.IsValid())
		{
			return false;
		}

		// The field retyped to a copy of what it holds: the declaration is rewritten from the copy.
		const TSharedRef<FVerseCodeModelValue> Copy = FVerseCodeModelDefaultValue(Limit->GetValue().Pin().ToSharedRef()).MakeInstance();
		const bool bRetyped = Limit->ChangeType(Copy);
		AddInfo(FString::Printf(TEXT("ChangeType to a copy of its own value: %s"), bRetyped ? TEXT("taken") : TEXT("refused")));
		FString Source;
		if (TestTrue(TEXT("The subject regenerates"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Subject->GetVersePath(), Source)))
		{
			CheckKept(*this, Spells(Source, TEXT("Limit<public>:float=init_gap_limit")), TEXT("After ChangeType to a copy of its value, the initializer is still spelled"));
		}

		// Then to a float the model spells, and back by discarding the edits.
		TestTrue(TEXT("Retyped to a float literal"), Limit->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.0)));
		const TSharedPtr<FVerseCodeModelFloatValue> Element = CastNode<FVerseCodeModelFloatValue>(
			FindMutableValue<FVerseCodeModelArrayValue>(*this, *Subject, TEXT("Limits"))->GetMutableElementValue(0).Pin());
		TestTrue(TEXT("An element beside the initializer is set"), Element.IsValid() && Element->SetValue(9.0).bOk);
		TestTrue(TEXT("The edits are discarded"), Scope.GetMutableCodeModel().DiscardEdits().bOk);
		TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
		if (TestTrue(TEXT("The subject regenerates after the discard"), Scope.GetCodeModel().Source().RegenerateClassSourceText(Subject->GetVersePath(), Source)))
		{
			CheckSpellsAll(*this, Source, TEXT("After DiscardEdits"));
		}
	}

	return true;
}

/** An archetype that does not set a member whose declaration has such an initializer shows what the class declares (finding 3). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerUnsetMemberTest, "System.VerseCodeModel.OpaqueInitializer.UnsetMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerUnsetMemberTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	for (const TCHAR* Name : { TEXT("Unset"), TEXT("Holder") })
	{
		const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = FindMutableValue<FVerseCodeModelArchetypeValue>(*this, *Subject, Name);
		const TSharedPtr<const FVerseCodeModelValue> Limit = Archetype.IsValid() ? Archetype->GetElementValueByName(TEXT("Limit")).Pin() : nullptr;
		if (!TestNotNull(TEXT("The archetype lists Limit"), Limit.Get()))
		{
			continue;
		}

		LogValue(*this, FString::Printf(TEXT("%s.Limit"), Name), *Limit);
		const bool bInventsDefault = Limit->IsA<FVerseCodeModelFloatValue>() && CastNode<FVerseCodeModelFloatValue>(Limit.Get())->GetValue() == 0.0;
		TestEqual(FString::Printf(TEXT("%s.Limit shows the initializer the class declares"), Name), Limit->ToDisplayString(), FString(TEXT("init_gap_limit")));
		CheckKept(*this, !bInventsDefault, FString::Printf(TEXT("%s.Limit, which the archetype does not set, shows what the class declares rather than an invented 0.0"), Name));
	}

	return true;
}

/** A class the initializer names is renamed: the initializer follows, and the file still compiles (finding 4). */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerRenameTest, "System.VerseCodeModel.OpaqueInitializer.RenameNamedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerRenameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(SubjectSnippet, { TEXT("/Verse.org/Verse") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("init_gap_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath Renamed = CodeModel.RenameClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("init_gap_thing")), TEXT("init_gap_renamed"));
	if (!TestTrue(TEXT("The named class is renamed"), Renamed.IsValid()))
	{
		return false;
	}

	FString Source;
	if (TestTrue(TEXT("The file regenerates"), CodeModel.Source().RegenerateClassSourceText(Renamed, Source)))
	{
		AddInfo(FString::Printf(TEXT("After the rename the file regenerates as:\n%s"), *Source));
		TestTrue(TEXT("The class is declared under its new name"), Spells(Source, TEXT("init_gap_renamed<public>:=class")));
		const bool bFollowed = Spells(Source, TEXT("Abs(init_gap_renamed{}.Weight)"));
		CheckKept(*this, bFollowed, TEXT("The initializer naming the class follows the rename"));
		CheckKept(*this, Scope.RecompileWithTexts(Source), TEXT("The renamed file compiles"));
	}

	return true;
}

/** SaveClass of the editor's own program, with no edit and with an edit of another member: what the file holds after. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelOpaqueInitializerSaveTest, "System.VerseCodeModel.OpaqueInitializer.Save", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelOpaqueInitializerSaveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::OpaqueInitializerTests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_init_gap_save"), TEXT(R"(vcm_init_gap_save_limit<public>:float = 3.5

vcm_init_gap_save<public> := class:
    Limit<public>:float = vcm_init_gap_save_limit
    Count<public>:int = Abs(-4)
    Limits<public>:[]float = array{1.0, vcm_init_gap_save_limit}
    Other<public>:int = 1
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
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(File.GetClassPath()).Pin();
	if (!TestNotNull(TEXT("The class opens"), Class.Get()))
	{
		return false;
	}

	const TCHAR* const Initializers[] = {
		TEXT("Limit<public>:float=vcm_init_gap_save_limit"),
		TEXT("Count<public>:int=Abs(-4)"),
		TEXT("array{1.0,vcm_init_gap_save_limit}"),
	};

	FString Written;
	const bool bSavedUnedited = CodeModel.Save(File.GetClassPath());
	AddInfo(FString::Printf(TEXT("SaveClass with no edit: %s"), bSavedUnedited ? TEXT("saved") : TEXT("refused or nothing to save")));
	if (TestTrue(TEXT("The file reads"), FFileHelper::LoadFileToString(Written, *File.GetFilePath())))
	{
		for (const TCHAR* Initializer : Initializers)
		{
			CheckKept(*this, Spells(Written, Initializer), FString::Printf(TEXT("After a save with no edit, the file spells '%s'"), Initializer));
		}
	}

	const TSharedPtr<FVerseCodeModelIntValue> Other = FindMutableValue<FVerseCodeModelIntValue>(*this, *Class, TEXT("Other"));
	const TSharedPtr<FVerseCodeModelFloatValue> Element = CastNode<FVerseCodeModelFloatValue>(
		FindMutableValue<FVerseCodeModelArrayValue>(*this, *Class, TEXT("Limits"))->GetMutableElementValue(0).Pin());
	if (!TestTrue(TEXT("Other is set"), Other.IsValid() && Other->SetValue(2).bOk)
		|| !TestTrue(TEXT("The element beside the initializer is set"), Element.IsValid() && Element->SetValue(1.5).bOk))
	{
		return false;
	}

	const bool bSaved = CodeModel.Save(File.GetClassPath());
	CheckKept(*this, bSaved, TEXT("The class saves after an edit of another member"));
	if (bSaved && TestTrue(TEXT("The file reads after the save"), FFileHelper::LoadFileToString(Written, *File.GetFilePath())))
	{
		AddInfo(FString::Printf(TEXT("After the save the file holds:\n%s"), *Written));
		TestTrue(TEXT("The edit is saved"), Spells(Written, TEXT("Other<public>:int=2")));
		CheckKept(*this, Spells(Written, TEXT("Limit<public>:float=vcm_init_gap_save_limit")), TEXT("After the save, the named constant is kept"));
		CheckKept(*this, Spells(Written, TEXT("Count<public>:int=Abs(-4)")), TEXT("After the save, the call is kept"));
		CheckKept(*this, Spells(Written, TEXT("array{1.5,vcm_init_gap_save_limit}")), TEXT("After the save, the array keeps its named constant beside the edit"));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
