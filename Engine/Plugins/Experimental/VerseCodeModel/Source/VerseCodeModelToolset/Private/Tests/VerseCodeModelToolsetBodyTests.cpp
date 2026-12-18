// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

namespace UE::VerseCodeModel::Toolset::BodyTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

/** Bodies of each form, the definitions and names they read, and classes they may or may not construct. */
const TCHAR* BodySnippet = TEXT(R"(
	vbd_other<public> := module:
	    vbd_sealed<public> := class<internal>:
	        Value<public>:int = 2

	vbd_open<public> := class<concrete>:
	    Value<public>:int = 1
	    Hidden<private>:int = 4

	vbd_subject<public> := class:
	    Limit<public>:int = 3
	    Run<public>():int =
	        X:int = Limit
	        Y := X + 1
	        Y
	    Twice<public>(N:int):int = N * 2
	    block:
	        Z := 1
)");

const FVerseCodeModelExprInfo* FindRow(const TArray<FVerseCodeModelExprInfo>& Rows, const TCHAR* Path)
{
	return Rows.FindByPredicate([Path](const FVerseCodeModelExprInfo& Row) { return Row.Path == Path; });
}

} // namespace UE::VerseCodeModel::Toolset::BodyTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBodyDetailsTest, "System.VerseCodeModelToolset.BodyDetails", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBodyDetailsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::BodyTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(BodySnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vbd_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Subject]()
	{
		const TArray<FVerseCodeModelExprInfo> Run = UVerseCodeModelTools::GetFunctionBody(Subject, TEXT("Run"));
		if (TestTrue(TEXT("The body is listed"), Run.Num() > 3))
		{
			TestTrue(TEXT("A body of lines"), Run[0].Kind == EVerseCodeModelNodeKind::Block && Run[0].Name == TEXT("Lines"));
			TestEqual(TEXT("An unedited node is written as the source spells it"), Run[0].VerseText, Run[0].SourceText);
			TestTrue(TEXT("And has no original of its own"), Run[0].OriginalText.IsEmpty());
		}
		const FVerseCodeModelExprInfo* X = FindRow(Run, TEXT("Run.0"));
		TestTrue(TEXT("A definition's declared type"), X != nullptr && X->Kind == EVerseCodeModelNodeKind::Definition && X->DeclaredTypeText == TEXT("int"));
		const FVerseCodeModelExprInfo* Y = FindRow(Run, TEXT("Run.1"));
		TestTrue(TEXT("None for `Y := ...`"), Y != nullptr && Y->DeclaredTypeText.IsEmpty());
		const FVerseCodeModelExprInfo* Limit = Run.FindByPredicate([](const FVerseCodeModelExprInfo& Row) { return Row.Kind == EVerseCodeModelNodeKind::Identifier && Row.Name == TEXT("Limit"); });
		TestTrue(TEXT("An identifier resolved to a data definition"), Limit != nullptr && Limit->ReferentKind == EVerseCodeModelReferentKind::Data);

		const TArray<FVerseCodeModelExprInfo> Twice = UVerseCodeModelTools::GetFunctionBody(Subject, TEXT("Twice"));
		TestTrue(TEXT("An inline body"), Twice.Num() > 0 && Twice[0].Name == TEXT("Inline"));

		// After an edit: the text a save writes, and the node as it was.
		UVerseCodeModelTools::ReplaceExpr(Subject, TEXT("Run.1.Value"), TEXT("X + 2"));
		const TArray<FVerseCodeModelExprInfo> Edited = UVerseCodeModelTools::GetFunctionBody(Subject, TEXT("Run"));
		const FVerseCodeModelExprInfo* EditedY = FindRow(Edited, TEXT("Run.1"));
		TestTrue(TEXT("The edited statement is written with the new value"), EditedY != nullptr && RemoveWhitespace(EditedY->VerseText) == TEXT("Y:=X+2"));
		const FVerseCodeModelExprInfo* WithOriginal = Edited.FindByPredicate([](const FVerseCodeModelExprInfo& Row) { return RemoveWhitespace(Row.OriginalText).Contains(TEXT("X+1")); });
		TestNotNull(TEXT("The node changed keeps what it was"), WithOriginal);

		UVerseCodeModelTools::InsertStatement(Subject, TEXT("Run"), 0, TEXT("let:\n    W := 1"));
		const TArray<FVerseCodeModelExprInfo> WithLet = UVerseCodeModelTools::GetFunctionBody(Subject, TEXT("Run"));
		TestTrue(TEXT("A let block"), WithLet.ContainsByPredicate([](const FVerseCodeModelExprInfo& Row) { return Row.Kind == EVerseCodeModelNodeKind::Block && Row.Name == TEXT("Let"); }));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBodyChecksTest, "System.VerseCodeModelToolset.BodyChecks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBodyChecksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::BodyTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(BodySnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vbd_subject"));
	const FString Open = Scope.Path(TEXT("vbd_open"));
	const FString Sealed = Scope.Path(TEXT("vbd_other/vbd_sealed"));
	const FString Errors = CaptureRaisedErrors([this, &Subject, &Open, &Sealed]()
	{
		TestTrue(TEXT("A function body reads a public member"), UVerseCodeModelTools::CanBodyRead(Subject, TEXT("Run"), Open + TEXT("/Value")).bAllowed);
		const FVerseCodeModelCheckResult Hidden = UVerseCodeModelTools::CanBodyRead(Subject, TEXT("Run"), Open + TEXT("/Hidden"));
		TestTrue(*FString::Printf(TEXT("Not another class's private one: %s"), *Hidden.Reason), !Hidden.bAllowed && !Hidden.Reason.IsEmpty());
		TestTrue(TEXT("A block clause reads its class's member"), UVerseCodeModelTools::CanBodyRead(Subject, TEXT("block[0]"), Subject + TEXT("/Limit")).bAllowed);

		TestTrue(TEXT("A body constructs an open class"), UVerseCodeModelTools::CanBodyConstruct(Subject, TEXT("Twice"), Open).bAllowed);
		const FVerseCodeModelCheckResult SealedCheck = UVerseCodeModelTools::CanBodyConstruct(Subject, TEXT("Twice"), Sealed);
		TestTrue(*FString::Printf(TEXT("Not class<internal> of another module: %s"), *SealedCheck.Reason), !SealedCheck.bAllowed && !SealedCheck.Reason.IsEmpty());
	});
	TestEqual(TEXT("No check raised for a refusal"), Errors, FString());

	const FString Unknown = CaptureRaisedErrors([&Subject, &Open]()
	{
		UVerseCodeModelTools::CanBodyRead(Subject, TEXT("Missing"), Open);
		UVerseCodeModelTools::CanBodyConstruct(Subject, TEXT("Run"), Open + TEXT("_nowhere"));
	});
	TestTrue(TEXT("A body that is not there raises"), Unknown.Contains(TEXT("'Missing' names nothing")));
	TestTrue(TEXT("A type that names nothing raises"), Unknown.Contains(TEXT("_nowhere")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
