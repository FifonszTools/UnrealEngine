// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelEditorTestFile.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"
#include "Write/VerseCodeModelSourceText.h"
#include "Write/VerseCodeModelWrite.h"
#include "Write/VerseCodeModelWriteSplice.h"

#include "uLang/Syntax/VstNode.h"

// What a regeneration may change in a file: nothing when no edit is pending, and otherwise only the text the edit is
// expected to touch. Every expectation is the fixture's own text with that one change made in it, compared whole.

namespace UE::VerseCodeModel::Tests::RegenerateMinimal
{

static FString Visible(const FString& Text)
{
	return Text.Replace(TEXT("\r"), TEXT("\\r")).Replace(TEXT("\t"), TEXT("\\t")).Replace(TEXT("\n"), TEXT("\\n\n"));
}

/** The one span two texts differ in, between their longest common prefix and suffix. */
struct FTextDifference
{
	int32 Offset = 0;

	FString Removed;

	FString Added;

	bool IsEmpty() const
	{
		return Removed.IsEmpty() && Added.IsEmpty();
	}
};

static FTextDifference FindDifference(const FString& Before, const FString& After)
{
	int32 Prefix = 0;
	while (Prefix < Before.Len() && Prefix < After.Len() && Before[Prefix] == After[Prefix])
	{
		++Prefix;
	}

	int32 Suffix = 0;
	while (Suffix < Before.Len() - Prefix && Suffix < After.Len() - Prefix && Before[Before.Len() - 1 - Suffix] == After[After.Len() - 1 - Suffix])
	{
		++Suffix;
	}

	FTextDifference Difference;
	Difference.Offset = Prefix;
	Difference.Removed = Before.Mid(Prefix, Before.Len() - Prefix - Suffix);
	Difference.Added = After.Mid(Prefix, After.Len() - Prefix - Suffix);
	return Difference;
}

static bool TestSameText(FAutomationTestBase& Test, const FString& What, const FString& Expected, const FString& Actual)
{
	if (Expected == Actual)
	{
		return true;
	}

	const FTextDifference Difference = FindDifference(Expected, Actual);
	Test.AddError(FString::Printf(TEXT("%s: the text differs from the expected one at offset %d.\nExpected there:\n%s\nGot there:\n%s\nExpected whole:\n%s\nGot whole:\n%s"),
		*What, Difference.Offset, *Visible(Difference.Removed), *Visible(Difference.Added), *Visible(Expected), *Visible(Actual)));
	return false;
}

struct FIdentityFixture
{
	const TCHAR* Name;

	FString Text;
};

/** Sources formatted in ways the printer would not format them, each declaring id_subject at the top level or in id_module. */
static TArray<FIdentityFixture> MakeIdentityFixtures()
{
	TArray<FIdentityFixture> Fixtures;

	Fixtures.Add({ TEXT("tabs"),
		TEXT("id_subject<public> := class:\n")
		TEXT("\tCount<public>:int = 1\n")
		TEXT("\tTwice<public>(X:int):int =\n")
		TEXT("\t\tLocal := X + X\n")
		TEXT("\t\tLocal\n") });

	Fixtures.Add({ TEXT("mixed indentation"),
		TEXT("id_subject<public> := class:\n")
		TEXT("  Count<public>:int = 1\n")
		TEXT("  Twice<public>(X:int):int =\n")
		TEXT("      X + X\n")
		TEXT("\n")
		TEXT("id_other<public> := class:\n")
		TEXT("\tCount<public>:int = 2\n")
		TEXT("\n")
		TEXT("id_third<public> := class:\n")
		TEXT("        Count<public>:int = 3\n") });

	Fixtures.Add({ TEXT("CRLF"),
		TEXT("id_subject<public> := class:\r\n")
		TEXT("    Count<public>:int = 1\r\n")
		TEXT("\r\n")
		TEXT("    Name<public>:string = \"a\"\r\n")
		TEXT("\r\n")
		TEXT("id_other<public> := class:\r\n")
		TEXT("    Count<public>:int = 2\r\n") });

	Fixtures.Add({ TEXT("trailing whitespace and blank lines"),
		TEXT("\n")
		TEXT("\n")
		TEXT("id_subject<public> := class:   \n")
		TEXT("    Count<public>:int = 1  \t\n")
		TEXT("    \n")
		TEXT("\n")
		TEXT("\n")
		TEXT("    Name<public>:string = \"a\"\n")
		TEXT("\n")
		TEXT("\n")
		TEXT("\n")
		TEXT("id_other<public> := class:\n")
		TEXT("    Count<public>:int = 2\n")
		TEXT("\n")
		TEXT("\n") });

	Fixtures.Add({ TEXT("comments"),
		TEXT("# Before everything.\n")
		TEXT("<# A block\n")
		TEXT("   over two lines. #>\n")
		TEXT("id_subject<public> := class: # After the colon.\n")
		TEXT("    # Above a member.\n")
		TEXT("    Count<public>:int = 1 # After a member.\n")
		TEXT("    Name<public>:string = <# inside #> \"a\"\n")
		TEXT("    <# before #> Ratio<public>:float = 1.0\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        # In a body.\n")
		TEXT("        X + X # After a statement.\n")
		TEXT("    # After the last member.\n")
		TEXT("# Between classes.\n")
		TEXT("id_other<public> := class:\n")
		TEXT("    Count<public>:int = 2\n")
		TEXT("# At the end.\n") });

	Fixtures.Add({ TEXT("brace form and colon form"),
		TEXT("id_subject<public> := class\n")
		TEXT("{\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    Twice<public>(X:int):int = { X + X }\n")
		TEXT("}\n")
		TEXT("\n")
		TEXT("id_other<public> := class {\n")
		TEXT("    Count<public>:int = 2\n")
		TEXT("}\n")
		TEXT("\n")
		TEXT("id_third<public> := class:\n")
		TEXT("    Count<public>:int = 3\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        X + X\n") });

	Fixtures.Add({ TEXT("one-line declarations"),
		TEXT("id_subject<public> := class{Count<public>:int=1; Name<public>:string=\"a\"}\n")
		TEXT("id_other<public> := class { Count<public> : int = 2 }\n")
		TEXT("id_third<public> := class {}\n")
		TEXT("id_kind<public> := enum{Red, Green}\n") });

	Fixtures.Add({ TEXT("nested modules"),
		TEXT("id_module<public> := module:\n")
		TEXT("    id_inner<public> := module:\n")
		TEXT("        id_deep<public> := class:\n")
		TEXT("            Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("    id_subject<public> := class:\n")
		TEXT("        Count<public>:int = 2\n") });

	Fixtures.Add({ TEXT("several classes"),
		TEXT("id_base<public> := class:\n")
		TEXT("    Size<public>:float = 1.0\n")
		TEXT("id_subject<public> := class(id_base):\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("\n")
		TEXT("\n")
		TEXT("id_other<public> := class<final>(id_base) {}\n")
		TEXT("id_part<public> := struct { Width<public>:int = 1 }\n")
		TEXT("id_user<public> := class:\n")
		TEXT("    Part<public>:id_part = id_part{Width := 3}\n")
		TEXT("    Parts<public>:[]id_part = array{id_part{}, id_part{Width := 2}}\n") });

	Fixtures.Add({ TEXT("non-ASCII"),
		TEXT("# Commentaire accentu\u00E9, \u65E5\u672C\u8A9E, \U0001F600.\n")
		TEXT("id_subject<public> := class:\n")
		TEXT("    Name<public>:string = \"\u00E9t\u00E9 \u65E5\u672C \U0001F600\" # \u00E0 droite\n")
		TEXT("    Count<public>:int = 1\n") });

	Fixtures.Add({ TEXT("no final newline"),
		TEXT("id_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    Name<public>:string = \"a\"") });

	Fixtures.Add({ TEXT("spacing"),
		TEXT("id_subject<public>:=class  :\n")
		TEXT("    Count<public> : int   =   1\n")
		TEXT("    Name<public>:string=\"a\"\n")
		TEXT("    Items<public>:[]int = array{1,2 ,   3}\n")
		TEXT("    var   Mutable<public>:int = -  2\n")
		TEXT("    Twice<public>( X : int ) : int = X+X\n") });

	return Fixtures;
}

static FString GetSubjectName(const FString& FixtureText)
{
	return FixtureText.Contains(TEXT("id_module")) ? TEXT("id_module/id_subject") : TEXT("id_subject");
}

} // namespace UE::VerseCodeModel::Tests::RegenerateMinimal

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateIdentityTest, "System.VerseCodeModel.Regenerate.Identity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateIdentityTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	for (const RegenerateMinimal::FIdentityFixture& Fixture : RegenerateMinimal::MakeIdentityFixtures())
	{
		const FVerseCodeModelTestScope Scope(Fixture.Text);
		if (!TestTrue(*FString::Printf(TEXT("'%s' compiles"), Fixture.Name), Scope.IsValid()))
		{
			continue;
		}

		const FString SubjectName = RegenerateMinimal::GetSubjectName(Fixture.Text);
		FString Regenerated;
		if (!Scope.FindSubjectClass(*this, SubjectName).IsValid() || !Scope.RegenerateSource(*this, SubjectName, Regenerated))
		{
			continue;
		}

		RegenerateMinimal::TestSameText(*this, FString::Printf(TEXT("'%s' regenerated with no pending edit"), Fixture.Name), Fixture.Text, Regenerated);
	}

	return !HasAnyErrors();
}

namespace UE::VerseCodeModel::Tests::RegenerateMinimal
{

static const TCHAR* LocalityFixture =
	TEXT("# Top comment.\n")
	TEXT("lm_base<public> := class:\n")
	TEXT("    Size<public>:float = 1.0\n")
	TEXT("\n")
	TEXT("lm_contract<public> := interface {}\n")
	TEXT("\n")
	TEXT("lm_other<public> := interface {}\n")
	TEXT("\n")
	TEXT("lm_kind<public> := enum{Red, Green}\n")
	TEXT("\n")
	TEXT("lm_part<public> := struct:\n")
	TEXT("    Width<public>:int = 1\n")
	TEXT("    Depth<public>:int = 2\n")
	TEXT("\n")
	TEXT("lm_subject<public> := class<final>(lm_base, lm_contract):\n")
	TEXT("    # About Count.\n")
	TEXT("    var Count<public> : int = -5 # trailing\n")
	TEXT("    Name<public>:string=\"a\"   \n")
	TEXT("    Ratio<private>:float = 1.5\n")
	TEXT("    Plain:int = 0\n")
	TEXT("    Kind<public>:lm_kind = lm_kind.Red\n")
	TEXT("\n")
	TEXT("    Items<public>:[]int = array{1, 2,   3}\n")
	TEXT("    Part<public>:lm_part = lm_part{Width := 3}\n")
	TEXT("    Bare<public>:int\n")
	TEXT("    Twice<public>(X:int):int =\n")
	TEXT("        Local := X + X\n")
	TEXT("        Local\n")
	TEXT("    Noted<public>(X:int):int =\n")
	TEXT("        # First, double.\n")
	TEXT("        Doubled := X + X # twice\n")
	TEXT("        Doubled   +   1\n")
	TEXT("\n")
	TEXT("    Last<public>:logic = false\n")
	TEXT("\n")
	TEXT("lm_tail<public> := class {}\n");

struct FTextChange
{
	FString From;

	FString To;
};

struct FLocalityCase
{
	const TCHAR* Name;

	/** Edits the model the scope holds; false when an edit was refused. */
	TFunction<bool(const FVerseCodeModelTestScope& Scope)> Edit;

	/** Every span of the fixture the regeneration is expected to change, each found once in it. */
	TArray<FTextChange> Changes;

	const TCHAR* Fixture = LocalityFixture;

	/** The class the regeneration is asked for, which any class of the file gives the same text for. */
	const TCHAR* SubjectName = TEXT("lm_subject");

	EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;

	/** Verse paths of native definitions the fixture reaches without spelling them: see FVerseCodeModelTestScope. */
	TArray<FString> NativeVersePaths;
};

static TSharedPtr<FVerseCodeModelClass> FindClass(const FVerseCodeModelTestScope& Scope, const TCHAR* Name)
{
	return Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(Name)).Pin();
}

template <typename ValueType>
static TSharedPtr<ValueType> FindValue(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, ClassName);
	return Class.IsValid() ? ResolveMutableValueAs<ValueType>(Class->GetMutableField(FieldName)) : nullptr;
}

static TSharedPtr<FVerseCodeModelField> FindField(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, ClassName);
	return Class.IsValid() ? Class->GetMutableField(FieldName).Pin() : nullptr;
}

static UE::Core::FVersePath PathOf(const TCHAR* RelativePath)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath);
}

static TArray<FLocalityCase> MakeLocalityCases()
{
	TArray<FLocalityCase> Cases;

	Cases.Add({ TEXT("an int loses its sign"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelIntValue> Value = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Count"));
			return Value.IsValid() && Value->SetValue(7);
		},
		{ { TEXT("= -5 #"), TEXT("= 7 #") } } });

	Cases.Add({ TEXT("an int keeps its sign"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelIntValue> Value = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Count"));
			return Value.IsValid() && Value->SetValue(-9);
		},
		{ { TEXT("-5"), TEXT("-9") } } });

	Cases.Add({ TEXT("a float gains a sign"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFloatValue> Value = FindValue<FVerseCodeModelFloatValue>(Scope, TEXT("lm_subject"), TEXT("Ratio"));
			return Value.IsValid() && Value->SetValue(-2.5);
		},
		{ { TEXT("= 1.5"), TEXT("= -2.5") } } });

	Cases.Add({ TEXT("a string is set"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelStringValue> Value = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("lm_subject"), TEXT("Name"));
			return Value.IsValid() && Value->SetValue(TEXT("b \"q\" \u00E9t\u00E9 {1}"));
		},
		{ { TEXT("=\"a\""), TEXT("=\"b \\\"q\\\" \u00E9t\u00E9 \\{1\\}\"") } } });

	Cases.Add({ TEXT("a logic is set"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelLogicValue> Value = FindValue<FVerseCodeModelLogicValue>(Scope, TEXT("lm_subject"), TEXT("Last"));
			return Value.IsValid() && Value->SetValue(true);
		},
		{ { TEXT("= false"), TEXT("= true") } } });

	Cases.Add({ TEXT("a field is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RenameField(TEXT("Ratio"), TEXT("Scale")).bOk;
		},
		{ { TEXT("Ratio<private>"), TEXT("Scale<private>") } } });

	Cases.Add({ TEXT("a stated access level is changed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("lm_subject"), TEXT("Ratio"))->SetAccess(EVerseCodeModelAccess::Public);
		},
		{ { TEXT("<private>"), TEXT("<public>") } } });

	Cases.Add({ TEXT("an access level is stated"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("lm_subject"), TEXT("Plain"))->SetAccess(EVerseCodeModelAccess::Public);
		},
		{ { TEXT("Plain:int"), TEXT("Plain<public>:int") } } });

	Cases.Add({ TEXT("a value is made a var"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("lm_subject"), TEXT("Name"))->SetStorage(EVerseCodeModelFieldStorage::Var);
		},
		{ { TEXT("    Name<public>"), TEXT("    var Name<public>") } } });

	Cases.Add({ TEXT("a var is made a value"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("lm_subject"), TEXT("Count"))->SetStorage(EVerseCodeModelFieldStorage::Value);
		},
		{ { TEXT("var Count"), TEXT("Count") } } });

	Cases.Add({ TEXT("a declaration is given an initializer"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelIntValue> Value = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Bare"));
			return Value.IsValid() && Value->SetValue(4);
		},
		{ { TEXT("Bare<public>:int\n"), TEXT("Bare<public>:int = 4\n") } } });

	Cases.Add({ TEXT("a field is retyped"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("lm_subject"), TEXT("Plain"))->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5));
		},
		{ { TEXT("Plain:int = 0"), TEXT("Plain:float = 2.5") } } });

	Cases.Add({ TEXT("an element is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("lm_subject"), TEXT("Items"));
			return Items.IsValid() && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(3, 4);
		},
		{ { TEXT("   3}"), TEXT("   3, 4}") } } });

	Cases.Add({ TEXT("the first element is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("lm_subject"), TEXT("Items"));
			return Items.IsValid() && Items->RemoveElementAt(0);
		},
		{ { TEXT("array{1, 2,"), TEXT("array{2,") } } });

	Cases.Add({ TEXT("the last element is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("lm_subject"), TEXT("Items"));
			return Items.IsValid() && Items->RemoveElementAt(2);
		},
		{ { TEXT("2,   3}"), TEXT("2}") } } });

	Cases.Add({ TEXT("an element is removed and another added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("lm_subject"), TEXT("Items"));
			return Items.IsValid() && Items->RemoveElementAt(2) && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(2, 9);
		},
		{ { TEXT("2,   3}"), TEXT("2, 9}") } } });

	Cases.Add({ TEXT("an argument is changed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("lm_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 4);
		},
		{ { TEXT("Width := 3"), TEXT("Width := 4") } } });

	Cases.Add({ TEXT("an argument is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("lm_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 5);
		},
		{ { TEXT("Width := 3}"), TEXT("Width := 3, Depth := 5}") } } });

	Cases.Add({ TEXT("an argument set back to its default is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("lm_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 1);
		},
		{ { TEXT("lm_part{Width := 3}"), TEXT("lm_part{}") } } });

	Cases.Add({ TEXT("a field is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a field is added to an empty braced body"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_tail"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("lm_tail<public> := class {}"), TEXT("lm_tail<public> := class {\n    Added<public>:int = 5\n}") } } });

	Cases.Add({ TEXT("a field is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveField(TEXT("Ratio")).bOk;
		},
		{ { TEXT("    Ratio<private>:float = 1.5\n"), TEXT("") } } });

	Cases.Add({ TEXT("a field is removed with its comments"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveField(TEXT("Count")).bOk;
		},
		{ { TEXT("    # About Count.\n    var Count<public> : int = -5 # trailing\n"), TEXT("") } } });

	Cases.Add({ TEXT("the last field is removed with the blank line before it"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveField(TEXT("Last")).bOk;
		},
		{ { TEXT("\n    Last<public>:logic = false\n"), TEXT("") } } });

	Cases.Add({ TEXT("a function is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveFunction(TEXT("Twice")).bOk;
		},
		{ { TEXT("    Twice<public>(X:int):int =\n        Local := X + X\n        Local\n"), TEXT("") } } });

	Cases.Add({ TEXT("a function is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			const TSharedPtr<const FVerseCodeModelFunction> Twice = Subject->GetFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Subject->RenameFunction(*Twice, TEXT("Double"));
		},
		{ { TEXT("Twice<public>"), TEXT("Double<public>") } } });

	Cases.Add({ TEXT("a function body is replaced"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("X * 2"));
		},
		{ { TEXT("        Local := X + X\n        Local\n"), TEXT("        X * 2\n") } } });

	Cases.Add({ TEXT("a class specifier is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->AddSpecifier(EVerseCodeModelClassSpecifier::Unique).bOk;
		},
		{ { TEXT("class<final>("), TEXT("class<final><unique>(") } } });

	Cases.Add({ TEXT("a class specifier is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final).bOk;
		},
		{ { TEXT("class<final>("), TEXT("class(") } } });

	Cases.Add({ TEXT("a class specifier is swapped for another"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			return Subject->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final) && Subject->AddSpecifier(EVerseCodeModelClassSpecifier::Unique);
		},
		{ { TEXT("class<final>("), TEXT("class<unique>(") } } });

	Cases.Add({ TEXT("a class access level is changed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->SetAccess(EVerseCodeModelAccess::Internal).bOk;
		},
		{ { TEXT("lm_subject<public>"), TEXT("lm_subject<internal>") } } });

	Cases.Add({ TEXT("a constructor access level is stated"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_tail"))->SetConstructorAccess(EVerseCodeModelAccess::Internal).bOk;
		},
		{ { TEXT("lm_tail<public> := class {}"), TEXT("lm_tail<public> := class<internal> {}") } } });

	Cases.Add({ TEXT("a supertype is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->AddSupertype(PathOf(TEXT("lm_other"))).bOk;
		},
		{ { TEXT("lm_contract)"), TEXT("lm_contract, lm_other)") } } });

	Cases.Add({ TEXT("a supertype is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject"))->RemoveSupertype(PathOf(TEXT("lm_contract"))).bOk;
		},
		{ { TEXT("(lm_base, lm_contract)"), TEXT("(lm_base)") } } });

	Cases.Add({ TEXT("a supertype is swapped for another"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			return Subject->RemoveSupertype(PathOf(TEXT("lm_contract"))) && Subject->AddSupertype(PathOf(TEXT("lm_other")));
		},
		{ { TEXT("(lm_base, lm_contract)"), TEXT("(lm_base, lm_other)") } } });

	Cases.Add({ TEXT("a first supertype is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_tail"))->AddSupertype(PathOf(TEXT("lm_contract"))).bOk;
		},
		{ { TEXT("lm_tail<public> := class {}"), TEXT("lm_tail<public> := class(lm_contract) {}") } } });

	Cases.Add({ TEXT("a class is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("lm_other"))).bOk;
		},
		{ { TEXT("\nlm_other<public> := interface {}\n"), TEXT("") } } });

	Cases.Add({ TEXT("a class is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return Scope.GetMutableCodeModel().RenameClass(PathOf(TEXT("lm_part")), TEXT("lm_piece")).IsValid();
		},
		{ { TEXT("lm_part<public> := struct"), TEXT("lm_piece<public> := struct") }, { TEXT("Part<public>:lm_part = lm_part{"), TEXT("Part<public>:lm_piece = lm_piece{") } } });

	Cases.Add({ TEXT("several edits to several classes"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			const TSharedPtr<FVerseCodeModelFloatValue> Size = FindValue<FVerseCodeModelFloatValue>(Scope, TEXT("lm_base"), TEXT("Size"));
			const TSharedPtr<FVerseCodeModelIntValue> Count = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Count"));
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("lm_subject"), TEXT("Items"));
			return Size.IsValid() && Size->SetValue(2.0)
				&& Count.IsValid() && Count->SetValue(7)
				&& FindField(Scope, TEXT("lm_subject"), TEXT("Count"))->SetStorage(EVerseCodeModelFieldStorage::Value)
				&& Subject->RenameField(TEXT("Name"), TEXT("Title"))
				&& Subject->RemoveField(TEXT("Ratio"))
				&& Items.IsValid() && Items->RemoveElementAt(1)
				&& Subject->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid()
				&& Subject->RemoveField(TEXT("Last"))
				&& Subject->AddSupertype(PathOf(TEXT("lm_other")))
				&& Subject->AddSpecifier(EVerseCodeModelClassSpecifier::Unique)
				&& FindClass(Scope, TEXT("lm_tail"))->AddSupertype(PathOf(TEXT("lm_contract")));
		},
		{
			{ TEXT("Size<public>:float = 1.0"), TEXT("Size<public>:float = 2.0") },
			{ TEXT("class<final>(lm_base, lm_contract)"), TEXT("class<final><unique>(lm_base, lm_contract, lm_other)") },
			{ TEXT("var Count<public> : int = -5 #"), TEXT("Count<public> : int = 7 #") },
			{ TEXT("    Name<public>"), TEXT("    Title<public>") },
			{ TEXT("    Ratio<private>:float = 1.5\n"), TEXT("") },
			{ TEXT("array{1, 2,   3}"), TEXT("array{1, 3}") },
			{ TEXT("\n    Last<public>:logic = false\n"), TEXT("    Added<public>:int = 5\n") },
			{ TEXT("lm_tail<public> := class {}"), TEXT("lm_tail<public> := class(lm_contract) {}") },
		} });

	Cases.Add({ TEXT("a function is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lm_subject")).IsValid() && FindClass(Scope, TEXT("lm_subject"))->ImportFunctionVerseText(TEXT("Thrice<public>(X:int):int =\n    Local := X + X\n    Local + X")).IsValid();
		},
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n") } } });

	Cases.Add({ TEXT("a field is added with an attribute its file has no using for"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> Added = FindClass(Scope, TEXT("lm_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
			return Added.IsValid() && Added->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable")));
		},
		{
			{ TEXT("# Top comment.\n"), TEXT("using { /Verse.org/Simulation }\n\n# Top comment.\n") },
			{ TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    @editable\n    Added<public>:int = 5\n") },
		} });

	Cases.Add({ TEXT("one statement of a body is changed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("Local := X * 3\nLocal"));
		},
		{ { TEXT("Local := X + X\n"), TEXT("Local := X * 3\n") } } });

	Cases.Add({ TEXT("a statement is added to a body"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Noted = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Noted")).Pin();
			return Noted.IsValid() && Noted->SetBodyText(TEXT("# First, double.\nDoubled := X + X # twice\nMore := Doubled + Doubled\nDoubled + 1"));
		},
		{ { TEXT("Doubled := X + X # twice\n"), TEXT("Doubled := X + X # twice\n        More := Doubled + Doubled\n") } } });
	Cases.Add({ TEXT("a parameter is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->RenameParameter(0, TEXT("Y"));
		},
		{ { TEXT("Twice<public>(X:int):int =\n        Local := X + X\n"), TEXT("Twice<public>(Y:int):int =\n        Local := Y + Y\n") } } });

	Cases.Add({ TEXT("a parameter is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->AddParameter(TEXT("Z:int"));
		},
		{ { TEXT("Twice<public>(X:int)"), TEXT("Twice<public>(X:int, Z:int)") } } });

	Cases.Add({ TEXT("a statement is changed in a body with comments"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Noted = FindClass(Scope, TEXT("lm_subject"))->GetMutableFunction(TEXT("Noted")).Pin();
			return Noted.IsValid() && Noted->SetBodyText(TEXT("# First, double.\nDoubled := X + X # twice\nDoubled + 2"));
		},
		{ { TEXT("Doubled   +   1\n"), TEXT("Doubled   +   2\n") } } });

	Cases.Add({ TEXT("a function with comments in its body is renamed and made internal"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			const TSharedPtr<const FVerseCodeModelFunction> Noted = Subject->GetFunction(TEXT("Noted")).Pin();
			const TSharedPtr<FVerseCodeModelFunction> Renamed = Noted.IsValid() && Subject->RenameFunction(*Noted, TEXT("Marked")) ? Subject->GetMutableFunction(TEXT("Marked")).Pin() : nullptr;
			return Renamed.IsValid() && Renamed->SetAccess(EVerseCodeModelAccess::Internal);
		},
		{ { TEXT("Noted<public>"), TEXT("Marked<internal>") } } });
	Cases.Add({ TEXT("a reference to an enumerator is changed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelReferenceValue> Kind = FindValue<FVerseCodeModelReferenceValue>(Scope, TEXT("lm_subject"), TEXT("Kind"));
			return Kind.IsValid() && Kind->SetReferencedVersePath(PathOf(TEXT("lm_kind/Green")));
		},
		{ { TEXT("lm_kind.Red"), TEXT("lm_kind.Green") } } });

	Cases.Add({ TEXT("an inherited field is overridden"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFloatValue> Size = ResolveMutableValueAs<FVerseCodeModelFloatValue>(FindClass(Scope, TEXT("lm_subject"))->RequestFieldOverride(TEXT("Size")).Node);
			return Size.IsValid() && Size->SetValue(4.0);
		},
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Size<override>:float = 4.0\n") } } });

	// Attributes on classes, which only code under an Epic root may declare.
	static const TCHAR* AttributeFixture =
		TEXT("@attribscope_class\n")
		TEXT("la_marker<public> := class<computes>(attribute) {}\n")
		TEXT("\n")
		TEXT("@attribscope_class\n")
		TEXT("la_noted<public> := class<computes>(attribute):\n")
		TEXT("    Note<public>:string = \"\"\n")
		TEXT("    Level<public>:int = 0\n")
		TEXT("\n")
		TEXT("la_module<public> := module:\n")
		TEXT("    # About la_plain.\n")
		TEXT("    la_plain<public> := class {}\n")
		TEXT("\n")
		TEXT("@la_marker\n")
		TEXT("la_marked<public> := class {}\n")
		TEXT("\n")
		TEXT("@la_marker @la_noted{Note := \"hello\"}\n")
		TEXT("la_annotated<public> := class:\n")
		TEXT("    Count<public>:int = 1\n");

	const auto EpicPathOf = [](const TCHAR* RelativePath)
	{
		return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, EVerseCodeModelTestRoot::Epic);
	};

	const auto FindEpicClass = [EpicPathOf](const FVerseCodeModelTestScope& Scope, const TCHAR* Name)
	{
		return Scope.GetCodeModel().FindClass(EpicPathOf(Name)).Pin();
	};

	Cases.Add({ TEXT("attributes: a bare attribute is added to a class in a module"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			return FindEpicClass(Scope, TEXT("la_module/la_plain"))->AddAttribute(EpicPathOf(TEXT("la_marker"))).bOk;
		},
		{ { TEXT("    la_plain<public> := class {}\n"), TEXT("    @la_marker\n    la_plain<public> := class {}\n") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("attributes: an attribute with arguments is added"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelValue> Arguments = Scope.GetCodeModel().MakeValueForClass(EpicPathOf(TEXT("la_noted")));
			FVerseCodeModelArchetypeValue* Archetype = CastNode<FVerseCodeModelArchetypeValue>(Arguments.Get());
			return Archetype != nullptr && Archetype->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Note"), TEXT("added"))
				&& FindEpicClass(Scope, TEXT("la_marked"))->AddAttribute(EpicPathOf(TEXT("la_noted")), Arguments.ToSharedRef()).IsValid();
		},
		{ { TEXT("@la_marker\nla_marked"), TEXT("@la_marker\n@la_noted {Note := \"added\"}\nla_marked") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("attributes: an attribute on a line of its own is removed"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			return FindEpicClass(Scope, TEXT("la_marked"))->RemoveAttribute(EpicPathOf(TEXT("la_marker"))).bOk;
		},
		{ { TEXT("@la_marker\nla_marked"), TEXT("la_marked") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("attributes: the first of two attributes on one line is removed"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			return FindEpicClass(Scope, TEXT("la_annotated"))->RemoveAttribute(EpicPathOf(TEXT("la_marker"))).bOk;
		},
		{ { TEXT("@la_marker @la_noted"), TEXT("@la_noted") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("attributes: the last of two attributes on one line is removed"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			return FindEpicClass(Scope, TEXT("la_annotated"))->RemoveAttribute(EpicPathOf(TEXT("la_noted"))).bOk;
		},
		{ { TEXT("@la_marker @la_noted{Note := \"hello\"}\n"), TEXT("@la_marker\n") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("attributes: an argument is changed and another added"),
		[EpicPathOf, FindEpicClass](const FVerseCodeModelTestScope& Scope)
		{
			FVerseCodeModelArchetypeValue* Written = CastNode<FVerseCodeModelArchetypeValue>(FindEpicClass(Scope, TEXT("la_annotated"))->GetMutableAttributeValue(EpicPathOf(TEXT("la_noted"))).Pin().Get());
			return Written != nullptr && Written->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Note"), TEXT("bye"))
				&& Written->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Level"), 3);
		},
		{ { TEXT("{Note := \"hello\"}"), TEXT("{Note := \"bye\", Level := 3}") } },
		AttributeFixture, TEXT("la_marked"), EVerseCodeModelTestRoot::Epic });
	// Function bodies written on one line, between braces, and with semicolons. Its interpolations call ToString,
	// which the fixture does not spell: its cases name /Verse.org/Verse.
	static const TCHAR* BodiesFixture =
		TEXT("lb_subject<public> := class:\n")
		TEXT("    One<public>(X:int):int = X + 1\n")
		TEXT("    Braced<public>(X:int):int = { X + 2 }\n")
		TEXT("    Block<public>(X:int):int =\n")
		TEXT("    {\n")
		TEXT("        Y := X + 3\n")
		TEXT("        Y\n")
		TEXT("    }\n")
		TEXT("    Semi<public>(X:int):int = { Y := X + 4; Y }\n")
		TEXT("    Text<public>(S:string):string =\n")
		TEXT("        Prefix := \"v{S}\" + \"\\t{S}!\"\n")
		TEXT("        Prefix\n");

	const auto SetBody = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FunctionName, const TCHAR* BodyText)
	{
		const TSharedPtr<FVerseCodeModelFunction> Function = FindClass(Scope, TEXT("lb_subject"))->GetMutableFunction(FunctionName).Pin();
		return Function.IsValid() && Function->SetBodyText(BodyText);
	};

	Cases.Add({ TEXT("bodies: a body written on one line is changed"),
		[SetBody](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("One"), TEXT("X * 5")); },
		{ { TEXT("= X + 1\n"), TEXT("= X * 5\n") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });

	Cases.Add({ TEXT("bodies: a body written between braces on one line is changed"),
		[SetBody](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Braced"), TEXT("X * 5")); },
		{ { TEXT("= { X + 2 }"), TEXT("= { X * 5 }") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });

	Cases.Add({ TEXT("bodies: a statement is added to a body written between braces on lines"),
		[SetBody](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Block"), TEXT("Y := X + 3\nZ := Y\nZ")); },
		{ { TEXT("        Y := X + 3\n        Y\n    }\n"), TEXT("        Y := X + 3\n        Z := Y\n        Z\n    }\n") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });

	Cases.Add({ TEXT("bodies: a statement is added to a body written with semicolons"),
		[SetBody](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Semi"), TEXT("Y := X + 4\nZ := Y\nZ")); },
		{ { TEXT("= { Y := X + 4; Y }"), TEXT("=\n        Y := X + 4\n        Z := Y\n        Z") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });

	Cases.Add({ TEXT("bodies: a statement is added after one that interpolates strings"),
		[SetBody](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Text"), TEXT("Prefix := \"v{S}\" + \"\\t{S}!\"\nMore := Prefix\nMore")); },
		{ { TEXT("        Prefix\n"), TEXT("        More := Prefix\n        More\n") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });
	Cases.Add({ TEXT("bodies: a function with a body between braces is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lb_subject"));
			const TSharedPtr<const FVerseCodeModelFunction> Block = Subject->GetFunction(TEXT("Block")).Pin();
			return Block.IsValid() && Subject->RenameFunction(*Block, TEXT("Renamed"));
		},
		{ { TEXT("Block<public>"), TEXT("Renamed<public>") } },
		BodiesFixture, TEXT("lb_subject"), EVerseCodeModelTestRoot::User, { TEXT("/Verse.org/Verse") } });

	static const TCHAR* CommentedEmptyFixture =
		TEXT("lc_subject<public> := class { # Nothing yet.\n")
		TEXT("}\n");

	Cases.Add({ TEXT("a field is added to a braced body that holds only a comment on the line of its brace"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lc_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("# Nothing yet.\n"), TEXT("# Nothing yet.\n    Added<public>:int = 5\n") } },
		CommentedEmptyFixture, TEXT("lc_subject") });
	// Tabs, CRLF, a module around the classes, braces on lines of their own, lists written one item a line and a
	// class written on one line.
	static const TCHAR* TabsFixture =
		TEXT("using { /Verse.org/Simulation }\r\n")
		TEXT("\r\n")
		TEXT("lt_module<public> := module:\r\n")
		TEXT("\tlt_base<public> := class:\r\n")
		TEXT("\t\tSize<public>:float = 1.0\r\n")
		TEXT("\r\n")
		TEXT("\tlt_part<public> := struct:\r\n")
		TEXT("\t\tWidth<public>:int = 1\r\n")
		TEXT("\t\tDepth<public>:int = 2\r\n")
		TEXT("\r\n")
		TEXT("\tlt_subject<public> := class(lt_base)\r\n")
		TEXT("\t{\r\n")
		TEXT("\t\tCount<public>:int = 1\r\n")
		TEXT("\t\tItems<public>:[]int = array{\r\n")
		TEXT("\t\t\t1,\r\n")
		TEXT("\t\t\t2\r\n")
		TEXT("\t\t}\r\n")
		TEXT("\t\tPart<public>:lt_part = lt_part:\r\n")
		TEXT("\t\t\tWidth := 3\r\n")
		TEXT("\t\tTwice<public>(X:int):int =\r\n")
		TEXT("\t\t\tX + X\r\n")
		TEXT("\t}\r\n")
		TEXT("\r\n")
		TEXT("\tlt_line<public> := class { A<public>:int = 1; B<public>:int = 2 }\r\n");

	static const TCHAR* TabsSubject = TEXT("lt_module/lt_subject");

	Cases.Add({ TEXT("tabs: a field is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TabsSubject)->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("\t\t\tX + X\r\n"), TEXT("\t\t\tX + X\r\n\t\tAdded<public>:int = 5\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: a function is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TabsSubject).IsValid() && FindClass(Scope, TabsSubject)->ImportFunctionVerseText(TEXT("Thrice<public>(X:int):int =\n    Local := X + X\n    Local + X")).IsValid();
		},
		{ { TEXT("\t\t\tX + X\r\n"), TEXT("\t\t\tX + X\r\n\t\tThrice<public>(X:int):int =\r\n\t\t\tLocal := X + X\r\n\t\t\tLocal + X\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: a field is added with an attribute"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> Added = FindClass(Scope, TabsSubject)->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
			return Added.IsValid() && Added->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable")));
		},
		{ { TEXT("\t\t\tX + X\r\n"), TEXT("\t\t\tX + X\r\n\t\t@editable\r\n\t\tAdded<public>:int = 5\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: the last member is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TabsSubject)->RemoveFunction(TEXT("Twice")).bOk;
		},
		{ { TEXT("\t\tTwice<public>(X:int):int =\r\n\t\t\tX + X\r\n"), TEXT("") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: an element is added to a list written one item a line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TabsSubject, TEXT("Items"));
			return Items.IsValid() && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(2, 9);
		},
		{ { TEXT("\t\t\t2\r\n"), TEXT("\t\t\t2,\r\n\t\t\t9\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: the first element is removed from a list written one item a line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TabsSubject, TEXT("Items"));
			return Items.IsValid() && Items->RemoveElementAt(0);
		},
		{ { TEXT("\t\t\t1,\r\n"), TEXT("") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: the last element is removed from a list written one item a line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = FindValue<FVerseCodeModelArrayValue>(Scope, TabsSubject, TEXT("Items"));
			return Items.IsValid() && Items->RemoveElementAt(1);
		},
		{ { TEXT("\t\t\t1,\r\n\t\t\t2\r\n"), TEXT("\t\t\t1\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: an argument is added to an archetype written one argument a line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TabsSubject, TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 5);
		},
		{ { TEXT("\t\t\tWidth := 3\r\n"), TEXT("\t\t\tWidth := 3\r\n\t\t\tDepth := 5\r\n") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: a field is added to a class written on one line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lt_module/lt_line"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("B<public>:int = 2 }"), TEXT("B<public>:int = 2; Added<public>:int = 5 }") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: a field is removed from a class written on one line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lt_module/lt_line"))->RemoveField(TEXT("A")).bOk;
		},
		{ { TEXT("{ A<public>:int = 1; B"), TEXT("{ B") } },
		TabsFixture, TabsSubject });

	Cases.Add({ TEXT("tabs: a class is removed from a module"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("lt_module/lt_line"))).bOk;
		},
		{ { TEXT("\r\n\tlt_line<public> := class { A<public>:int = 1; B<public>:int = 2 }\r\n"), TEXT("") } },
		TabsFixture, TabsSubject });

	// No line break at the end of the text.
	static const TCHAR* OpenEndedFixture =
		TEXT("le_subject<public> := class:\n")
		TEXT("  Count<public>:int = 1\n")
		TEXT("  Name<public>:string = \"a\"");

	Cases.Add({ TEXT("no final line break: a field is added"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("le_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
		},
		{ { TEXT("  Name<public>:string = \"a\""), TEXT("  Name<public>:string = \"a\"\n  Added<public>:int = 5") } },
		OpenEndedFixture, TEXT("le_subject") });

	Cases.Add({ TEXT("no final line break: the last field is removed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("le_subject"))->RemoveField(TEXT("Name")).bOk;
		},
		{ { TEXT("\n  Name<public>:string = \"a\""), TEXT("") } },
		OpenEndedFixture, TEXT("le_subject") });

	static const TCHAR* BlockClauseFixture =
		TEXT("lk_subject<public> := class:\n")
		TEXT("    var Count<public>:int = 0\n")
		TEXT("    # About the block.\n")
		TEXT("    block:\n")
		TEXT("        set Count = 1 # one\n");

	Cases.Add({ TEXT("a block clause is replaced"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TArray<TSharedRef<FVerseCodeModelBlockClause>> BlockClauses = FindClass(Scope, TEXT("lk_subject"))->GetMutableBlockClauses();
			return BlockClauses.Num() == 1 && BlockClauses[0]->SetBodyText(TEXT("set Count = 5"));
		},
		{ { TEXT("        set Count = 1 # one\n"), TEXT("        set Count = 5\n") } },
		BlockClauseFixture, TEXT("lk_subject") });

	// A specifier written with a module list is one node whose text holds braces: what is between its angle brackets is replaced.
	static const TCHAR* ScopedFixture =
		TEXT("ls_subject<public> := class:\n")
		TEXT("    Narrowed< scoped { /vcm_tests } >:int = 1 # trailing\n")
		TEXT("    Wide<public>:int = 2\n");

	Cases.Add({ TEXT("a scoped access level is replaced"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindField(Scope, TEXT("ls_subject"), TEXT("Narrowed"))->SetAccess(EVerseCodeModelAccess::Public);
		},
		{ { TEXT("< scoped { /vcm_tests } >"), TEXT("<public>") } },
		ScopedFixture, TEXT("ls_subject") });

	static const TCHAR* ExpressionFixture =
		TEXT("lx_base<public>:int = 2\n")
		TEXT("\n")
		TEXT("lx_subject<public> := class:\n")
		TEXT("    Limit<public>:int = lx_base + 1 # trailing\n");

	// The model spells an expression it is given in its own way: the spacing of the text it was read from is gone before it is written.
	Cases.Add({ TEXT("an expression is replaced by another"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelExpressionValue> Limit = FindValue<FVerseCodeModelExpressionValue>(Scope, TEXT("lx_subject"), TEXT("Limit"));
			const TSharedPtr<FVerseCodeModelExpr> Authored = FVerseCodeModelExpr::ParseExprText(TEXT("lx_base   *   (2+3)"));
			return Limit.IsValid() && Authored.IsValid() && Limit->SetExpression(Authored.ToSharedRef()).bOk;
		},
		{ { TEXT("lx_base + 1 #"), TEXT("lx_base * (2 + 3) #") } },
		ExpressionFixture, TEXT("lx_subject") });

	static const TCHAR* OneLineFixture =
		TEXT("lo_subject<public> := class { Twice<public>(X:int):int = X + X; Count<public>:int = 1 }\n");

	Cases.Add({ TEXT("a function of several lines is added to a class written on one line"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("lo_subject"))->ImportFunctionVerseText(TEXT("Thrice<public>(X:int):int =\n    Local := X + X\n    Local + X")).IsValid();
		},
		{ { TEXT("Count<public>:int = 1 }"), TEXT("Count<public>:int = 1\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n}") } },
		OneLineFixture, TEXT("lo_subject") });

	// The function's text is printed from the model, which has the new name: the name's own edit, inside what is replaced, is not made twice.
	Cases.Add({ TEXT("a function is renamed and its body replaced"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lm_subject"));
			const TSharedPtr<FVerseCodeModelFunction> Twice = Subject->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("X * 2")) && Subject->RenameFunction(*Twice, TEXT("Double"));
		},
		{ { TEXT("Twice<public>(X:int):int =\n        Local := X + X\n        Local\n"), TEXT("Double<public>(X:int):int =\n        X * 2\n") } } });

	// The printer would write neither the tabs nor the missing line break at the end.
	static const TCHAR* OpenEndedTabsFixture =
		TEXT("lt_subject<public> := class:\n")
		TEXT("\tCount<public>:int = 1 # one\n")
		TEXT("\tTwice<public>(X:int):int =\n")
		TEXT("\t\tX + X");

	Cases.Add({ TEXT("tabs and no final line break: a value is set and a function is renamed"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("lt_subject"));
			const TSharedPtr<FVerseCodeModelIntValue> Count = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lt_subject"), TEXT("Count"));
			const TSharedPtr<const FVerseCodeModelFunction> Twice = Subject->GetFunction(TEXT("Twice")).Pin();
			return Count.IsValid() && Count->SetValue(-3) && Twice.IsValid() && Subject->RenameFunction(*Twice, TEXT("Double"));
		},
		{ { TEXT("= 1 #"), TEXT("= -3 #") }, { TEXT("Twice<public>"), TEXT("Double<public>") } },
		OpenEndedTabsFixture, TEXT("lt_subject") });

	return Cases;
}

/** An edit that cannot be written into the file's text as the file is written: the file is printed whole, for the reason given. */
struct FRefusedCase
{
	const TCHAR* Name;

	/** Edits the model the scope holds; false when an edit was refused. */
	TFunction<bool(const FVerseCodeModelTestScope& Scope)> Edit;

	/** FWriter::FRegenerateStats::LastWholeFileReason after the regeneration. */
	const TCHAR* Reason;

	const TCHAR* Fixture = LocalityFixture;

	const TCHAR* SubjectName = TEXT("lm_subject");

	EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;
};

static TArray<FRefusedCase> MakeRefusedCases()
{
	TArray<FRefusedCase> Cases;

	Cases.Add({ TEXT("a class is added to a file of its own"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			return Scope.GetMutableCodeModel().AddClass(PathOf(TEXT("lm_alone"))).IsValid();
		},
		TEXT("the class is added to a file of its own"),
		LocalityFixture, TEXT("lm_alone") });

	static const TCHAR* SharedLineFixture =
		TEXT("lr_subject<public> := class { Twice<public>(X:int):int = X + X; Count<public>:int = 1 }\n");

	Cases.Add({ TEXT("a function followed on its line is given a body of several lines"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lr_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("Local := X + X\nLocal"));
		},
		TEXT("writing a text of several lines over what is followed on its line"),
		SharedLineFixture, TEXT("lr_subject") });

	static const TCHAR* ParametricFixture =
		TEXT("lp_pair<public>(t:type) := struct:\n")
		TEXT("    First<public>:int = 1\n")
		TEXT("    Second<public>:int = 2\n")
		TEXT("\n")
		TEXT("lp_subject<public> := class:\n")
		TEXT("    Pair<public>:lp_pair(int) = lp_pair(int){First := 3}\n");

	Cases.Add({ TEXT("an argument is added to an archetype written with type arguments"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Pair = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("lp_subject"), TEXT("Pair"));
			return Pair.IsValid() && Pair->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Second"), 5);
		},
		TEXT("an archetype is written with type arguments"),
		ParametricFixture, TEXT("lp_subject") });

	// One edit that is written into the text does not keep the file from being printed whole for another that is not.
	Cases.Add({ TEXT("a value is set and a function followed on its line is given a body of several lines"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelIntValue> Count = FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lr_subject"), TEXT("Count"));
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("lr_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Count.IsValid() && Count->SetValue(7) && Twice.IsValid() && Twice->SetBodyText(TEXT("Local := X + X\nLocal"));
		},
		TEXT("writing a text of several lines over what is followed on its line"),
		SharedLineFixture, TEXT("lr_subject") });

	return Cases;
}

static const TCHAR* ModuleMemberFixture =
	TEXT("# Top comment.\n")
	TEXT("lmm_module<public> := module:\n")
	TEXT("    lmm_limit<public>:int   =   5 # trailing\n")
	TEXT("    lmm_label<public>:string=\"a\"\n")
	TEXT("\n")
	TEXT("    lmm_twice<public>(X:int):int = X+X\n");

/** The text a save of the module writes for its one file; false, with a failure, when there is not exactly one. */
static bool RegenerateOnlyModuleFile(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, const TCHAR* ModuleName, FString& OutText)
{
	TMap<FString, FString> Texts;
	if (!Test.TestTrue(TEXT("The module's files regenerate"), Scope.GetCodeModel().Source().RegenerateModuleSourceTexts(PathOf(ModuleName), Texts))
		|| !Test.TestEqual(TEXT("One file holds the module's edits"), Texts.Num(), 1))
	{
		return false;
	}

	for (TPair<FString, FString>& Text : Texts)
	{
		OutText = MoveTemp(Text.Value);
	}
	return true;
}


static bool ApplyChanges(FAutomationTestBase& Test, const FString& Text, const TArray<FTextChange>& Changes, FString& OutText)
{
	OutText = Text;
	for (const FTextChange& Change : Changes)
	{
		const int32 First = Text.Find(Change.From, ESearchCase::CaseSensitive);
		if (First == INDEX_NONE || Text.Find(Change.From, ESearchCase::CaseSensitive, ESearchDir::FromStart, First + 1) != INDEX_NONE)
		{
			Test.AddError(FString::Printf(TEXT("The expected change of '%s' is not found exactly once in the fixture."), *Visible(Change.From)));
			return false;
		}

		const int32 Current = OutText.Find(Change.From, ESearchCase::CaseSensitive);
		if (Current == INDEX_NONE)
		{
			Test.AddError(FString::Printf(TEXT("The expected changes overlap at '%s'."), *Visible(Change.From)));
			return false;
		}

		OutText = OutText.Left(Current) + Change.To + OutText.RightChop(Current + Change.From.Len());
	}

	return true;
}

} // namespace UE::VerseCodeModel::Tests::RegenerateMinimal

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateLocalityTest, "System.VerseCodeModel.Regenerate.Locality", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateLocalityTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	for (const RegenerateMinimal::FLocalityCase& Case : RegenerateMinimal::MakeLocalityCases())
	{
		const FString Fixture = Case.Fixture;
		const FVerseCodeModelTestScope Scope(Fixture, TArray<FString>(), Case.Root, EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets, Case.NativeVersePaths);
		if (!Scope.ReportCompiled(*this))
		{
			continue;
		}

		FString Expected;
		if (!TestTrue(*FString::Printf(TEXT("'%s': the edit is made"), Case.Name), Case.Edit(Scope))
			|| !RegenerateMinimal::ApplyChanges(*this, Fixture, Case.Changes, Expected))
		{
			continue;
		}

		const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();

		FString Regenerated;
		if (!Scope.FindSubjectClass(*this, Case.SubjectName).IsValid() || !Scope.RegenerateSource(*this, Case.SubjectName, Regenerated))
		{
			continue;
		}

		TestEqual(*FString::Printf(TEXT("'%s': the file is not printed whole (%s)"), Case.Name, *FWriter::GetRegenerateStats().LastWholeFileReason),
			FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum);
		TestEqual(*FString::Printf(TEXT("'%s': the edits are written into the file's text"), Case.Name), FWriter::GetRegenerateStats().SplicedNum, StatsBefore.SplicedNum + 1);
		RegenerateMinimal::TestSameText(*this, FString::Printf(TEXT("'%s'"), Case.Name), Expected, Regenerated);

		const FWriter::FRegenerateStats StatsAfter = FWriter::GetRegenerateStats();
		const int32 ResultParseNum = StatsAfter.ResultParseNum - StatsBefore.ResultParseNum;

		FString RegeneratedAgain;
		if (Scope.RegenerateSource(*this, Case.SubjectName, RegeneratedAgain))
		{
			RegenerateMinimal::TestSameText(*this, FString::Printf(TEXT("'%s', regenerated again before any build"), Case.Name), Regenerated, RegeneratedAgain);
			TestEqual(*FString::Printf(TEXT("'%s', regenerated again: the text is not parsed a second time"), Case.Name), FWriter::GetRegenerateStats().ResultParseNum, StatsAfter.ResultParseNum);
			TestEqual(*FString::Printf(TEXT("'%s', regenerated again: a text that was parsed is found parsed"), Case.Name),
				FWriter::GetRegenerateStats().ResultParseCacheHitNum, StatsAfter.ResultParseCacheHitNum + ResultParseNum);
		}

		// What was written parses and compiles, and with the build's program and no further edit it is written back as it is.
		if (TestTrue(*FString::Printf(TEXT("'%s': what was written compiles:\n%s"), Case.Name, *Regenerated), Scope.RecompileWithTexts(Regenerated)))
		{
			FString AfterBuild;
			if (Scope.FindSubjectClass(*this, Case.SubjectName).IsValid() && Scope.RegenerateSource(*this, Case.SubjectName, AfterBuild))
			{
				RegenerateMinimal::TestSameText(*this, FString::Printf(TEXT("'%s', regenerated after the build"), Case.Name), Regenerated, AfterBuild);
			}
		}
	}

	for (const RegenerateMinimal::FRefusedCase& Case : RegenerateMinimal::MakeRefusedCases())
	{
		const FVerseCodeModelTestScope Scope(Case.Fixture, Case.Root);
		if (!Scope.ReportCompiled(*this) || !TestTrue(*FString::Printf(TEXT("'%s': the edit is made"), Case.Name), Case.Edit(Scope)))
		{
			continue;
		}

		const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();

		FString Regenerated;
		if (!Scope.FindSubjectClass(*this, Case.SubjectName).IsValid() || !Scope.RegenerateSource(*this, Case.SubjectName, Regenerated))
		{
			continue;
		}

		TestEqual(*FString::Printf(TEXT("'%s': the file is printed whole"), Case.Name), FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum + 1);
		TestEqual(*FString::Printf(TEXT("'%s': nothing is written into the file's text"), Case.Name), FWriter::GetRegenerateStats().SplicedNum, StatsBefore.SplicedNum);
		TestEqual(*FString::Printf(TEXT("'%s': the reason"), Case.Name), FWriter::GetRegenerateStats().LastWholeFileReason, FString(Case.Reason));
	}

	// The console variable off: an edit that would be written into the text has its file printed whole.
	{
		const FVerseCodeModelTestScope Scope(RegenerateMinimal::LocalityFixture);
		const TSharedPtr<FVerseCodeModelIntValue> Count = Scope.ReportCompiled(*this)
			? RegenerateMinimal::FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Count"))
			: nullptr;
		if (TestTrue(TEXT("Switched off: the edit is made"), Count.IsValid() && Count->SetValue(7)))
		{
			const FScopedRegenerateBySplicing WholeFile(false);
			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			FString Regenerated;
			if (Scope.RegenerateSource(*this, TEXT("lm_subject"), Regenerated))
			{
				TestEqual(TEXT("Switched off: the file is printed whole"), FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum + 1);
				TestEqual(TEXT("Switched off: nothing is written into the file's text"), FWriter::GetRegenerateStats().SplicedNum, StatsBefore.SplicedNum);
				TestEqual(TEXT("Switched off: the reason"), FWriter::GetRegenerateStats().LastWholeFileReason, FString(TEXT("splicing is switched off")));
				TestTrue(TEXT("Switched off: the value is written"), StripWhitespace(Regenerated).Contains(TEXT("varCount<public>:int=7")));
			}
		}
	}

	// A file whose only edits are to the members of a module, which no class anchors.
	{
		const FString Fixture = RegenerateMinimal::ModuleMemberFixture;
		const FVerseCodeModelTestScope Scope(Fixture);
		const TSharedPtr<FVerseCodeModelVerseModule> Module = Scope.ReportCompiled(*this)
			? Scope.GetMutableCodeModel().FindModule(RegenerateMinimal::PathOf(TEXT("lmm_module"))).Pin()
			: nullptr;
		const TSharedPtr<FVerseCodeModelIntValue> Limit = Module.IsValid() ? ResolveMutableValueAs<FVerseCodeModelIntValue>(Module->GetMutableField(TEXT("lmm_limit"))) : nullptr;
		const TSharedPtr<const FVerseCodeModelFunction> Twice = Module.IsValid() ? Module->GetFunction(TEXT("lmm_twice")).Pin() : nullptr;
		if (TestTrue(TEXT("A module member's value is set"), Limit.IsValid() && Limit->SetValue(-7).bOk)
			&& TestTrue(TEXT("A module's field is renamed"), Module->RenameField(TEXT("lmm_label"), TEXT("lmm_title")).bOk)
			&& TestTrue(TEXT("A module's function is renamed"), Twice.IsValid() && Module->RenameFunction(*Twice, TEXT("lmm_double")).bOk))
		{
			FString Expected;
			RegenerateMinimal::ApplyChanges(*this, Fixture,
				{ { TEXT("=   5 #"), TEXT("=   -7 #") }, { TEXT("lmm_label<public>"), TEXT("lmm_title<public>") }, { TEXT("lmm_twice<public>"), TEXT("lmm_double<public>") } },
				Expected);

			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			FString Regenerated;
			if (RegenerateMinimal::RegenerateOnlyModuleFile(*this, Scope, TEXT("lmm_module"), Regenerated))
			{
				TestEqual(*FString::Printf(TEXT("Module members: the file is not printed whole (%s)"), *FWriter::GetRegenerateStats().LastWholeFileReason),
					FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum);
				TestEqual(TEXT("Module members: the edits are written into the file's text"), FWriter::GetRegenerateStats().SplicedNum, StatsBefore.SplicedNum + 1);
				RegenerateMinimal::TestSameText(*this, TEXT("Module members"), Expected, Regenerated);

				FString RegeneratedAgain;
				if (RegenerateMinimal::RegenerateOnlyModuleFile(*this, Scope, TEXT("lmm_module"), RegeneratedAgain))
				{
					RegenerateMinimal::TestSameText(*this, TEXT("Module members, regenerated again before any build"), Regenerated, RegeneratedAgain);
				}

				TestTrue(*FString::Printf(TEXT("Module members: what was written compiles:\n%s"), *Regenerated), Scope.RecompileWithTexts(Regenerated));
			}
		}
	}

	// A module member replaced by another, as a class's is.
	{
		const FString Fixture = RegenerateMinimal::ModuleMemberFixture;
		const FVerseCodeModelTestScope Scope(Fixture);
		const TSharedPtr<FVerseCodeModelVerseModule> Module = Scope.ReportCompiled(*this)
			? Scope.GetMutableCodeModel().FindModule(RegenerateMinimal::PathOf(TEXT("lmm_module"))).Pin()
			: nullptr;
		const TSharedPtr<FVerseCodeModelField> Limit = Module.IsValid() ? Module->GetMutableField(TEXT("lmm_limit")).Pin() : nullptr;
		if (TestTrue(TEXT("A module member is retyped"), Limit.IsValid() && Limit->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("five")))))
		{
			FString Expected;
			RegenerateMinimal::ApplyChanges(*this, Fixture, { { TEXT("lmm_limit<public>:int   =   5 #"), TEXT("lmm_limit<public>:string   =   \"five\" #") } }, Expected);

			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			FString Regenerated;
			if (RegenerateMinimal::RegenerateOnlyModuleFile(*this, Scope, TEXT("lmm_module"), Regenerated))
			{
				TestEqual(*FString::Printf(TEXT("A retyped module member: the file is not printed whole (%s)"), *FWriter::GetRegenerateStats().LastWholeFileReason),
					FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum);
				RegenerateMinimal::TestSameText(*this, TEXT("A retyped module member"), Expected, Regenerated);
				TestTrue(TEXT("A retyped module member: the file compiles"), Scope.RecompileWithTexts(Regenerated));
			}
		}
	}

	// The only declaration of a file removed, with the blank line above it.
	{
		const FString Fixture =
			TEXT("using { /Verse.org/Simulation }\n")
			TEXT("\n")
			TEXT("lme_only<public>:int = 5\n");
		const FVerseCodeModelTestScope Scope(Fixture);
		const UE::Core::FVersePath PackagePath = GetVersePathParent(RegenerateMinimal::PathOf(TEXT("lme_only")));
		const TSharedPtr<FVerseCodeModelVerseModule> Package = Scope.ReportCompiled(*this) ? Scope.GetMutableCodeModel().FindModule(PackagePath).Pin() : nullptr;
		if (TestTrue(TEXT("The only member of a file is removed"), Package.IsValid() && Package->RemoveField(TEXT("lme_only")).bOk))
		{
			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			TMap<FString, FString> Texts;
			if (TestTrue(TEXT("The only member of a file removed: its file regenerates"), Scope.GetCodeModel().Source().RegenerateModuleSourceTexts(PackagePath, Texts))
				&& TestEqual(TEXT("The only member of a file removed: one file"), Texts.Num(), 1))
			{
				TestEqual(*FString::Printf(TEXT("The only member of a file removed: the file is not printed whole (%s)"), *FWriter::GetRegenerateStats().LastWholeFileReason),
					FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum);
				RegenerateMinimal::TestSameText(*this, TEXT("The only member of a file removed"), TEXT("using { /Verse.org/Simulation }\n"), Texts.CreateConstIterator()->Value);
			}
		}
	}

	// A declaration added under everything a file declares, as a member of the module the file is in without spelling it.
	{
		struct FTopLevelCase
		{
			const TCHAR* Name;

			const TCHAR* Text;

			/** Null when the declaration is refused, for Reason. */
			const TCHAR* Expected;

			const TCHAR* Reason = TEXT("");
		};

		const FTopLevelCase TopLevelCases[] =
		{
			{ TEXT("after a declaration and the comments under it"),
				TEXT("# Top.\nlt_first<public>:int = 1 # trailing\n\n# The end.\n"),
				TEXT("# Top.\nlt_first<public>:int = 1 # trailing\n\n# The end.\nlt_added<public>:int = 4\n") },
			{ TEXT("after a class, at the indentation of the file"),
				TEXT("lt_first := class:\n\tCount:int = 1\n"),
				TEXT("lt_first := class:\n\tCount:int = 1\nlt_added<public>:int = 4\n") },
			{ TEXT("with the line breaks of the file, which ends without one"),
				TEXT("using { /Verse.org/Simulation }\r\nlt_first:int = 1"),
				TEXT("using { /Verse.org/Simulation }\r\nlt_first:int = 1\r\nlt_added<public>:int = 4") },
			{ TEXT("in a file that declares nothing"),
				TEXT(""),
				TEXT("lt_added<public>:int = 4\n") },
			{ TEXT("after a declaration followed on its line"),
				TEXT("lt_first:int = 1; lt_second:int = 2\n"),
				nullptr, TEXT("the last declaration of a file to declare under is not written on lines of its own") },
		};

		for (const FTopLevelCase& Case : TopLevelCases)
		{
			const FSourceText Source{ FString(Case.Text) };
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Source.GetText());
			if (!TestTrue(*FString::Printf(TEXT("Declared under a file, %s: the text parses"), Case.Name), Root.IsSet()))
			{
				continue;
			}

			FSnippetSplicer Splicer(Source);
			FString Written;
			const bool bWritten = Splicer.AppendTopLevelDeclaration(**Root, TEXTVIEW("lt_added<public>:int = 4")) && Splicer.Apply(Written);
			if (Case.Expected == nullptr)
			{
				TestFalse(*FString::Printf(TEXT("Declared under a file, %s: refused"), Case.Name), bWritten);
				TestEqual(*FString::Printf(TEXT("Declared under a file, %s: the reason"), Case.Name), Splicer.GetFailureReason(), FString(Case.Reason));
			}
			else if (TestTrue(*FString::Printf(TEXT("Declared under a file, %s: written (%s)"), Case.Name, *Splicer.GetFailureReason()), bWritten))
			{
				RegenerateMinimal::TestSameText(*this, FString::Printf(TEXT("Declared under a file, %s"), Case.Name), Case.Expected, Written);
				TestTrue(*FString::Printf(TEXT("Declared under a file, %s: an added declaration is to be parsed"), Case.Name), Splicer.ChangesStructure());
				TestTrue(*FString::Printf(TEXT("Declared under a file, %s: what is written parses"), Case.Name), Private::ParseVerseText(Written).IsSet());
			}
		}
	}

	// The text edits make is parsed when one of them adds, removes or replaces something, and once for the same edits.
	{
		const FVerseCodeModelTestScope Scope(RegenerateMinimal::LocalityFixture);
		const TSharedPtr<FVerseCodeModelIntValue> Count = Scope.ReportCompiled(*this)
			? RegenerateMinimal::FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Count"))
			: nullptr;
		const TSharedPtr<FVerseCodeModelIntValue> Bare = RegenerateMinimal::FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lm_subject"), TEXT("Bare"));
		FString Regenerated;
		if (TestTrue(TEXT("Result parse: a value is set"), Count.IsValid() && Bare.IsValid() && Count->SetValue(7)))
		{
			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			Scope.RegenerateSource(*this, TEXT("lm_subject"), Regenerated);
			TestEqual(TEXT("Result parse: a literal respelled is not parsed"), FWriter::GetRegenerateStats().ResultParseNum, StatsBefore.ResultParseNum);
			TestEqual(TEXT("Result parse: nor found parsed"), FWriter::GetRegenerateStats().ResultParseCacheHitNum, StatsBefore.ResultParseCacheHitNum);
		}

		if (TestTrue(TEXT("Result parse: a declaration is given an initializer"), Bare.IsValid() && Bare->SetValue(4)))
		{
			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			Scope.RegenerateSource(*this, TEXT("lm_subject"), Regenerated);
			TestEqual(TEXT("Result parse: an initializer added is parsed"), FWriter::GetRegenerateStats().ResultParseNum, StatsBefore.ResultParseNum + 1);
			TestEqual(TEXT("Result parse: and was not parsed before"), FWriter::GetRegenerateStats().ResultParseCacheHitNum, StatsBefore.ResultParseCacheHitNum);

			Scope.RegenerateSource(*this, TEXT("lm_subject"), Regenerated);
			TestEqual(TEXT("Result parse: the same edits are not parsed again"), FWriter::GetRegenerateStats().ResultParseNum, StatsBefore.ResultParseNum + 1);
			TestEqual(TEXT("Result parse: their text is found parsed"), FWriter::GetRegenerateStats().ResultParseCacheHitNum, StatsBefore.ResultParseCacheHitNum + 1);
		}

		// Another edit makes another text.
		if (TestTrue(TEXT("Result parse: another value is set"), Count.IsValid() && Count->SetValue(8)))
		{
			const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
			Scope.RegenerateSource(*this, TEXT("lm_subject"), Regenerated);
			TestEqual(TEXT("Result parse: other edits are parsed"), FWriter::GetRegenerateStats().ResultParseNum, StatsBefore.ResultParseNum + 1);
			TestEqual(TEXT("Result parse: their text was not parsed before"), FWriter::GetRegenerateStats().ResultParseCacheHitNum, StatsBefore.ResultParseCacheHitNum);
		}
	}

	return !HasAnyErrors();
}

namespace UE::VerseCodeModel::Tests::RegenerateMinimal
{

/** ClassNum classes of FieldNum int fields and FunctionNum two-line functions each, as bm_class_0, bm_class_1 and so on. */
static FString MakeBenchmarkSource(int32 ClassNum, int32 FieldNum, int32 FunctionNum)
{
	FString Text;
	for (int32 ClassIndex = 0; ClassIndex < ClassNum; ++ClassIndex)
	{
		Text += FString::Printf(TEXT("# Class %d of the benchmark.\nbm_class_%d<public> := class:\n"), ClassIndex, ClassIndex);
		for (int32 FieldIndex = 0; FieldIndex < FieldNum; ++FieldIndex)
		{
			Text += FString::Printf(TEXT("    Field%d<public>:int = %d # Field %d.\n"), FieldIndex, FieldIndex + 1, FieldIndex);
		}
		for (int32 FunctionIndex = 0; FunctionIndex < FunctionNum; ++FunctionIndex)
		{
			Text += FString::Printf(TEXT("\n    Function%d<public>(X:int):int =\n        Local := X + %d\n        Local * 2\n"), FunctionIndex, FunctionIndex);
		}
		Text += TEXT("\n");
	}
	return Text;
}

static bool SetIntField(FVerseCodeModelClass& Class, int32 FieldIndex, int64 Value)
{
	const TSharedPtr<FVerseCodeModelIntValue> Field = ResolveMutableValueAs<FVerseCodeModelIntValue>(Class.GetMutableField(*FString::Printf(TEXT("Field%d"), FieldIndex)));
	return Field.IsValid() && Field->SetValue(Value);
}

struct FBenchmarkTimes
{
	/** The first regeneration by splicing, which checks the file's text against its syntax tree and keeps it. */
	double FirstSplicingMilliseconds = 0.0;

	double SplicingMilliseconds = 0.0;

	double WholeFileMilliseconds = 0.0;
};

/** The fastest of RunNum regenerations by each writer, after a first one timed apart. */
static FBenchmarkTimes TimeRegeneration(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, int32 RunNum)
{
	const UE::Core::FVersePath VersePath = FVerseCodeModelTestScope::MakeTestVersePath(ClassName);
	const auto Fastest = [&Test, &Scope, &VersePath, RunNum](bool bBySplicing, double& OutFirst)
	{
		const FScopedRegenerateBySplicing Writer(bBySplicing);
		double Best = TNumericLimits<double>::Max();
		for (int32 Run = 0; Run <= RunNum; ++Run)
		{
			FString Text;
			const double Start = FPlatformTime::Seconds();
			const bool bRegenerated = Scope.GetCodeModel().Source().RegenerateClassSourceText(VersePath, Text);
			const double Elapsed = (FPlatformTime::Seconds() - Start) * 1000.0;
			Test.TestTrue(TEXT("Regenerated"), bRegenerated);
			if (Run > 0)
			{
				Best = FMath::Min(Best, Elapsed);
			}
			else
			{
				OutFirst = Elapsed;
			}
		}
		return Best;
	};

	FBenchmarkTimes Times;
	double FirstWholeFileMilliseconds = 0.0;
	Times.SplicingMilliseconds = Fastest(true, Times.FirstSplicingMilliseconds);
	Times.WholeFileMilliseconds = Fastest(false, FirstWholeFileMilliseconds);
	return Times;
}

static void ReportBenchmark(FAutomationTestBase& Test, const TCHAR* Name, int32 SourceLen, const FBenchmarkTimes& Times)
{
	const FString Line = FString::Printf(TEXT("RegenerateBenchmark '%s' (%d characters): splicing %.3f ms (first %.3f ms), whole file %.3f ms, %.1fx."),
		Name, SourceLen, Times.SplicingMilliseconds, Times.FirstSplicingMilliseconds, Times.WholeFileMilliseconds,
		Times.SplicingMilliseconds > 0.0 ? Times.WholeFileMilliseconds / Times.SplicingMilliseconds : 0.0);
	UE_LOGF(LogVerseCodeModel, Display, "%ls", *Line);
	Test.AddInfo(Line);
}

} // namespace UE::VerseCodeModel::Tests::RegenerateMinimal

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateBenchmarkTest, "System.VerseCodeModel.Regenerate.Benchmark", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateBenchmarkTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	constexpr int32 RunNum = 5;

	// A small edit in a large file: one literal in one class of many.
	{
		const FString Source = RegenerateMinimal::MakeBenchmarkSource(/*ClassNum*/ 100, /*FieldNum*/ 20, /*FunctionNum*/ 5);
		const FVerseCodeModelTestScope Scope(Source);
		const TSharedPtr<FVerseCodeModelClass> Class = Scope.ReportCompiled(*this) ? Scope.FindSubjectClass(*this, TEXT("bm_class_50")) : nullptr;
		if (Class.IsValid() && TestTrue(TEXT("A field is set"), RegenerateMinimal::SetIntField(*Class, 10, 12345)))
		{
			RegenerateMinimal::ReportBenchmark(*this, TEXT("small edit in a large file"), Source.Len(), RegenerateMinimal::TimeRegeneration(*this, Scope, TEXT("bm_class_50"), RunNum));
		}
	}

	// Many edits in one file: every field of one large class.
	{
		constexpr int32 FieldNum = 500;
		const FString Source = RegenerateMinimal::MakeBenchmarkSource(/*ClassNum*/ 1, FieldNum, /*FunctionNum*/ 50);
		const FVerseCodeModelTestScope Scope(Source);
		const TSharedPtr<FVerseCodeModelClass> Class = Scope.ReportCompiled(*this) ? Scope.FindSubjectClass(*this, TEXT("bm_class_0")) : nullptr;
		if (Class.IsValid())
		{
			bool bAllSet = true;
			for (int32 FieldIndex = 0; FieldIndex < FieldNum; ++FieldIndex)
			{
				bAllSet &= RegenerateMinimal::SetIntField(*Class, FieldIndex, 100000 + FieldIndex);
			}
			TestTrue(TEXT("Every field is set"), bAllSet);
			RegenerateMinimal::ReportBenchmark(*this, TEXT("many edits in one file"), Source.Len(), RegenerateMinimal::TimeRegeneration(*this, Scope, TEXT("bm_class_0"), RunNum));
		}
	}

	// Several classes in one file: one literal in each of many classes, written together.
	{
		constexpr int32 ClassNum = 100;
		const FString Source = RegenerateMinimal::MakeBenchmarkSource(ClassNum, /*FieldNum*/ 20, /*FunctionNum*/ 5);
		const FVerseCodeModelTestScope Scope(Source);
		if (Scope.ReportCompiled(*this))
		{
			bool bAllSet = true;
			for (int32 ClassIndex = 0; ClassIndex < ClassNum; ++ClassIndex)
			{
				const TSharedPtr<FVerseCodeModelClass> Class = Scope.GetCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(FString::Printf(TEXT("bm_class_%d"), ClassIndex))).Pin();
				bAllSet &= Class.IsValid() && RegenerateMinimal::SetIntField(*Class, ClassIndex % 20, 100000 + ClassIndex);
			}
			TestTrue(TEXT("A field of every class is set"), bAllSet);
			RegenerateMinimal::ReportBenchmark(*this, TEXT("several classes in one file"), Source.Len(), RegenerateMinimal::TimeRegeneration(*this, Scope, TEXT("bm_class_0"), RunNum));
		}
	}

	return !HasAnyErrors();
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateSavedBeforeBuildTest, "System.VerseCodeModel.Regenerate.SavedBeforeBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateSavedBeforeBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	// The function is in another class than the field: the definition a splice edits is parsed again from the text,
	// and would show the operator.
	// The printer ends the function's first line with a space, which what is written into the text does not have.
	const FString Fixture =
		TEXT("lsb_subject<public> := class:\n")
		TEXT("    var Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("lsb_other<public> := class:\n")
		TEXT("    Twice<public>(X:int):int = \n")
		TEXT("        X * 2");
	const FVerseCodeModelTestScope Scope(Fixture);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("lsb_subject"));
	const TSharedPtr<FVerseCodeModelClass> Other = Scope.FindSubjectClass(*this, TEXT("lsb_other"));
	const TSharedPtr<FVerseCodeModelFunction> Twice = Other.IsValid() ? Other->GetMutableFunction(TEXT("Twice")).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelIntValue> Count = RegenerateMinimal::FindValue<FVerseCodeModelIntValue>(Scope, TEXT("lsb_subject"), TEXT("Count"));
	if (!TestTrue(TEXT("The class, its function and its field are found"), Twice.IsValid() && Count.IsValid()))
	{
		return false;
	}

	FString FirstSave;
	if (!TestTrue(TEXT("The body is replaced"), Twice->SetBodyText(TEXT("X - 2")))
		|| !Scope.RegenerateSource(*this, TEXT("lsb_other"), FirstSave)
		|| !TestEqual(TEXT("The first save changes the function alone"), FirstSave, Fixture.Replace(TEXT("X * 2"), TEXT("X - 2")))
		|| !TestTrue(TEXT("The first save is written"), Scope.GetMutableCodeModel().Source().SaveSourceText(Scope.GetMutableCodeModel().Source().GetClassSourceFilePath(Class->GetVersePath()), FirstSave)))
	{
		return false;
	}

	// The body back as it was built, and an edit of the kind spliced into the text, before any build.
	FString SecondSave;
	const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
	if (!TestTrue(TEXT("The body is put back"), Twice->SetBodyText(TEXT("X * 2")))
		|| !TestTrue(TEXT("The field is set"), Count->SetValue(5).bOk)
		|| !Scope.RegenerateSource(*this, TEXT("lsb_subject"), SecondSave))
	{
		return false;
	}

	const FWriter::FRegenerateStats StatsAfter = FWriter::GetRegenerateStats();
	AddInfo(StatsAfter.SplicedNum > StatsBefore.SplicedNum
		? FString::Printf(TEXT("The second save is spliced:\n%s"), *SecondSave)
		: FString::Printf(TEXT("The second save is printed whole (%s):\n%s"), *StatsAfter.LastWholeFileReason, *SecondSave));
	TestFalse(TEXT("The second save does not keep the body put back"), SecondSave.Contains(TEXT("X - 2")));
	TestTrue(TEXT("The second save has the body as built"), SecondSave.Contains(TEXT("X * 2")));
	TestTrue(TEXT("The second save has the field's value"), StripWhitespace(SecondSave).Contains(TEXT("varCount<public>:int=5")));
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// The file of a folder's module, on the editor's program: the file goes once a save leaves nothing declared in it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateModuleOwnFileTest, "System.VerseCodeModel.Regenerate.ModuleOwnFile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateModuleOwnFileTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	const FScopedRegenerateBySplicing Splicing(true);

	// Gives the folder the tests' files go to, which the module's own file has to be in before the build that reads it.
	const FVerseCodeModelEditorTestFile Folder(TEXT("vcm_mof_folder"), TEXT("vcm_mof_folder<public> := class {}\n"));
	if (!Folder.ReportCompiled(*this))
	{
		return false;
	}

	const FString Fixture =
		TEXT("# The module's own.\n")
		TEXT("vcm_mof_first<public>:int = 1\n")
		TEXT("vcm_mof_second<public>:int = 2 # trailing\n");
	const FString OwnFilePath = FPaths::Combine(FPaths::GetPath(Folder.GetFilePath()), GetVersePathLeaf(Folder.GetModulePath()) + TEXT(".verse"));
	if (!TestTrue(TEXT("The module's own file is written"), FFileHelper::SaveStringToFile(Fixture, *OwnFilePath) && IAssetRegistry::GetChecked().VerseCreated(OwnFilePath)))
	{
		return false;
	}

	// Its build takes in the module's own file.
	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_mof_host"), TEXT("vcm_mof_host<public> := class {}\n"));
	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!Host.ReportCompiled(*this) || !TestNotNull(TEXT("The editor has a code model"), Subsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = Folder.GetModulePath();
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	if (!TestTrue(TEXT("The module has the members of its own file"), Module.IsValid() && Module->GetField(TEXT("vcm_mof_first")).IsValid() && Module->GetField(TEXT("vcm_mof_second")).IsValid()))
	{
		IFileManager::Get().Delete(*OwnFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
		IAssetRegistry::GetChecked().VerseDeleted(OwnFilePath);
		return false;
	}

	if (TestTrue(TEXT("Every member of the file is removed"), Module->RemoveField(TEXT("vcm_mof_first")).bOk && Module->RemoveField(TEXT("vcm_mof_second")).bOk))
	{
		const FWriter::FRegenerateStats StatsBefore = FWriter::GetRegenerateStats();
		TestTrue(TEXT("Every member removed: the module saves"), CodeModel.Save(ModulePath));
		TestEqual(*FString::Printf(TEXT("Every member removed: the file is not printed whole (%s)"), *FWriter::GetRegenerateStats().LastWholeFileReason),
			FWriter::GetRegenerateStats().WholeFileNum, StatsBefore.WholeFileNum);
		TestEqual(TEXT("Every member removed: the removals are written into the file's text"), FWriter::GetRegenerateStats().SplicedNum, StatsBefore.SplicedNum + 1);
		TestFalse(TEXT("Every member removed: the file, left declaring nothing, is gone"), FPaths::FileExists(OwnFilePath));
	}
	CodeModel.DiscardEdits();

	// Before the build the host file's clean-up runs: the save deletes the file and tells the asset registry nothing.
	IAssetRegistry::GetChecked().VerseDeleted(OwnFilePath);

	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
