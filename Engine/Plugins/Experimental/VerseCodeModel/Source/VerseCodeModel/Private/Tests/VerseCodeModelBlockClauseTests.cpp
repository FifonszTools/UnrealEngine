// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Guid.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests::BlockClause
{
	static const TCHAR* FixtureText = TEXT(
		"bc_subject<public> := class:\n"
		"    var Step1<public>:int = 0\n"
		"    var Step2<public>:int = 0\n"
		"\n"
		"    block:\n"
		"        set Step1 = 10\n"
		"\n"
		"    var Step3<public>:int = 0\n"
		"\n"
		"    block:\n"
		"        set Step2 = Step1 + 5  # Can access earlier fields\n"
		"        set Step3 = Step2 * 2\n"
		"\n"
		"bc_other<public> := class:\n"
		"    Value<public>:int = 1\n");

	/** Whether Text spells each of Parts, whitespace apart, each after the one before. */
	static bool ContainsInOrder(const FString& Text, const TArray<FString>& Parts)
	{
		const FString Stripped = StripWhitespace(Text);
		int32 From = 0;
		for (const FString& Part : Parts)
		{
			const int32 Found = Stripped.Find(StripWhitespace(Part), ESearchCase::CaseSensitive, ESearchDir::FromStart, From);
			if (Found == INDEX_NONE)
			{
				return false;
			}
			From = Found + StripWhitespace(Part).Len();
		}
		return true;
	}

	/** The fixture's body as the source orders it: fields and block clauses interleaved. */
	static TArray<FString> SourceOrder()
	{
		return {
			TEXT("bc_subject<public> := class:"),
			TEXT("var Step1<public>:int = 0"),
			TEXT("var Step2<public>:int = 0"),
			TEXT("block:"),
			TEXT("set Step1 = 10"),
			TEXT("var Step3<public>:int = 0"),
			TEXT("block:"),
			TEXT("set Step2 = Step1 + 5"),
			TEXT("# Can access earlier fields"),
			TEXT("set Step3 = Step2 * 2"),
			TEXT("bc_other<public> := class:"),
			TEXT("Value<public>:int = 1") };
	}

	/** A second file for a scope, which a build then replaces with the file of a class added to one of its own. */
	static const TCHAR* FillerFileText = TEXT(
		"bc_filler<public> := class:\n"
		"    Unused<public>:int = 0\n");

	/** The body texts of a class's block clauses, in order, whitespace taken out. */
	static TArray<FString> BodyTexts(const FVerseCodeModelClass& Class)
	{
		TArray<FString> Texts;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
		{
			Texts.Add(StripWhitespace(BlockClause->GetBodyText()));
		}
		return Texts;
	}

	static TArray<const FVerseCodeModelBlockClause*> Nodes(const FVerseCodeModelClass& Class)
	{
		TArray<const FVerseCodeModelBlockClause*> Result;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
		{
			Result.Add(&BlockClause.Get());
		}
		return Result;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseRegenerateStableTest, "System.VerseCodeModel.BlockClause.RegenerateStable", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseRegenerateStableTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClause::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bc_subject"));
	FString First;
	if (!Subject.IsValid() || !Scope.RegenerateSource(*this, TEXT("bc_subject"), First))
	{
		return false;
	}

	TestFalse(TEXT("A class nobody edited is not modified"), Subject->IsModified());
	TestTrue(TEXT("The regenerated file keeps both block clauses where the source has them, the comment included, and the other class"),
		BlockClause::ContainsInOrder(First, BlockClause::SourceOrder()));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(First)))
	{
		return false;
	}

	TestTrue(TEXT("The same class node is back after the build"), Scope.FindSubjectClass(*this, TEXT("bc_subject")) == Subject);
	TestFalse(TEXT("Nothing is left modified after the build"), Subject->IsModified());

	FString Second;
	if (!Scope.RegenerateSource(*this, TEXT("bc_subject"), Second))
	{
		return false;
	}

	TestEqual(TEXT("A second regeneration changes nothing"), Second, First);
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class gives its own block clauses in the order they run, each with its body, and a build re-reads them into the
// same nodes.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseReadTest, "System.VerseCodeModel.BlockClause.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClause::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bc_subject"));
	const TSharedPtr<FVerseCodeModelClass> Other = Scope.FindSubjectClass(*this, TEXT("bc_other"));
	if (!Subject.IsValid() || !Other.IsValid())
	{
		return false;
	}

	const TArray<TSharedRef<const FVerseCodeModelBlockClause>> BlockClauses = Subject->GetBlockClauses();
	if (!TestEqual(TEXT("The class has its two block clauses"), BlockClauses.Num(), 2))
	{
		return false;
	}

	TestTrue(TEXT("A class with no block clause has none"), Other->GetBlockClauses().IsEmpty());
	TestEqual(TEXT("The first block clause's body"), StripWhitespace(BlockClauses[0]->GetBodyText()), FString(TEXT("setStep1=10")));
	TestTrue(TEXT("The second block clause's body, both statements in order"),
		BlockClause::ContainsInOrder(BlockClauses[1]->GetBodyText(), { TEXT("set Step2 = Step1 + 5"), TEXT("set Step3 = Step2 * 2") }));
	TestEqual(TEXT("The first is at position 0"), BlockClauses[0]->GetIndex(), 0);
	TestEqual(TEXT("The second is at position 1"), BlockClauses[1]->GetIndex(), 1);
	TestTrue(TEXT("A block clause the source has is kept by a save"), BlockClauses[0]->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	TestFalse(TEXT("A block clause nobody edited is not modified"), BlockClauses[0]->IsModified() || BlockClauses[1]->IsModified());
	TestTrue(TEXT("A block clause's parent is its class"), BlockClauses[1]->GetParentNode() == Subject.Get());
	TestTrue(TEXT("A block clause is a BlockClause node"), BlockClauses[1]->GetNodeKind() == EVerseCodeModelNodeKind::BlockClause);

	TArray<const FVerseCodeModelNode*> Children;
	Subject->GetChildNodes(Children);
	TestTrue(TEXT("The class lists its block clauses among its children, after its members"),
		Children.Num() == 5 && Children[3] == &BlockClauses[0].Get() && Children[4] == &BlockClauses[1].Get());

	const TOptional<FVerseCodeModelNodePath> Path = BlockClauses[1]->GetNodePath();
	if (TestTrue(TEXT("A block clause has a node path"), Path.IsSet()))
	{
		TestEqual(TEXT("Its path names its position among the block clauses"), Path->ToString(), FString(TEXT("block[1]")));
		const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(Subject->GetVersePath(), TEXT("block[1]"));
		TestTrue(TEXT("The path's text resolves back to the block clause"), Parsed.IsSet() && Subject->FindDescendant(*Parsed) == &BlockClauses[1].Get());
		const TOptional<FVerseCodeModelNodePath> Beyond = FVerseCodeModelNodePath::Parse(Subject->GetVersePath(), TEXT("block[2]"));
		TestTrue(TEXT("A position past the last block clause names nothing"), Beyond.IsSet() && Subject->FindDescendant(*Beyond) == nullptr);
	}

	const TSharedPtr<const FVerseCodeModelBlockExpr> Body = BlockClauses[1]->GetBody().Pin();
	if (TestNotNull(TEXT("A block clause's body reads as a tree"), Body.Get()))
	{
		TestEqual(TEXT("The tree has the body's two statements"), Body->GetStatements().Num(), 2);
		TestTrue(TEXT("The tree's parent is the block clause"), Body->GetParentNode() == &BlockClauses[1].Get());
		const FVerseCodeModelBodyOwner* Owner = FVerseCodeModelBodyOwner::FindBodyOwner(*Body->GetStatements()[0].Pin());
		TestTrue(TEXT("The owner of a statement's body is its block clause"), Owner == &BlockClauses[1].Get() && &Owner->GetBodyOwnerNode() == &BlockClauses[1].Get());
		TestNull(TEXT("A node in no body has no body owner"), FVerseCodeModelBodyOwner::FindBodyOwner(*Subject));
		const TSharedPtr<const FVerseCodeModelExpr> Statement = Body->GetStatements()[1].Pin();
		const TOptional<FVerseCodeModelNodePath> StatementPath = Statement.IsValid() ? Statement->GetNodePath() : TOptional<FVerseCodeModelNodePath>();
		if (TestTrue(TEXT("A statement of a block clause has a node path"), StatementPath.IsSet()))
		{
			TestEqual(TEXT("The statement's path goes through its block clause"), StatementPath->ToString(), FString(TEXT("block[1].1")));
			const TOptional<FVerseCodeModelNodePath> Parsed = FVerseCodeModelNodePath::Parse(Subject->GetVersePath(), TEXT("block[1].1"));
			TestTrue(TEXT("The statement's path text resolves back to it"), Parsed.IsSet() && Subject->FindDescendant(*Parsed) == Statement.Get());
		}

		const TArray<const FVerseCodeModelIdentifierExpr*> Identifiers = Body->FindAll<FVerseCodeModelIdentifierExpr>([](const FVerseCodeModelIdentifierExpr& Identifier)
		{
			return Identifier.GetName() == TEXT("Step1");
		});
		TestTrue(TEXT("A name in a block clause resolves to the field it reads"),
			Identifiers.Num() == 1 && Identifiers[0]->GetReferentVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bc_subject/Step1")));
	}

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClause::Nodes(*Subject);
	const TArray<FString> TextsBefore = BlockClause::BodyTexts(*Subject);
	if (!TestTrue(TEXT("The unchanged source builds again"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("A build re-reads the block clauses into the same nodes"), BlockClause::Nodes(*Subject) == NodesBefore);
	TestTrue(TEXT("With the same bodies"), BlockClause::BodyTexts(*Subject) == TextsBefore);
	TestTrue(TEXT("And a body tree again"), BlockClauses[0]->GetBody().IsValid());
	TestFalse(TEXT("Nothing is modified after the build"), Subject->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class exported and imported at a new path keeps its block clauses, in order, and its source compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseImportNewClassTest, "System.VerseCodeModel.BlockClause.ImportNewClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseImportNewClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClause::FixtureText, { BlockClause::FillerFileText });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bc_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString Exported = CodeModel.Text().ExportClassText(Subject->GetVersePath());
	TestTrue(TEXT("The exported class spells both block clauses"), BlockClause::ContainsInOrder(Exported, { TEXT("block:"), TEXT("set Step1 = 10"), TEXT("block:"), TEXT("set Step3 = Step2 * 2") }));

	const FString NewName = TEXT("bc_copy_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath NewVersePath = FVerseCodeModelTestScope::MakeTestVersePath(NewName);
	if (!TestTrue(TEXT("The exported class imports at a new path"), CodeModel.Text().ImportClassText(Exported, NewVersePath).bOk))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Copy = CodeModel.FindClass(NewVersePath).Pin();
	if (!TestNotNull(TEXT("The new class is open"), Copy.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The imported class has the same block clauses in the same order"), BlockClause::BodyTexts(*Copy) == BlockClause::BodyTexts(*Subject));
	TestEqual(TEXT("And the three fields"), Copy->GetFields().Num(), 3);
	for (const TSharedRef<const FVerseCodeModelBlockClause>& Imported : Copy->GetBlockClauses())
	{
		TestTrue(TEXT("An imported block clause is the next save's to write"), Imported->GetWriteIntent() == EVerseCodeModelWriteIntent::Insert);
	}

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClause::Nodes(*Copy);
	FString NewSource;
	if (!TestTrue(TEXT("The new class's source regenerates"), CodeModel.Source().RegenerateClassSourceText(NewVersePath, NewSource)))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("The new class's file:\n%s"), *NewSource));
	TestTrue(TEXT("The new class's file writes its block clauses after its members, in order"), BlockClause::ContainsInOrder(NewSource, {
		NewName + TEXT("<public> := class:"),
		TEXT("var Step1<public>:int = 0"),
		TEXT("var Step2<public>:int = 0"),
		TEXT("var Step3<public>:int = 0"),
		TEXT("block:"),
		TEXT("set Step1 = 10"),
		TEXT("block:"),
		TEXT("set Step2 = Step1 + 5"),
		TEXT("set Step3 = Step2 * 2") }));

	FString SubjectSource;
	if (!Scope.RegenerateSource(*this, TEXT("bc_subject"), SubjectSource)
		|| !TestTrue(TEXT("The new class's file compiles beside the first"), Scope.RecompileWithTexts(SubjectSource, { NewSource })))
	{
		return false;
	}

	TestTrue(TEXT("The new class survives the build"), CodeModel.FindClass(NewVersePath).Pin() == Copy);
	TestTrue(TEXT("Its block clauses are the same nodes after the build"), BlockClause::Nodes(*Copy) == NodesBefore);
	TestTrue(TEXT("With the same bodies as the class they were copied from"), BlockClause::BodyTexts(*Copy) == BlockClause::BodyTexts(*Subject));
	TestFalse(TEXT("Nothing of the new class is left modified"), Copy->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Members imported from a class declaration bring its block clauses, after the ones the class has.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseImportMergeTest, "System.VerseCodeModel.BlockClause.ImportMerge", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseImportMergeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bc_merge_src<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"
		"    var B<public>:int = 0\n"
		"    block:\n"
		"        set B = A + 1\n"
		"\n"
		"bc_merge_dst<public> := class:\n"
		"    var Own<public>:int = 0\n"
		"    block:\n"
		"        set Own = 7\n"
		"\n"
		"bc_merge_contract<public> := interface:\n"
		"    Label<public>:string = \"unnamed\"\n"
		"\n"
		"bc_merge_record<public> := struct:\n"
		"    Size<public>:int = 0\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("bc_merge_src"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("bc_merge_dst"));
	const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("bc_merge_contract"));
	const TSharedPtr<FVerseCodeModelClass> Record = Scope.FindSubjectClass(*this, TEXT("bc_merge_record"));
	if (!Source.IsValid() || !Target.IsValid() || !Contract.IsValid() || !Record.IsValid())
	{
		return false;
	}

	const FString Copied = CodeModel.Text().ExportClassText(Source->GetVersePath());

	TestFalse(TEXT("An interface cannot take a class with block clauses"), Contract->CanImportMembersVerseText(Copied).bOk);
	TestTrue(TEXT("Nothing of it is imported into the interface"), !Contract->ImportMembersVerseText(Copied).bOk && Contract->GetFields().Num() == 1 && !Contract->IsModified());
	TestFalse(TEXT("A struct cannot take a class with block clauses"), Record->CanImportMembersVerseText(Copied).bOk);
	TestTrue(TEXT("Nothing of it is imported into the struct"), !Record->ImportMembersVerseText(Copied).bOk && !Record->IsModified());

	const TSharedRef<const FVerseCodeModelBlockClause> Own = Target->GetBlockClauses()[0];
	TestTrue(TEXT("A class can take a class with block clauses"), Target->CanImportMembersVerseText(Copied).bOk);
	TestEqual(TEXT("Both fields are imported"), ImportMembersCountingFields(*Target, Copied), 2);

	TestEqual(TEXT("The import adds two block clauses"), Target->GetBlockClauses().Num(), 3);
	if (!TestTrue(TEXT("The unchanged source builds again"), Scope.Recompile()))
	{
		return false;
	}

	TestTrue(TEXT("A build without a save puts the block clauses back as the source has them"),
		Target->GetBlockClauses().Num() == 1 && &Target->GetBlockClauses()[0].Get() == &Own.Get() && !Target->IsModified());

	TestEqual(TEXT("Both fields are imported again"), ImportMembersCountingFields(*Target, Copied), 2);
	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}

	TestTrue(TEXT("A failed build keeps the imported block clauses"), Target->GetBlockClauses().Num() == 3 && Target->IsModified());
	if (!TestTrue(TEXT("The source builds again"), Scope.Recompile()))
	{
		return false;
	}

	TestEqual(TEXT("Both fields are imported once more"), ImportMembersCountingFields(*Target, Copied), 2);

	const TArray<FString> Expected = { TEXT("setOwn=7"), TEXT("setA=1"), TEXT("setB=A+1") };
	TestTrue(TEXT("The imported block clauses come after the one the class has, in the text's order"), BlockClause::BodyTexts(*Target) == Expected);
	TestTrue(TEXT("The class's own block clause is the same node, still kept"), &Target->GetBlockClauses()[0].Get() == &Own.Get() && !Own->IsModified());
	TestTrue(TEXT("The class is modified by the import"), Target->IsModified());

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClause::Nodes(*Target);
	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bc_merge_dst"), Regenerated))
	{
		return false;
	}

	AddInfo(FString::Printf(TEXT("After the merge:\n%s"), *Regenerated));
	TestTrue(TEXT("The file keeps the class's block clause in place and writes the imported ones at the end of its body, in order"), BlockClause::ContainsInOrder(Regenerated, {
		TEXT("bc_merge_dst<public> := class:"),
		TEXT("var Own<public>:int = 0"),
		TEXT("block:"),
		TEXT("set Own = 7"),
		TEXT("var A<public>:int = 0"),
		TEXT("var B<public>:int = 0"),
		TEXT("block:"),
		TEXT("set A = 1"),
		TEXT("block:"),
		TEXT("set B = A + 1"),
		TEXT("bc_merge_contract<public> := interface:") }));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same block clause nodes are back after the build"), BlockClause::Nodes(*Target) == NodesBefore);
	TestTrue(TEXT("In the same order"), BlockClause::BodyTexts(*Target) == Expected);
	TestFalse(TEXT("Nothing is left modified"), Target->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A declaration printed from the model alone prints the block clauses after the members, in order.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseDeclarationTextTest, "System.VerseCodeModel.BlockClause.DeclarationText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseDeclarationTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(BlockClause::FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bc_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TArray<FString> MembersThenBlocks = {
		TEXT("var Step1<public>:int = 0"),
		TEXT("var Step2<public>:int = 0"),
		TEXT("var Step3<public>:int = 0"),
		TEXT("block:"),
		TEXT("set Step1 = 10"),
		TEXT("block:"),
		TEXT("set Step2 = Step1 + 5"),
		TEXT("set Step3 = Step2 * 2") };

	FString Declaration;
	if (TestTrue(TEXT("The class's declaration text builds"), CodeModel.Text().BuildClassDeclarationText(Subject->GetVersePath(), Declaration)))
	{
		TestTrue(TEXT("The declaration text prints the block clauses after the members, in order"), BlockClause::ContainsInOrder(Declaration, MembersThenBlocks));
		TestFalse(TEXT("And nothing of the other class"), Declaration.Contains(TEXT("bc_other")));
	}
	TestFalse(TEXT("Printing the declaration is not an edit"), Subject->IsModified());

	const FString GeneratedName = TEXT("bc_generated_") + FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower();
	const UE::Core::FVersePath GeneratedVersePath = FVerseCodeModelTestScope::MakeTestVersePath(GeneratedName);
	if (!TestTrue(TEXT("A generated class is declared"), CodeModel.AddGeneratedClass(GeneratedVersePath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(GeneratedVersePath).Pin();
	if (!TestNotNull(TEXT("The generated class is open"), Generated.Get()))
	{
		return false;
	}

	TestEqual(TEXT("The generated class takes the fields of the class"), ImportMembersCountingFields(*Generated, CodeModel.Text().ExportClassText(Subject->GetVersePath())), 3);
	TestEqual(TEXT("And its block clauses"), Generated->GetBlockClauses().Num(), 2);

	const FString GeneratedExport = CodeModel.Text().ExportClassText(GeneratedVersePath);
	TestTrue(TEXT("A generated class's export prints its block clauses after its members, in order"), BlockClause::ContainsInOrder(GeneratedExport, MembersThenBlocks));

	FString GeneratedDeclaration;
	if (TestTrue(TEXT("The generated class's declaration text builds"), CodeModel.Text().BuildClassDeclarationText(GeneratedVersePath, GeneratedDeclaration)))
	{
		TestTrue(TEXT("A generated class's declaration text prints its block clauses after its members, in order"), BlockClause::ContainsInOrder(GeneratedDeclaration, MembersThenBlocks));
	}

	TestTrue(TEXT("A class text with an empty block clause imports"), Generated->CanImportMembersVerseText(TEXT("src<public> := class:\n    block {}\n")).bOk);
	Generated->ImportMembersVerseText(TEXT("src<public> := class:\n    block {}\n"));
	if (TestEqual(TEXT("The empty block clause is taken, after the others"), Generated->GetBlockClauses().Num(), 3))
	{
		TestTrue(TEXT("With an empty body"), Generated->GetBlockClauses()[2]->GetBodyText().IsEmpty());
		TestTrue(TEXT("An empty block clause prints as an empty block"), StripWhitespace(CodeModel.Text().ExportClassText(GeneratedVersePath)).EndsWith(TEXT("block{}")));
	}

	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// A class rename respells the class's name inside block clauses, its own and another class's.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseRenameClassTest, "System.VerseCodeModel.BlockClause.RenameClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseRenameClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bc_seed<public> := class:\n"
		"    Value<public>:int = 3\n"
		"    var Twin<public>:?bc_seed = false\n"
		"    block:\n"
		"        Local:?bc_seed = false\n"
		"        set Twin = Local\n"
		"\n"
		"bc_user<public> := class:\n"
		"    var Total<public>:int = 0\n"
		"    block:\n"
		"        Seed := bc_seed{}\n"
		"        set Total = Seed.Value\n"
		"    block:\n"
		"        set Total = Total + 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Seed = Scope.FindSubjectClass(*this, TEXT("bc_seed"));
	const TSharedPtr<FVerseCodeModelClass> User = Scope.FindSubjectClass(*this, TEXT("bc_user"));
	if (!Seed.IsValid() || !User.IsValid())
	{
		return false;
	}

	const TArray<const FVerseCodeModelBlockClause*> UserNodes = BlockClause::Nodes(*User);
	const TArray<const FVerseCodeModelBlockClause*> SeedNodes = BlockClause::Nodes(*Seed);
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("bc_source"));
	if (!TestEqual(TEXT("The rename answers the new path"), CodeModel.RenameClass(Seed->GetVersePath(), TEXT("bc_source")), NewPath))
	{
		return false;
	}

	TestTrue(TEXT("Another class's block clause spells the new name"), BlockClause::BodyTexts(*User)[0] == TEXT("Seed:=bc_source{}setTotal=Seed.Value"));
	TestTrue(TEXT("A block clause that never named the class is left as it was"), BlockClause::BodyTexts(*User)[1] == TEXT("setTotal=Total+1"));
	TestTrue(TEXT("The class's own block clause spells the new name"), BlockClause::BodyTexts(*Seed)[0] == TEXT("Local:?bc_source=falsesetTwin=Local"));
	TestTrue(TEXT("The respelled block clauses are still the source's, kept"), User->GetBlockClauses()[0]->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep && !User->GetBlockClauses()[0]->IsModified());
	if (const TSharedPtr<const FVerseCodeModelBlockExpr> Body = User->GetBlockClauses()[0]->GetBody().Pin())
	{
		const TArray<const FVerseCodeModelArchetypeExpr*> Archetypes = Body->FindAll<FVerseCodeModelArchetypeExpr>();
		TestTrue(TEXT("The block clause's archetype keeps its type resolved, under the new path"), Archetypes.Num() == 1 && Archetypes[0]->GetTypeVersePath() == NewPath && Archetypes[0]->GetTypeText() == TEXT("bc_source"));
		TestFalse(TEXT("The respelling is not an edit of the body"), Body->IsModified());
	}
	TestTrue(TEXT("The class whose block clause was respelled is modified"), User->IsModified());

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("bc_source"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(TEXT("The file respells the name in the other class's block clause"), Stripped.Contains(TEXT("Seed:=bc_source{}")));
	TestTrue(TEXT("The file respells the name in the class's own block clause"), Stripped.Contains(TEXT("Local:?bc_source=false")));
	TestFalse(TEXT("Nothing spells the old name"), Stripped.Contains(TEXT("bc_seed")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestTrue(TEXT("The renamed class survives the build at its new path"), CodeModel.FindClass(NewPath).Pin() == Seed);
	TestTrue(TEXT("The other class's block clauses are the same nodes"), BlockClause::Nodes(*User) == UserNodes);
	TestTrue(TEXT("The renamed class's block clauses are the same nodes"), BlockClause::Nodes(*Seed) == SeedNodes);
	TestFalse(TEXT("Neither class is left modified"), Seed->IsModified() || User->IsModified());
	return !HasAnyErrors();
}

// -----------------------------------------------------------------------------------------------------
// Adding and removing a field or a function leaves the block clauses where they are.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelBlockClauseMemberEditsTest, "System.VerseCodeModel.BlockClause.MemberEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelBlockClauseMemberEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"bc_edit<public> := class:\n"
		"    var Step1<public>:int = 0\n"
		"    Spare<public>:int = 0\n"
		"\n"
		"    block:\n"
		"        set Step1 = 10\n"
		"\n"
		"    var Step3<public>:int = 0\n"
		"    Helper<public>():int=\n"
		"        Step3\n"
		"\n"
		"    block:\n"
		"        set Step3 = Step1 * 2\n"
		"\n"
		"bc_edit_other<public> := class:\n"
		"    Value<public>:int = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("bc_edit"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TArray<const FVerseCodeModelBlockClause*> NodesBefore = BlockClause::Nodes(*Subject);
	const TArray<FString> TextsBefore = BlockClause::BodyTexts(*Subject);

	TestTrue(TEXT("A field is added"), Subject->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(4))).IsValid());
	TestTrue(TEXT("A function is added"), Subject->ImportFunctionVerseText(TEXT("Extra<public>():int = 2")).IsValid());
	TestTrue(TEXT("A field is removed"), Subject->RemoveField(TEXT("Spare")).bOk);
	TestTrue(TEXT("A function is removed"), Subject->RemoveFunction(TEXT("Helper")).bOk);
	TestTrue(TEXT("The member edits leave the block clause list as it was"), BlockClause::Nodes(*Subject) == NodesBefore && BlockClause::BodyTexts(*Subject) == TextsBefore);
	TestFalse(TEXT("And no block clause modified"), Subject->GetBlockClauses()[0]->IsModified() || Subject->GetBlockClauses()[1]->IsModified());

	FString Regenerated;
	if (!Scope.RegenerateSource(*this, TEXT("bc_edit"), Regenerated))
	{
		return false;
	}

	TestTrue(TEXT("The file keeps both block clauses where they were among the members that stay, and writes the added members after them"), BlockClause::ContainsInOrder(Regenerated, {
		TEXT("bc_edit<public> := class:"),
		TEXT("var Step1<public>:int = 0"),
		TEXT("block:"),
		TEXT("set Step1 = 10"),
		TEXT("var Step3<public>:int = 0"),
		TEXT("block:"),
		TEXT("set Step3 = Step1 * 2"),
		TEXT("Added<public>:int = 4"),
		TEXT("Extra<public>():int = 2"),
		TEXT("bc_edit_other<public> := class:") }));
	TestFalse(TEXT("The removed members are gone from the file"), Regenerated.Contains(TEXT("Spare")) || Regenerated.Contains(TEXT("Helper")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Regenerated)))
	{
		return false;
	}

	TestTrue(TEXT("The same block clause nodes are back after the build, in the same order"), BlockClause::Nodes(*Subject) == NodesBefore && BlockClause::BodyTexts(*Subject) == TextsBefore);
	TestFalse(TEXT("Nothing is left modified"), Subject->IsModified());
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
