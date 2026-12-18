// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelExprTextTestsPrivate
{

using UE::VerseCodeModel::Tests::StripWhitespace;

static FString ArgumentNames(const FVerseCodeModelArchetypeExpr& Archetype)
{
	TArray<FString> Names;
	for (int32 Index = 0; Index < Archetype.GetArgumentNum(); ++Index)
	{
		Names.Add(Archetype.GetArgumentName(Index).ToString());
	}
	return FString::Join(Names, TEXT(","));
}

} // namespace VerseCodeModelExprTextTestsPrivate

// -----------------------------------------------------------------------------------------------------
// Text to tree with no function to ask: one expression is its own node, several statements a block, and
// text the parser refuses or that spells nothing is no tree.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelParseExprTextTest, "System.VerseCodeModel.Body.ParseExprText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelParseExprTextTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelExprTextTestsPrivate;

	const TSharedPtr<FVerseCodeModelExpr> Call = FVerseCodeModelExpr::ParseExprText(TEXT("Guild.Make_guild_quest()"));
	if (const FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Call.Get()))
	{
		TestNull(TEXT("A parsed node is detached"), Invocation->GetParentNode());
		TestEqual(TEXT("The call's text"), StripWhitespace(Invocation->ToVerseText()), FString(TEXT("Guild.Make_guild_quest()")));
	}
	else
	{
		AddError(TEXT("A call does not parse as an invocation"));
	}

	const TSharedPtr<FVerseCodeModelExpr> Several = FVerseCodeModelExpr::ParseExprText(TEXT("Count := 1\nreturn Count"));
	if (const FVerseCodeModelBlockExpr* Block = CastNode<FVerseCodeModelBlockExpr>(Several.Get()))
	{
		TestEqual(TEXT("Two statements in one block"), Block->GetStatements().Num(), 2);
	}
	else
	{
		AddError(TEXT("Two statements do not parse as a block"));
	}

	TArray<TSharedRef<FVerseCodeModelExpr>> Statements;
	if (TestTrue(TEXT("Statements parse"), FVerseCodeModelExpr::ParseStatementsText(TEXT("Count := 1\nreturn Count"), Statements))
		&& TestEqual(TEXT("Each statement is its own tree"), Statements.Num(), 2))
	{
		TestTrue(TEXT("The first is a definition"), Statements[0]->IsA<FVerseCodeModelDefinitionExpr>());
		TestTrue(TEXT("The second is a return"), Statements[1]->IsA<FVerseCodeModelReturnExpr>());
		TestNull(TEXT("A statement is detached"), Statements[0]->GetParentNode());
	}

	Statements.Reset();
	TestFalse(TEXT("Text that does not parse is refused"), FVerseCodeModelExpr::ParseStatementsText(TEXT("E.Count >"), Statements));
	TestEqual(TEXT("And gives no statement"), Statements.Num(), 0);
	TestFalse(TEXT("Text that does not parse gives no expression"), FVerseCodeModelExpr::ParseExprText(TEXT("E.Count >")).IsValid());
	TestFalse(TEXT("Empty text gives no expression"), FVerseCodeModelExpr::ParseExprText(FString()).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An archetype argument is respelled in place: its value and position stay, and a name that is taken,
// is not an identifier, or names no argument is refused with nothing changed.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelSetArgumentNameTest, "System.VerseCodeModel.Body.SetArgumentName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelSetArgumentNameTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelExprTextTestsPrivate;

	const TSharedPtr<FVerseCodeModelArchetypeExpr> Archetype = CastNode<FVerseCodeModelArchetypeExpr>(
		FVerseCodeModelExpr::ParseExprText(TEXT("quest_step{Name := \"Find key\", Count := 3}")));
	if (!TestTrue(TEXT("The text parses as an archetype of two arguments"), Archetype.IsValid() && Archetype->GetArgumentNum() == 2))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelExpr> NameValue = Archetype->GetArgumentValue(0).Pin();

	TestFalse(TEXT("A name already taken"), Archetype->SetArgumentName(TEXT("Name"), TEXT("Count")));
	TestFalse(TEXT("A name with a space"), Archetype->SetArgumentName(TEXT("Name"), TEXT("Step Name")));
	TestFalse(TEXT("A name starting with a digit"), Archetype->SetArgumentName(TEXT("Name"), TEXT("1st")));
	TestFalse(TEXT("An argument the archetype does not have"), Archetype->SetArgumentName(TEXT("Reward"), TEXT("Gold")));
	TestEqual(TEXT("The refusals changed nothing"), ArgumentNames(*Archetype), FString(TEXT("Name,Count")));
	TestFalse(TEXT("And left the archetype unmodified"), Archetype->IsModified());

	TestTrue(TEXT("The name it already has"), Archetype->SetArgumentName(TEXT("Name"), TEXT("Name")));
	TestFalse(TEXT("Is no edit"), Archetype->IsModified());

	TestTrue(TEXT("Renames an argument"), Archetype->SetArgumentName(TEXT("Name"), TEXT("Title")));
	TestEqual(TEXT("In place"), ArgumentNames(*Archetype), FString(TEXT("Title,Count")));
	TestTrue(TEXT("Keeping its value"), Archetype->GetArgumentValue(0).Pin() == NameValue);
	TestTrue(TEXT("The old name finds nothing"), !Archetype->FindArgument(TEXT("Name")).IsValid());
	TestTrue(TEXT("The archetype is modified"), Archetype->IsModified());
	TestEqual(TEXT("And spells the new name"), StripWhitespace(Archetype->ToVerseText()), FString(TEXT("quest_step{Title:=\"Findkey\",Count:=3}")));

	TestTrue(TEXT("Names differing by case are different names"), Archetype->SetArgumentName(TEXT("Count"), TEXT("count")));
	TestEqual(TEXT("So a change of case is a rename"), Archetype->GetArgumentName(1).ToString(), FString(TEXT("count")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
