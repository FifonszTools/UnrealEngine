// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// A named constant as an initializer: which definition it names, what else it may name, and naming another.

namespace UE::VerseCodeModel::NamedConstantTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const ConstantSnippet = TEXT(R"(
	nc_limit<public>:float = 3.5

	nc_other_limit<public>:float = 7.0

	nc_count<public>:int = 4

	nc_constants<public> := module:
	    FarLimit<public>:float = 9.0

	nc_subject<public> := class:
	    Limit<public>:float = nc_limit
	    Scaled<public>:float = nc_limit * 2.0
	    Count<public>:int = nc_count
)");

static FVerseCodeModelTestScope MakeScope()
{
	return FVerseCodeModelTestScope::MakeWithNativePaths(ConstantSnippet, { TEXT("/Verse.org/Verse") });
}

static UE::Core::FVersePath MakePath(const TCHAR* RelativePath)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath);
}

static TSharedPtr<FVerseCodeModelExpressionValue> FindExpressionValue(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelExpressionValue> Value = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class.GetMutableField(FieldName));
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds an expression value"), FieldName), Value.Get());
	return Value;
}

} // namespace UE::VerseCodeModel::NamedConstantTests

/** The definition a named constant names, and the constants a field of a type may name instead. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedConstantCandidatesTest, "System.VerseCodeModel.NamedConstant.Candidates", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedConstantCandidatesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::NamedConstantTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("nc_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelExpressionValue> Limit = FindExpressionValue(*this, *Class, TEXT("Limit")))
	{
		TestEqual(TEXT("A named constant says what it names"), Limit->GetNamedDefinitionVersePath(), MakePath(TEXT("nc_limit")));
	}
	if (const TSharedPtr<FVerseCodeModelExpressionValue> Scaled = FindExpressionValue(*this, *Class, TEXT("Scaled")))
	{
		TestFalse(TEXT("Arithmetic over one names none"), Scaled->GetNamedDefinitionVersePath().IsValid());
	}

	TArray<UE::Core::FVersePath> Floats;
	CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Float(), Class->GetVersePath(), Floats);
	TArray<FString> Listed;
	for (const UE::Core::FVersePath& Float : Floats)
	{
		Listed.Add(Float.ToString());
	}
	AddInfo(FString::Printf(TEXT("Float constants: %s"), *FString::Join(Listed, TEXT(", "))));
	TestTrue(TEXT("The float constants are listed"), Floats.Contains(MakePath(TEXT("nc_limit"))) && Floats.Contains(MakePath(TEXT("nc_other_limit"))));
	TestTrue(TEXT("One of another module too"), Floats.Contains(MakePath(TEXT("nc_constants/FarLimit"))));
	TestTrue(TEXT("And the native ones the class may read"), Floats.Contains(MakeVersePath(TEXT("/Verse.org/Verse/Inf"))));
	TestFalse(TEXT("Not an int constant"), Floats.Contains(MakePath(TEXT("nc_count"))));
	TestFalse(TEXT("Not a field of a class"), Floats.Contains(MakePath(TEXT("nc_subject/Limit"))));

	TArray<UE::Core::FVersePath> Ints;
	CodeModel.Query().GatherConstantCandidates(FVerseCodeModelType::Int(), Class->GetVersePath(), Ints);
	TestTrue(TEXT("The int constant is listed for an int"), Ints.Contains(MakePath(TEXT("nc_count"))));
	TestFalse(TEXT("And no float one"), Ints.Contains(MakePath(TEXT("nc_limit"))));

	return true;
}

/** Naming another constant: checked, written through the writer's reachability rules, compiled, read back. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedConstantNameTest, "System.VerseCodeModel.NamedConstant.Name", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedConstantNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::NamedConstantTests;

	struct FCase
	{
		const TCHAR* Constant;
		const TCHAR* Spelled;
	};
	const FCase Cases[] = {
		{ TEXT("nc_other_limit"), TEXT("Limit<public>:float=nc_other_limit") },
		{ TEXT("nc_constants/FarLimit"), TEXT("Limit<public>:float=nc_constants.FarLimit") },
	};

	for (const FCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope = MakeScope();
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("nc_subject"));
		const TSharedPtr<FVerseCodeModelExpressionValue> Limit = Class.IsValid() ? FindExpressionValue(*this, *Class, TEXT("Limit")) : nullptr;
		if (!Limit.IsValid())
		{
			return false;
		}

		const UE::Core::FVersePath Target = MakePath(Case.Constant);
		TestFalse(TEXT("An int constant is refused for a float"), Limit->CanNameDefinition(MakePath(TEXT("nc_count"))).bOk);
		TestFalse(TEXT("So is a field of a class"), Limit->CanNameDefinition(MakePath(TEXT("nc_subject/Count"))).bOk);
		TestFalse(TEXT("Nothing changed"), Limit->IsModified());

		if (!TestTrue(*FString::Printf(TEXT("%s is named"), Case.Constant), Limit->NameDefinition(Target).bOk))
		{
			continue;
		}
		TestEqual(TEXT("The value says so"), Limit->GetNamedDefinitionVersePath(), Target);
		TestTrue(TEXT("And is modified"), Limit->IsModified());

		FString Source;
		if (Scope.RegenerateSource(*this, TEXT("nc_subject"), Source))
		{
			TestTrue(*FString::Printf(TEXT("The source spells '%s'"), Case.Spelled), StripWhitespace(Source).Contains(Case.Spelled, ESearchCase::CaseSensitive));
			if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
			{
				const TSharedPtr<FVerseCodeModelExpressionValue> Reread = FindExpressionValue(*this, *Class, TEXT("Limit"));
				TestTrue(TEXT("Read back naming it"), Reread.IsValid() && Reread->GetNamedDefinitionVersePath() == Target && !Reread->IsModified());
			}
		}
	}

	return true;
}

/** ParseValue takes the simple name of a constant the class reaches, and still refuses a word that names none. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelNamedConstantParseTest, "System.VerseCodeModel.NamedConstant.Parse", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelNamedConstantParseTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::NamedConstantTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("nc_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelValue> Named = CodeModel.Text().ParseValue(TEXT("nc_other_limit"), FVerseCodeModelType::Float(), Class->GetVersePath());
	TestTrue(TEXT("A constant's name parses as an expression"), Named.IsValid() && Named->IsA<FVerseCodeModelExpressionValue>());
	TestNull(TEXT("Not under another type"), CodeModel.Text().ParseValue(TEXT("nc_other_limit"), FVerseCodeModelType::Int(), Class->GetVersePath()).Get());
	TestNull(TEXT("Nor a word that names nothing"), CodeModel.Text().ParseValue(TEXT("seven"), FVerseCodeModelType::Float(), Class->GetVersePath()).Get());

	if (const TSharedPtr<FVerseCodeModelField> Count = Class->GetMutableField(TEXT("Count")).Pin())
	{
		const TSharedPtr<FVerseCodeModelValue> Literal = CodeModel.Text().ParseValue(TEXT("5"), FVerseCodeModelType::Int(), Class->GetVersePath());
		TestTrue(TEXT("A constant can be replaced by a literal"), Literal.IsValid() && Count->ChangeType(Literal.ToSharedRef()));
		FString Source;
		if (Scope.RegenerateSource(*this, TEXT("nc_subject"), Source))
		{
			TestTrue(TEXT("Which the source spells"), StripWhitespace(Source).Contains(TEXT("Count<public>:int=5")));
			TestTrue(TEXT("And compiles"), Scope.RecompileWithTexts(Source));
		}
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
