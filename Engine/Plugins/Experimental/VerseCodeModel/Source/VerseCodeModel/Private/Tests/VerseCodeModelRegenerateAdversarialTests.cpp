// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Math/UnrealMathUtility.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelScopedRegenerateBySplicing.h"
#include "VerseCodeModelTestScope.h"
#include "Write/VerseCodeModelSourceText.h"
#include "Write/VerseCodeModelWrite.h"
#include "Write/VerseCodeModelWriteSplice.h"

#include "uLang/Syntax/VstNode.h"

// Each case states the text an edit is expected to give as the fixture with one span replaced, and compares it whole.

namespace UE::VerseCodeModel::Tests::RegenerateAdversarial
{
static FString Visible(const FString& Text)
{
	return Text.Replace(TEXT("\r"), TEXT("\\r")).Replace(TEXT("\t"), TEXT("\\t")).Replace(TEXT("\n"), TEXT("\\n\n"));
}

static bool TestSameText(FAutomationTestBase& Test, const FString& What, const FString& Expected, const FString& Actual)
{
	if (Expected == Actual)
	{
		return true;
	}

	Test.AddError(FString::Printf(TEXT("%s: the text differs from the expected one.\nExpected:\n%s\nGot:\n%s"), *What, *Visible(Expected), *Visible(Actual)));
	return false;
}

struct FTextChange
{
	FString From;

	FString To;
};

struct FCase
{
	const TCHAR* Name;

	FString Fixture;

	/** Edits the model the scope holds; false when an edit was refused. */
	TFunction<bool(const FVerseCodeModelTestScope& Scope)> Edit;

	/** Every span of the fixture the regeneration is expected to change, each found once in it. */
	TArray<FTextChange> Changes;

	/** False for an edit the model takes although what it spells does not compile: only the text is compared. */
	bool bCompiles = true;

	const TCHAR* SubjectName = TEXT("av_subject");

	EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User;

	/** Verse paths of native definitions the fixture reaches without spelling them: see FVerseCodeModelTestScope. */
	TArray<FString> NativeVersePaths;
};

static UE::Core::FVersePath PathOf(const TCHAR* RelativePath, EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, Root);
}

static TSharedPtr<FVerseCodeModelClass> FindClass(const FVerseCodeModelTestScope& Scope, const TCHAR* Name, EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User)
{
	return Scope.GetCodeModel().FindClass(PathOf(Name, Root)).Pin();
}

static TSharedPtr<FVerseCodeModelField> FindField(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, ClassName);
	return Class.IsValid() ? Class->GetMutableField(FieldName).Pin() : nullptr;
}

template <typename ValueType>
static TSharedPtr<ValueType> FindValue(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, ClassName);
	return Class.IsValid() ? ResolveMutableValueAs<ValueType>(Class->GetMutableField(FieldName)) : nullptr;
}

static bool SetInt(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, const TCHAR* FieldName, int64 NewValue)
{
	const TSharedPtr<FVerseCodeModelIntValue> Value = FindValue<FVerseCodeModelIntValue>(Scope, ClassName, FieldName);
	return Value.IsValid() && Value->SetValue(NewValue);
}

/** Text with every change made in it; false, with the change reported, for one not found exactly once. */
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

/** Spliced, the expected text, stable before a build, compiles, stable after it. */
static void RunCases(FAutomationTestBase& Test, const TArray<FCase>& Cases)
{
	const FScopedRegenerateBySplicing Splicing(true);

	for (const FCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope(Case.Fixture, TArray<FString>(), Case.Root, EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets, Case.NativeVersePaths);
		const UE::Core::FVersePath SubjectPath = PathOf(Case.SubjectName, Case.Root);
		if (!Test.TestTrue(*FString::Printf(TEXT("'%s': the fixture compiles:\n%s"), Case.Name, *Visible(Case.Fixture)), Scope.IsValid()))
		{
			continue;
		}

		FString Expected;
		if (!Test.TestTrue(*FString::Printf(TEXT("'%s': the edit is made"), Case.Name), Case.Edit(Scope))
			|| !ApplyChanges(Test, Case.Fixture, Case.Changes, Expected))
		{
			continue;
		}

		const int32 WholeFileNumBefore = FWriter::GetRegenerateStats().WholeFileNum;

		// A class is regenerated once it is open, which finding it makes it.
		Scope.GetCodeModel().FindClass(SubjectPath);

		FString Regenerated;
		if (!Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, Regenerated))
		{
			Test.AddError(FString::Printf(TEXT("'%s': not regenerated"), Case.Name));
			continue;
		}

		Test.TestEqual(*FString::Printf(TEXT("'%s': the file is not printed whole (%s)"), Case.Name, *FWriter::GetRegenerateStats().LastWholeFileReason),
			FWriter::GetRegenerateStats().WholeFileNum, WholeFileNumBefore);
		if (!TestSameText(Test, FString::Printf(TEXT("'%s'"), Case.Name), Expected, Regenerated))
		{
			// What the writer this one replaces makes of the same edit tells a defect of the splicing from one of the model.
			const FScopedRegenerateBySplicing WholeFile(false);
			FString Printed;
			if (Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, Printed))
			{
				Test.AddInfo(FString::Printf(TEXT("'%s': the whole-file writer writes:\n%s"), Case.Name, *Visible(Printed)));
				UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: '%ls': the whole-file writer writes: %ls", Case.Name, *Printed.Replace(TEXT("\n"), TEXT("\\n")));
			}
		}

		FString RegeneratedAgain;
		if (Test.TestTrue(*FString::Printf(TEXT("'%s' regenerates again before any build"), Case.Name), Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, RegeneratedAgain)))
		{
			TestSameText(Test, FString::Printf(TEXT("'%s', regenerated again before any build"), Case.Name), Regenerated, RegeneratedAgain);
		}

		if (Case.bCompiles
			&& Test.TestTrue(*FString::Printf(TEXT("'%s': what was written compiles:\n%s"), Case.Name, *Visible(Regenerated)), Scope.RecompileWithTexts(Regenerated)))
		{
			FString AfterBuild;
			Scope.GetCodeModel().FindClass(SubjectPath);
			if (Test.TestTrue(*FString::Printf(TEXT("'%s' regenerates after the build"), Case.Name), Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, AfterBuild)))
			{
				TestSameText(Test, FString::Printf(TEXT("'%s', regenerated after the build"), Case.Name), Regenerated, AfterBuild);
			}
		}
	}
}

/** The first identifier spelled Name. */
static const Verse::Vst::Node* FindIdentifier(const Verse::Vst::Node& Node, const TCHAR* Name)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Identifier
		&& Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()).Equals(Name, ESearchCase::CaseSensitive))
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindIdentifier(*Child, Name))
		{
			return Found;
		}
	}

	return nullptr;
}

/** The definition that declares Name: the outermost one whose first leaf is that identifier. */
static const Verse::Vst::Node* FindDefinition(const Verse::Vst::Node& Root, const TCHAR* Name)
{
	const Verse::Vst::Node* Node = FindIdentifier(Root, Name);
	const Verse::Vst::Node* Definition = nullptr;
	while (Node != nullptr && Node->GetParent() != nullptr && &*Node->GetParent()->GetChildren()[0] == Node)
	{
		Node = Node->GetParent();
		if (Node->GetElementType() == Verse::Vst::NodeType::Definition)
		{
			Definition = Node;
		}
	}

	return Definition;
}

/**
 * What a tree means, whatever way it is laid out: the kind and tag of every node, the keyword of those that have one,
 * the spelling of every name, literal and operator, the attributes and specifiers, and for a list of several items
 * whether commas separate them or semicolons and line breaks, which do not mean the same between parentheses.
 * Replaced, where it is met, is written as Replacement.
 */
static void AppendMeaning(const Verse::Vst::Node& InNode, FString& Out, const Verse::Vst::Node* Replaced = nullptr, const Verse::Vst::Node* Replacement = nullptr)
{
	const Verse::Vst::Node& Node = &InNode == Replaced ? *Replacement : InNode;
	if (Node.GetElementType() == Verse::Vst::NodeType::Comment)
	{
		return;
	}

	Out += FString::Printf(TEXT("(%s:%d"), UTF8_TO_TCHAR(reinterpret_cast<const ANSICHAR*>(Node.GetElementName())), static_cast<int32>(Node.GetTag<uint8>()));

	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::Identifier:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::IntLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::IntLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::FloatLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::FloatLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::StringLiteral:
		Out += TEXT(" \"") + Private::ToFString(Node.As<Verse::Vst::StringLiteral>().GetSourceText()) + TEXT("\"");
		break;

	case Verse::Vst::NodeType::PathLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::PathLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::Operator:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::Operator>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::CharLiteral:
		Out += FString::Printf(TEXT(" char %u"), static_cast<uint32>(Node.As<Verse::Vst::CharLiteral>()._Value));
		break;

	case Verse::Vst::NodeType::Mutation:
		Out += FString::Printf(TEXT(" keyword %d%s"), static_cast<int32>(Node.As<Verse::Vst::Mutation>()._Keyword), Node.As<Verse::Vst::Mutation>()._bLive ? TEXT(" live") : TEXT(""));
		break;

	case Verse::Vst::NodeType::Control:
		Out += FString::Printf(TEXT(" keyword %d"), static_cast<int32>(Node.As<Verse::Vst::Control>()._Keyword));
		break;

	case Verse::Vst::NodeType::Clause:
	{
		// Between braces, as the items of an array or of an archetype, the two mean the same.
		const Verse::Vst::Node* Parent = InNode.GetParent();
		const bool bIsOfMacro = Parent != nullptr && Parent->GetElementType() == Verse::Vst::NodeType::Macro;
		if (Node.GetChildCount() >= 2 && !bIsOfMacro)
		{
			Out += Node.As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::NoSemicolonOrNewline ? TEXT(" commas") : TEXT(" lines");
		}
		break;
	}

	case Verse::Vst::NodeType::Parens:
		if (Node.GetChildCount() >= 2)
		{
			Out += Node.As<Verse::Vst::Parens>().GetForm() == Verse::Vst::Clause::EForm::NoSemicolonOrNewline ? TEXT(" commas") : TEXT(" lines");
		}
		break;

	default:
		break;
	}

	if (Node.GetAux().IsValid() && Node.GetAux()->GetChildCount() > 0)
	{
		Out += TEXT(" <");
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetAux()->GetChildren())
		{
			AppendMeaning(*Child, Out);
		}
		Out += TEXT(">");
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		AppendMeaning(*Child, Out, Replaced, Replacement);
	}

	Out += TEXT(")");
}

static FString GetMeaning(const Verse::Vst::Node& Node, const Verse::Vst::Node* Replaced = nullptr, const Verse::Vst::Node* Replacement = nullptr)
{
	FString Meaning;
	AppendMeaning(Node, Meaning, Replaced, Replacement);
	return Meaning;
}

static const Verse::Vst::Node* FindFirstNode(const Verse::Vst::Node& Node, Verse::Vst::NodeType Type)
{
	if (Node.GetElementType() == Type)
	{
		return &Node;
	}

	if (Node.GetAux().IsValid())
	{
		if (const Verse::Vst::Node* Found = FindFirstNode(*Node.GetAux(), Type))
		{
			return Found;
		}
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindFirstNode(*Child, Type))
		{
			return Found;
		}
	}

	return nullptr;
}


static TSharedPtr<FVerseCodeModelFunction> FindFunction(const FVerseCodeModelTestScope& Scope, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, TEXT("av_subject"));
	return Class.IsValid() ? Class->GetMutableFunction(FunctionName).Pin() : nullptr;
}

static bool SetBody(const FVerseCodeModelTestScope& Scope, const TCHAR* FunctionName, const TCHAR* BodyText)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, FunctionName);
	return Function.IsValid() && Function->SetBodyText(BodyText);
}

/** The first macro whose keyword is spelled Keyword: `class`, `array`. */
static const Verse::Vst::Node* FindMacro(const Verse::Vst::Node& Node, const TCHAR* Keyword)
{
	if (Node.GetElementType() == Verse::Vst::NodeType::Macro && Node.GetChildCount() > 0
		&& Node.GetChildren()[0]->GetElementType() == Verse::Vst::NodeType::Identifier
		&& Private::ToFString(Node.GetChildren()[0]->As<Verse::Vst::Identifier>().GetSourceText()).Equals(Keyword, ESearchCase::CaseSensitive))
	{
		return &Node;
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindMacro(*Child, Keyword))
		{
			return Found;
		}
	}

	return nullptr;
}

/** A text on one line: its lines trimmed and joined. */
static FString OnOneLine(const FString& Text)
{
	TArray<FString> Lines;
	Text.Replace(TEXT("\r"), TEXT("")).ParseIntoArray(Lines, TEXT("\n"), /*InCullEmpty*/ true);
	for (FString& Line : Lines)
	{
		Line.TrimStartAndEndInline();
	}

	return FString::Join(Lines, TEXT(" | "));
}

enum class ELayout : uint8
{
	Indented,
	SemicolonAtLineEnds,
	TwoOnALine,
	AllOnOneLine,
	BlockCommentsAround,
	BlankLinesAndCommentLines,
	NestedByTwoSpaces,
	Num
};

static const TCHAR* LexToString(ELayout Layout)
{
	switch (Layout)
	{
	case ELayout::Indented: return TEXT("indented");
	case ELayout::SemicolonAtLineEnds: return TEXT("a semicolon at the end of each line");
	case ELayout::TwoOnALine: return TEXT("two statements on a line");
	case ELayout::AllOnOneLine: return TEXT("all statements on one line");
	case ELayout::BlockCommentsAround: return TEXT("block comments around each statement");
	case ELayout::BlankLinesAndCommentLines: return TEXT("blank lines and comment lines between statements");
	case ELayout::NestedByTwoSpaces: return TEXT("in a module, indented by two spaces");
	default: return TEXT("?");
	}
}

static FString IndentLines(const FString& Statement, const FString& Indent)
{
	return Indent + Statement.Replace(TEXT("\n"), *(TEXT("\n") + Indent));
}

/** The lines of one statement of a body written in Layout, the comments the layout gives it included; for the layouts that write each on lines of its own. */
static FString WriteStatement(ELayout Layout, const FString& Statement, int32 Index)
{
	static const FString Indent = TEXT("        ");
	switch (Layout)
	{
	case ELayout::SemicolonAtLineEnds:
		return IndentLines(Statement, Indent) + (Statement.Contains(TEXT("\n")) ? TEXT("\n") : TEXT(";\n"));

	case ELayout::BlockCommentsAround:
		return Indent + FString::Printf(TEXT("<# before %d #> "), Index) + Statement.Replace(TEXT("\n"), *(TEXT("\n") + Indent))
			+ (Statement.Contains(TEXT("\n")) ? TEXT("\n") : *FString::Printf(TEXT(" <# after %d,\n%s   on two lines #>\n"), Index, *Indent));

	case ELayout::BlankLinesAndCommentLines:
		return FString::Printf(TEXT("\n%s# About %d.\n%s<# More about %d. #>\n"), *Indent, Index, *Indent, Index) + IndentLines(Statement, Indent) + TEXT("\n");

	case ELayout::NestedByTwoSpaces:
		return IndentLines(Statement.Replace(TEXT("    "), TEXT("  ")), TEXT("      ")) + TEXT("\n");

	default:
		return IndentLines(Statement, Indent) + TEXT("\n");
	}
}

/** A class `c` that declares the function F in Layout, followed by a field; empty when the layout cannot write the statements. */
static FString WriteClass(ELayout Layout, const FString& Header, const TArray<FString>& Statements)
{
	if (Layout == ELayout::NestedByTwoSpaces)
	{
		FString Text = TEXT("m := module:\n  c := class:\n    ") + Header + TEXT(" =\n");
		for (int32 Index = 0; Index < Statements.Num(); ++Index)
		{
			Text += WriteStatement(Layout, Statements[Index], Index);
		}

		return Text + TEXT("    Last:int = 0\n");
	}

	FString Text = TEXT("c := class:\n    ") + Header + TEXT(" =\n");
	if (Layout == ELayout::TwoOnALine || Layout == ELayout::AllOnOneLine)
	{
		const int32 NumOnALine = Layout == ELayout::TwoOnALine ? 2 : Statements.Num();
		for (int32 Index = 0; Index < Statements.Num(); ++Index)
		{
			if (Statements[Index].Contains(TEXT("\n")))
			{
				return FString();
			}

			Text += Index % NumOnALine == 0 ? TEXT("        ") : TEXT("; ");
			Text += Statements[Index];
			if (Index % NumOnALine == NumOnALine - 1 || Index == Statements.Num() - 1)
			{
				Text += TEXT("\n");
			}
		}

		return Text + TEXT("    Last:int = 0\n");
	}

	for (int32 Index = 0; Index < Statements.Num(); ++Index)
	{
		Text += WriteStatement(Layout, Statements[Index], Index);
	}

	return Text + TEXT("    Last:int = 0\n");
}

static FString WriteFunction(const FString& Header, const TArray<FString>& Statements)
{
	FString Text = Header + TEXT(" =");
	for (const FString& Statement : Statements)
	{
		Text += TEXT("\n    ") + Statement.Replace(TEXT("\n"), TEXT("\n    "));
	}

	return Text;
}

struct FFunctionEditStats
{
	int32 EditNum = 0;

	int32 RefusedNum = 0;

	int32 WrongNum = 0;

	int32 ReportedNum = 0;

	int32 WrongNumByLayout[static_cast<int32>(ELayout::Num)] = {};

	TSet<FString> Reported;
};

/**
 * Writes the function F of Header and Statements, in every layout, as the function of NewHeader and NewStatements,
 * and checks what is written against a new parse of it: it is to mean the new function, and around it what the
 * text meant.
 */
static void CheckFunctionEdit(
	FAutomationTestBase& Test,
	const FString& Header,
	const TArray<FString>& Statements,
	const FString& NewHeader,
	const TArray<FString>& NewStatements,
	const FString& EditName,
	FFunctionEditStats& Stats)
{
	constexpr int32 MaxReportedNum = 60;

	const FString NewText = WriteFunction(NewHeader, NewStatements);
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> NewRoot = Private::ParseVerseText(NewText);
	const Verse::Vst::Node* NewFunction = NewRoot.IsSet() && (*NewRoot)->GetChildCount() == 1 ? &*(*NewRoot)->GetChildren()[0] : nullptr;
	if (NewFunction == nullptr || NewFunction->GetElementType() != Verse::Vst::NodeType::Definition)
	{
		Test.AddError(FString::Printf(TEXT("The new function does not parse as one definition:\n%s"), *Visible(NewText)));
		return;
	}

	const FString ChangeName = FString::Printf(TEXT("%s => %s"), *OnOneLine(WriteFunction(Header, Statements)), *OnOneLine(NewText));
	const FString OldMeaning = GetMeaning(*(*Private::ParseVerseText(WriteFunction(Header, Statements)))->GetChildren()[0]);

	for (int32 LayoutIndex = 0; LayoutIndex < static_cast<int32>(ELayout::Num); ++LayoutIndex)
	{
		const ELayout Layout = static_cast<ELayout>(LayoutIndex);
		const FString Text = WriteClass(Layout, Header, Statements);
		if (Text.IsEmpty())
		{
			continue;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		const Verse::Vst::Node* Function = Root.IsSet() ? FindDefinition(**Root, TEXT("F")) : nullptr;

		// A layout that does not mean the same function as the others is no layout of it.
		if (Function == nullptr || GetMeaning(*Function) != OldMeaning)
		{
			bool bAlreadyReported = false;
			Stats.Reported.Add(FString::Printf(TEXT("layout|%s|%s"), LexToString(Layout), *Text), &bAlreadyReported);
			if (!bAlreadyReported)
			{
				Test.AddInfo(FString::Printf(TEXT("Skipped, the layout '%s' does not mean the function as its text alone does:\n%s"), LexToString(Layout), *Visible(Text)));
			}
			continue;
		}

		const FSourceText Source{ FString(Text) };
		FSnippetSplicer Splicer(Source);
		FString Result;
		++Stats.EditNum;
		if (!Splicer.ReplaceNodeWith(*Function, NewText) || !Splicer.Apply(Result))
		{
			++Stats.RefusedNum;
			if (Stats.ReportedNum++ < MaxReportedNum)
			{
				Test.AddError(FString::Printf(TEXT("%s, %s: refused (%s). %s"), *EditName, LexToString(Layout), *Splicer.GetFailureReason(), *ChangeName));
			}
			continue;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);

		FString Problem;
		if (!Reparsed.IsSet())
		{
			Problem = TEXT("what is written does not parse");
		}
		else if (GetMeaning(**Reparsed) != GetMeaning(**Root, Function, NewFunction))
		{
			Problem = TEXT("what is written does not mean the text with the new function in the place of the old");
		}

		if (!Problem.IsEmpty())
		{
			++Stats.WrongNum;
			++Stats.WrongNumByLayout[LayoutIndex];
			bool bAlreadyReported = false;
			Stats.Reported.Add(ChangeName, &bAlreadyReported);
			if (!bAlreadyReported && Stats.ReportedNum++ < MaxReportedNum)
			{
				Test.AddError(FString::Printf(TEXT("%s, %s: %s. %s\nThe text:\n%s\nWritten:\n%s"), *EditName, LexToString(Layout), *Problem, *ChangeName, *Visible(Text), *Visible(Result)));
			}
			continue;
		}
	}
}

/** Every body written as every other, the function's header left as it is. */
static void CheckEveryBodyAsEveryOther(FAutomationTestBase& Test, const TArray<TArray<FString>>& Bodies)
{
	const FString Header = TEXT("F(X:int, Y:int):int");

	FFunctionEditStats Stats;
	for (int32 OldIndex = 0; OldIndex < Bodies.Num(); ++OldIndex)
	{
		if (!Private::ParseVerseText(WriteFunction(Header, Bodies[OldIndex])).IsSet())
		{
			Test.AddError(FString::Printf(TEXT("The body %d does not parse."), OldIndex));
			continue;
		}

		for (int32 NewIndex = 0; NewIndex < Bodies.Num(); ++NewIndex)
		{
			if (Private::ParseVerseText(WriteFunction(Header, Bodies[NewIndex])).IsSet())
			{
				CheckFunctionEdit(Test, Header, Bodies[OldIndex], Header, Bodies[NewIndex],
					FString::Printf(TEXT("body %d as body %d"), OldIndex, NewIndex), Stats);
			}
		}
	}

	const FString Summary = FString::Printf(
		TEXT("%d function edits written: %d refused, %d wrong (%d indented, %d semicolons at line ends, %d two on a line, %d all on one line, %d block comments, %d blank and comment lines, %d nested)."),
		Stats.EditNum, Stats.RefusedNum, Stats.WrongNum, Stats.WrongNumByLayout[0], Stats.WrongNumByLayout[1], Stats.WrongNumByLayout[2], Stats.WrongNumByLayout[3], Stats.WrongNumByLayout[4], Stats.WrongNumByLayout[5], Stats.WrongNumByLayout[6]);
	Test.AddInfo(Summary);
	UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %ls", *Summary);
}

/** The name each item of a list declares, in order: the first name in it. An item that declares none gives an empty name. */
static TArray<FString> GetDeclaredNames(const Verse::Vst::Node& List)
{
	TArray<FString> Names;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : List.GetChildren())
	{
		if (Child->GetElementType() == Verse::Vst::NodeType::Comment)
		{
			continue;
		}

		const Verse::Vst::Node* Name = &*Child;
		while (Name->GetElementType() != Verse::Vst::NodeType::Identifier && Name->GetChildCount() > 0)
		{
			Name = &*Name->GetChildren()[0];
		}

		if (Name->GetElementType() == Verse::Vst::NodeType::Identifier)
		{
			Names.Add(Private::ToFString(Name->As<Verse::Vst::Identifier>().GetSourceText()));
		}
		else if (Name->GetElementType() == Verse::Vst::NodeType::IntLiteral)
		{
			Names.Add(Private::ToFString(Name->As<Verse::Vst::IntLiteral>().GetSourceText()));
		}
		else
		{
			Names.Add(FString());
		}
	}

	return Names;
}

/** The clause that holds the items of the first macro spelled Keyword: the members of a class, the elements of an array. */
static const Verse::Vst::Node* FindMacroBody(const Verse::Vst::Node& Root, const TCHAR* Keyword)
{
	const Verse::Vst::Node* Macro = FindMacro(Root, Keyword);
	return Macro != nullptr && Macro->GetChildCount() >= 2 ? &*Macro->GetChildren()[Macro->GetChildCount() - 1] : nullptr;
}

static const Verse::Vst::Node* FindClassBody(const Verse::Vst::Node& Root)
{
	return FindMacroBody(Root, TEXT("class"));
}

struct FMemberListStats
{
	int32 FixtureNum = 0;

	int32 EditNum = 0;

	int32 WrongNum = 0;

	int32 CommentLostNum = 0;

	int32 ReportedNum = 0;

	TMap<FString, int32> RefusedNumByReason;

	TMap<FString, FString> RefusedExampleByReason;

	TMap<FString, int32> WrongNumByProblem;

	TMap<FString, FString> WrongExampleByProblem;
};

/**
 * In a class written as Text, whose members are named MemberNames: every set of members removed, with nothing, a
 * field or a function added. What is written is to parse and to declare the members left and the one added, in
 * order; and each of Comments is to stay unless a member it stands beside is removed.
 *
 * @param CommentNeighbours	For each of Comments, the indices of the members it stands beside
 */
static void CheckEveryMemberListEdit(
	FAutomationTestBase& Test,
	const FString& Text,
	const TArray<FString>& MemberNames,
	const TArray<FString>& Comments,
	const TArray<TArray<int32>>& CommentNeighbours,
	FMemberListStats& Stats,
	const TCHAR* Keyword = TEXT("class"))
{
	constexpr int32 MaxReportedNum = 40;

	// With no keyword, the list is what the text declares itself.
	const bool bIsSnippet = Keyword == nullptr;
	const bool bIsClass = !bIsSnippet && FCString::Strcmp(Keyword, TEXT("class")) == 0;
	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
	const Verse::Vst::Node* Class = Root.IsSet() && !bIsSnippet ? FindMacro(**Root, Keyword) : nullptr;
	const Verse::Vst::Node* Body = !Root.IsSet() ? nullptr : (bIsSnippet ? &**Root : FindMacroBody(**Root, Keyword));
	if (Body == nullptr || GetDeclaredNames(*Body) != MemberNames)
	{
		return;
	}

	TArray<const Verse::Vst::Node*> Members;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Body->GetChildren())
	{
		if (Child->GetElementType() != Verse::Vst::NodeType::Comment)
		{
			Members.Add(&*Child);
		}
	}

	++Stats.FixtureNum;

	static const TCHAR* const MemberAdditions[] = { nullptr, TEXT("Added:int = 9"), TEXT("Added():int =\n    9") };
	static const TCHAR* const ElementAdditions[] = { nullptr, TEXT("9"), TEXT("99") };
	static const TCHAR* const DeclarationAdditions[] = { nullptr, TEXT("Added := class {}"), TEXT("Added := class:\n    Q:int = 9") };
	const TConstArrayView<const TCHAR*> Additions = bIsSnippet ? MakeArrayView(DeclarationAdditions) : (bIsClass ? MakeArrayView(MemberAdditions) : MakeArrayView(ElementAdditions));

	const FSourceText Source{ FString(Text) };
	for (int32 RemovedSet = 0; RemovedSet < (1 << Members.Num()); ++RemovedSet)
	{
		for (const TCHAR* Addition : Additions)
		{
			if (RemovedSet == 0 && Addition == nullptr)
			{
				continue;
			}

			FSnippetSplicer Splicer(Source);
			TArray<FString> ExpectedNames;
			bool bMade = true;
			for (int32 Index = 0; Index < Members.Num(); ++Index)
			{
				if ((RemovedSet & (1 << Index)) != 0)
				{
					bMade = bMade && Splicer.RemoveNode(*Members[Index]);
				}
				else
				{
					ExpectedNames.Add(MemberNames[Index]);
				}
			}

			if (Addition != nullptr && bIsSnippet)
			{
				if (RemovedSet == (1 << Members.Num()) - 1)
				{
					continue;
				}

				bMade = bMade && Splicer.AppendTopLevelDeclaration(**Root, Addition);
				ExpectedNames.Add(TEXT("Added"));
			}
			else if (Addition != nullptr && Class != nullptr)
			{
				bMade = bMade && (bIsClass ? Splicer.AppendMember(*Class, Addition) : Splicer.AppendArgument(*Class, Addition));
				ExpectedNames.Add(bIsClass ? TEXT("Added") : Addition);
			}

			++Stats.EditNum;

			FString Result;
			if (!bMade || !Splicer.Apply(Result))
			{
				++Stats.RefusedNumByReason.FindOrAdd(Splicer.GetFailureReason());
				if (!Stats.RefusedExampleByReason.Contains(Splicer.GetFailureReason()))
				{
					Stats.RefusedExampleByReason.Add(Splicer.GetFailureReason(), FString::Printf(TEXT("removed set %d, added '%s', in:\n%s"), RemovedSet, Addition != nullptr ? Addition : TEXT(""), *Visible(Text)));
				}
				continue;
			}

			const FString EditName = FString::Printf(TEXT("Members removed (set %d of %s), '%s' added"), RemovedSet, *FString::Join(MemberNames, TEXT(" ")), Addition != nullptr ? *OnOneLine(Addition) : TEXT("nothing"));

			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
			const Verse::Vst::Node* NewBody = !Reparsed.IsSet() ? nullptr : (bIsSnippet ? &**Reparsed : FindMacroBody(**Reparsed, Keyword));
			FString Problem;
			if (!Reparsed.IsSet())
			{
				Problem = TEXT("what is written does not parse");
			}
			else if (NewBody == nullptr || GetDeclaredNames(*NewBody) != ExpectedNames)
			{
				Problem = FString::Printf(TEXT("what is written does not hold %s, and nothing else, in the list"), *FString::Join(ExpectedNames, TEXT(" ")));
			}
			else if (!Result.IsEmpty() && Text.EndsWith(TEXT("\n")) != Result.EndsWith(TEXT("\n")))
			{
				Problem = TEXT("the line break at the end of the text is not kept as it was");
			}

			if (!Problem.IsEmpty())
			{
				++Stats.WrongNum;
				const FString ProblemKind = Problem.Left(40) + (Addition != nullptr ? TEXT(", with an addition") : TEXT(", with none"));
				if (++Stats.WrongNumByProblem.FindOrAdd(ProblemKind) == 1)
				{
					Stats.WrongExampleByProblem.Add(ProblemKind, FString::Printf(TEXT("removed set %d: %s => %s"), RemovedSet, *Text.Replace(TEXT("\n"), TEXT("\\n")), *Result.Replace(TEXT("\n"), TEXT("\\n"))));
				}

				if (Stats.ReportedNum++ < MaxReportedNum)
				{
					Test.AddError(FString::Printf(TEXT("%s: %s.\nThe text:\n%s\nWritten:\n%s"), *EditName, *Problem, *Visible(Text), *Visible(Result)));
				}

				continue;
			}

			for (int32 CommentIndex = 0; CommentIndex < Comments.Num(); ++CommentIndex)
			{
				bool bNeighbourRemoved = false;
				for (const int32 Neighbour : CommentNeighbours[CommentIndex])
				{
					bNeighbourRemoved |= (RemovedSet & (1 << Neighbour)) != 0;
				}

				const int32 First = Result.Find(Comments[CommentIndex], ESearchCase::CaseSensitive);
				const bool bIsTwice = First != INDEX_NONE && Result.Find(Comments[CommentIndex], ESearchCase::CaseSensitive, ESearchDir::FromStart, First + 1) != INDEX_NONE;
				if ((First == INDEX_NONE && !bNeighbourRemoved) || bIsTwice)
				{
					++Stats.CommentLostNum;
					if (Stats.ReportedNum++ < MaxReportedNum)
					{
						Test.AddError(FString::Printf(TEXT("%s: the comment '%s' is %s.\nThe text:\n%s\nWritten:\n%s"), *EditName, *Comments[CommentIndex], bIsTwice ? TEXT("written twice") : TEXT("lost although no member beside it is removed"), *Visible(Text), *Visible(Result)));
					}
					break;
				}
			}
		}
	}
}

static void ReportMemberListStats(FAutomationTestBase& Test, const FMemberListStats& Stats)
{
	const FString Summary = FString::Printf(TEXT("%d member list edits in %d texts: %d wrong, %d that lost or doubled a comment."), Stats.EditNum, Stats.FixtureNum, Stats.WrongNum, Stats.CommentLostNum);
	Test.AddInfo(Summary);
	UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %ls", *Summary);
	for (const TPair<FString, int32>& Refused : Stats.RefusedNumByReason)
	{
		UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %d refused, the file would be printed whole (%ls). The first: %ls", Refused.Value, *Refused.Key, *Stats.RefusedExampleByReason[Refused.Key]);
	}

	for (const TPair<FString, int32>& Wrong : Stats.WrongNumByProblem)
	{
		UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %d wrong: %ls. The first: %ls", Wrong.Value, *Wrong.Key, *Stats.WrongExampleByProblem[Wrong.Key]);
	}
}

/** The first node under Node, itself included, that carries an attribute written before it. */
static const Verse::Vst::Node* FindAttributed(const Verse::Vst::Node& Node)
{
	if (Node.GetAux().IsValid())
	{
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Holder : Node.GetAux()->GetChildren())
		{
			if (Holder->GetElementType() == Verse::Vst::NodeType::Clause
				&& Holder->As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder)
			{
				return &Node;
			}
		}
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		if (const Verse::Vst::Node* Found = FindAttributed(*Child))
		{
			return Found;
		}
	}

	return nullptr;
}

/** The clauses that hold the attributes written before Attributed, in order. */
static TArray<const Verse::Vst::Node*> GetAttributeHolders(const Verse::Vst::Node& Attributed)
{
	TArray<const Verse::Vst::Node*> Holders;
	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Holder : Attributed.GetAux()->GetChildren())
	{
		if (Holder->GetElementType() == Verse::Vst::NodeType::Clause
			&& Holder->As<Verse::Vst::Clause>().GetForm() == Verse::Vst::Clause::EForm::IsPrependAttributeHolder)
		{
			Holders.Add(&*Holder);
		}
	}

	return Holders;
}

static TArray<FString> GetAttributeNames(const Verse::Vst::Node* Attributed)
{
	TArray<FString> Names;
	if (Attributed != nullptr)
	{
		for (const Verse::Vst::Node* Holder : GetAttributeHolders(*Attributed))
		{
			Names.Append(GetDeclaredNames(*Holder));
		}
	}

	return Names;
}

/**
 * What a tree spells, whatever way it is written: the kind and tag of every node, the spelling of every name, literal
 * and operator, the attributes and specifiers. Neither comments nor the form of a clause are part of it. Replaced,
 * where it is met, is written as Replacement.
 */
static void AppendShape(const Verse::Vst::Node& InNode, FString& Out, const Verse::Vst::Node* Replaced = nullptr, const Verse::Vst::Node* Replacement = nullptr)
{
	const Verse::Vst::Node& Node = &InNode == Replaced ? *Replacement : InNode;
	if (Node.GetElementType() == Verse::Vst::NodeType::Comment)
	{
		return;
	}

	Out += FString::Printf(TEXT("(%d:%d"), static_cast<int32>(Node.GetElementType()), static_cast<int32>(Node.GetTag<uint8>()));

	switch (Node.GetElementType())
	{
	case Verse::Vst::NodeType::Identifier:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::IntLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::IntLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::FloatLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::FloatLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::StringLiteral:
		Out += TEXT(" \"") + Private::ToFString(Node.As<Verse::Vst::StringLiteral>().GetSourceText()) + TEXT("\"");
		break;

	case Verse::Vst::NodeType::PathLiteral:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::PathLiteral>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::Operator:
		Out += TEXT(" '") + Private::ToFString(Node.As<Verse::Vst::Operator>().GetSourceText()) + TEXT("'");
		break;

	case Verse::Vst::NodeType::CharLiteral:
		Out += FString::Printf(TEXT(" char %u"), static_cast<uint32>(Node.As<Verse::Vst::CharLiteral>()._Value));
		break;

	default:
		break;
	}

	if (Node.GetAux().IsValid() && Node.GetAux()->GetChildCount() > 0)
	{
		Out += TEXT(" <");
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetAux()->GetChildren())
		{
			AppendShape(*Child, Out);
		}
		Out += TEXT(">");
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		AppendShape(*Child, Out, Replaced, Replacement);
	}

	Out += TEXT(")");
}

static FString GetShape(const Verse::Vst::Node& Node, const Verse::Vst::Node* Replaced = nullptr, const Verse::Vst::Node* Replacement = nullptr)
{
	FString Shape;
	AppendShape(Node, Shape, Replaced, Replacement);
	return Shape;
}

template <typename ValueType>
static TSharedPtr<ValueType> FindElement(const TSharedPtr<FVerseCodeModelCompositeValue>& Composite, int32 Index)
{
	return Composite.IsValid() ? CastNode<ValueType>(Composite->GetMutableElementValue(Index).Pin()) : nullptr;
}

static bool AddIntField(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName, EVerseCodeModelTestRoot Root = EVerseCodeModelTestRoot::User)
{
	const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, ClassName, Root);
	return Class.IsValid() && Class->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
}

static bool AddFunction(const FVerseCodeModelTestScope& Scope, const TCHAR* ClassName)
{
	return FindClass(Scope, ClassName).IsValid()
		&& FindClass(Scope, ClassName)->ImportFunctionVerseText(TEXT("Thrice<public>(X:int):int =\n    Local := X + X\n    Local + X")).IsValid();
}

/** Puts the statement Text spells in the place of a statement of a function's body. */
static bool ReplaceBodyStatement(const FVerseCodeModelTestScope& Scope, const TCHAR* FunctionName, int32 Index, const TCHAR* Text)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, FunctionName);
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelExpr> Statement = Body.IsValid() ? Function->ParseExpr(Text) : nullptr;
	return Statement.IsValid() && Body->ReplaceStatement(Index, Statement.ToSharedRef()).IsValid();
}

template <typename ExprType>
static TSharedPtr<ExprType> FindBodyStatement(const FVerseCodeModelTestScope& Scope, const TCHAR* FunctionName, int32 Index)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, FunctionName);
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
	return Body.IsValid() ? CastNode<ExprType>(Body->GetMutableStatement(Index).Pin()) : nullptr;
}
} // namespace UE::VerseCodeModel::Tests::RegenerateAdversarial

#define VCM_ADVERSARIAL_TEST(ClassName, TestName) \
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(ClassName, "System.VerseCodeModel.Regenerate.Adversarial." TestName, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialVarSpecifierTest, "VarSpecifier")
bool FVerseCodeModelRegenerateAdversarialVarSpecifierTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    var<private> Count<public>:int = 10\n")
		TEXT("    var  <# kept #>  Spaced<public>:int = 20\n")
		TEXT("    Plain:int = 0\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a var with a specifier is made a value"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindField(Scope, TEXT("av_subject"), TEXT("Count"))->SetStorage(EVerseCodeModelFieldStorage::Value); },
		{ { TEXT("var<private> Count"), TEXT("Count") } } });

	Cases.Add({ TEXT("a var with a specifier is set"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Count"), -3); },
		{ { TEXT("= 10"), TEXT("= -3") } } });

	Cases.Add({ TEXT("a var with a specifier is renamed and its access changed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("av_subject"))->RenameField(TEXT("Count"), TEXT("Total"))
				&& FindField(Scope, TEXT("av_subject"), TEXT("Total"))->SetAccess(EVerseCodeModelAccess::Internal);
		},
		{ { TEXT("Count<public>"), TEXT("Total<internal>") } } });

	Cases.Add({ TEXT("a var with a comment after the keyword is made a value"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindField(Scope, TEXT("av_subject"), TEXT("Spaced"))->SetStorage(EVerseCodeModelFieldStorage::Value); },
		{ { TEXT("var  <# kept #>  Spaced"), TEXT("<# kept #>  Spaced") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialCombinedTest, "CombinedOnOneDeclaration")
bool FVerseCodeModelRegenerateAdversarialCombinedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Plain:int = 0\n")
		TEXT("    Odd : int = <# why #> -  4 # trailing\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        X + X\n");

	const auto Retype = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FieldName)
	{
		return FindField(Scope, TEXT("av_subject"), FieldName)->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5));
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is retyped and made a var"), Fixture,
		[Retype](const FVerseCodeModelTestScope& Scope) { return Retype(Scope, TEXT("Plain")) && FindField(Scope, TEXT("av_subject"), TEXT("Plain"))->SetStorage(EVerseCodeModelFieldStorage::Var); },
		{ { TEXT("    Plain:int = 0"), TEXT("    var Plain:float = 2.5") } } });

	Cases.Add({ TEXT("a field is retyped and renamed"), Fixture,
		[Retype](const FVerseCodeModelTestScope& Scope) { return Retype(Scope, TEXT("Plain")) && FindClass(Scope, TEXT("av_subject"))->RenameField(TEXT("Plain"), TEXT("Scale")); },
		{ { TEXT("    Plain:int = 0"), TEXT("    Scale:float = 2.5") } } });

	Cases.Add({ TEXT("a field is retyped and given an access level"), Fixture,
		[Retype](const FVerseCodeModelTestScope& Scope) { return Retype(Scope, TEXT("Plain")) && FindField(Scope, TEXT("av_subject"), TEXT("Plain"))->SetAccess(EVerseCodeModelAccess::Public); },
		{ { TEXT("    Plain:int = 0"), TEXT("    Plain<public>:float = 2.5") } } });

	Cases.Add({ TEXT("a field is renamed, set, given an access level and made a var"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return SetInt(Scope, TEXT("av_subject"), TEXT("Plain"), -7)
				&& FindField(Scope, TEXT("av_subject"), TEXT("Plain"))->SetAccess(EVerseCodeModelAccess::Public)
				&& FindField(Scope, TEXT("av_subject"), TEXT("Plain"))->SetStorage(EVerseCodeModelFieldStorage::Var)
				&& FindClass(Scope, TEXT("av_subject"))->RenameField(TEXT("Plain"), TEXT("Scale"));
		},
		{ { TEXT("    Plain:int = 0"), TEXT("    var Scale<public>:int = -7") } } });

	Cases.Add({ TEXT("a field written with comments and odd spacing is retyped"), Fixture,
		[Retype](const FVerseCodeModelTestScope& Scope) { return Retype(Scope, TEXT("Odd")); },
		{ { TEXT("Odd : int ="), TEXT("Odd : float =") }, { TEXT("-  4"), TEXT("2.5") } } });

	Cases.Add({ TEXT("a negative int written with comments and odd spacing is made positive"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Odd"), 6); },
		{ { TEXT("-  4"), TEXT("6") } } });

	Cases.Add({ TEXT("a function is renamed and its body replaced"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("av_subject"));
			const TSharedPtr<FVerseCodeModelFunction> Twice = Subject->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("X * 2")) && Subject->RenameFunction(*Twice, TEXT("Double"));
		},
		{ { TEXT("Twice<public>(X:int):int =\n        X + X\n"), TEXT("Double<public>(X:int):int =\n        X * 2\n") } } });

	Cases.Add({ TEXT("a field is removed and one of the same name added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("av_subject"));
			return Subject->RemoveField(TEXT("Plain")) && Subject->AddField(TEXT("Plain"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5)).IsValid();
		},
		{ { TEXT("    Plain:int = 0\n"), TEXT("") }, { TEXT("        X + X\n"), TEXT("        X + X\n    Plain<public>:float = 2.5\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialLineBreaksTest, "LineBreaks")
bool FVerseCodeModelRegenerateAdversarialLineBreaksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString LoneCarriageReturnFixture =
		TEXT("av_subject<public> := class:\r")
		TEXT("    Count<public>:int = 1\r")
		TEXT("    Name<public>:string = \"a\"\r");

	const FString MixedFixture =
		TEXT("# A header saved with another line break.\n")
		TEXT("av_subject<public> := class:\r\n")
		TEXT("    Count<public>:int = 1\r\n")
		TEXT("    Name<public>:string = \"a\"\r\n");

	const FString ByteOrderMarkFixture =
		TEXT("\uFEFFav_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("lone CR: an int is set"), LoneCarriageReturnFixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Count"), 7); },
		{ { TEXT("= 1"), TEXT("= 7") } } });

	Cases.Add({ TEXT("lone CR: a field is added"), LoneCarriageReturnFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Name<public>:string = \"a\"\r"), TEXT("    Name<public>:string = \"a\"\r    Added<public>:int = 5\r") } } });

	Cases.Add({ TEXT("lone CR: a field is removed"), LoneCarriageReturnFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1\r"), TEXT("") } } });

	Cases.Add({ TEXT("mixed line breaks: a field is added among CRLF lines"), MixedFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Name<public>:string = \"a\"\r\n"), TEXT("    Name<public>:string = \"a\"\r\n    Added<public>:int = 5\r\n") } } });

	Cases.Add({ TEXT("byte order mark: an int is set"), ByteOrderMarkFixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Count"), 7); },
		{ { TEXT("= 1"), TEXT("= 7") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialNonAsciiTest, "NonAscii")
bool FVerseCodeModelRegenerateAdversarialNonAsciiTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class { Name<public>:string = \"\u00E9\u65E5\U0001F600\"; Count<public>:int = 1 } # \u00E7a\n")
		TEXT("av_other<public> := class:\n")
		TEXT("    <# \u65E5\u672C\u8A9E \U0001F600 #> Size<public>:int = 2 # \u00E9\n")
		TEXT("    Items<public>:[]string = array{\"\U0001F600\", \"\u00E9\"} # \U0001F600\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("an int is set after non-ASCII text on its line"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Count"), 7) && SetInt(Scope, TEXT("av_other"), TEXT("Size"), 3); },
		{ { TEXT("= 1 }"), TEXT("= 7 }") }, { TEXT("= 2 #"), TEXT("= 3 #") } } });

	Cases.Add({ TEXT("a field is renamed and one added after non-ASCII text on its line"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("av_subject"))->RenameField(TEXT("Count"), TEXT("Total")) && AddIntField(Scope, TEXT("av_subject"))
				&& FindClass(Scope, TEXT("av_other"))->RenameField(TEXT("Size"), TEXT("Taille"));
		},
		{ { TEXT("Count<public>:int = 1 }"), TEXT("Total<public>:int = 1; Added<public>:int = 5 }") }, { TEXT("Size<public>"), TEXT("Taille<public>") } } });

	Cases.Add({ TEXT("a field is removed after non-ASCII text on its line"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("; Count<public>:int = 1 }"), TEXT(" }") } } });

	Cases.Add({ TEXT("a non-ASCII string is set to an ASCII one"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelStringValue> Name = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), TEXT("Name"));
			return Name.IsValid() && Name->SetValue(TEXT("z"));
		},
		{ { TEXT("\"\u00E9\u65E5\U0001F600\";"), TEXT("\"z\";") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialLiteralsTest, "LiteralsAndInitializers")
bool FVerseCodeModelRegenerateAdversarialLiteralsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Hex<public>:int = 0x10\n")
		TEXT("    Big<public>:float = 1.5e3\n")
		TEXT("    Neg<public>:float = -0.5 # negative\n")
		TEXT("    Paren<public>:int = (4)\n")
		TEXT("    Empty<public>:string = \"\"\n")
		TEXT("    Quoted<public>:string = \"a\\\"b\" # \"quoted\"\n")
		TEXT("    Bare<public>:int # bare\n")
		TEXT("    Text<public>:string\n")
		TEXT("    Flag<public> : logic\n");

	const auto SetString = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FieldName, const TCHAR* NewValue)
	{
		const TSharedPtr<FVerseCodeModelStringValue> Value = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), FieldName);
		return Value.IsValid() && Value->SetValue(NewValue);
	};

	const auto SetFloat = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FieldName, double NewValue)
	{
		const TSharedPtr<FVerseCodeModelFloatValue> Value = FindValue<FVerseCodeModelFloatValue>(Scope, TEXT("av_subject"), FieldName);
		return Value.IsValid() && Value->SetValue(NewValue);
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a hexadecimal int is set"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Hex"), -7); },
		{ { TEXT("0x10"), TEXT("-7") } } });

	Cases.Add({ TEXT("floats are set"), Fixture,
		[SetFloat](const FVerseCodeModelTestScope& Scope) { return SetFloat(Scope, TEXT("Big"), -2.5) && SetFloat(Scope, TEXT("Neg"), 2.5); },
		{ { TEXT("1.5e3"), TEXT("-2.5") }, { TEXT("-0.5"), TEXT("2.5") } } });

	Cases.Add({ TEXT("an int in parentheses is set"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Paren"), -7); },
		{ { TEXT("(4)"), TEXT("(-7)") } } });

	Cases.Add({ TEXT("an empty string is set"), Fixture,
		[SetString](const FVerseCodeModelTestScope& Scope) { return SetString(Scope, TEXT("Empty"), TEXT("e")); },
		{ { TEXT("= \"\"\n"), TEXT("= \"e\"\n") } } });

	Cases.Add({ TEXT("a string with an escaped quote is set"), Fixture,
		[SetString](const FVerseCodeModelTestScope& Scope) { return SetString(Scope, TEXT("Quoted"), TEXT("z")); },
		{ { TEXT("\"a\\\"b\" #"), TEXT("\"z\" #") } } });

	Cases.Add({ TEXT("declarations are given initializers"), Fixture,
		[SetString](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelLogicValue> Flag = FindValue<FVerseCodeModelLogicValue>(Scope, TEXT("av_subject"), TEXT("Flag"));
			return SetInt(Scope, TEXT("av_subject"), TEXT("Bare"), 4) && SetString(Scope, TEXT("Text"), TEXT("t")) && Flag.IsValid() && Flag->SetValue(true);
		},
		{ { TEXT("Bare<public>:int #"), TEXT("Bare<public>:int = 4 #") }, { TEXT("Text<public>:string\n"), TEXT("Text<public>:string = \"t\"\n") }, { TEXT("Flag<public> : logic\n"), TEXT("Flag<public> : logic = true\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialOtherLiteralsTest, "LiteralsOfOtherSpellings")
bool FVerseCodeModelRegenerateAdversarialOtherLiteralsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const auto MakeFixture = [](const TCHAR* Member)
	{
		return FString(TEXT("av_subject<public> := class:\n    ")) + Member + TEXT(" # tail\n    Last<public>:int = 0\n");
	};

	const auto SetString = [](const TCHAR* NewValue)
	{
		return [NewValue](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelStringValue> Value = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), TEXT("Subject"));
			return Value.IsValid() && Value->SetValue(NewValue);
		};
	};

	const auto SetSubjectInt = [](int64 NewValue)
	{
		return [NewValue](const FVerseCodeModelTestScope& Scope) { return SetInt(Scope, TEXT("av_subject"), TEXT("Subject"), NewValue); };
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a logic"), MakeFixture(TEXT("Subject<public>:logic = true")),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelLogicValue> Value = FindValue<FVerseCodeModelLogicValue>(Scope, TEXT("av_subject"), TEXT("Subject"));
			return Value.IsValid() && Value->SetValue(false);
		},
		{ { TEXT("= true"), TEXT("= false") } } });

	Cases.Add({ TEXT("a hexadecimal int"), MakeFixture(TEXT("Subject<public>:int = 0x10")), SetSubjectInt(7), { { TEXT("0x10"), TEXT("7") } } });
	Cases.Add({ TEXT("an int between parentheses made negative"), MakeFixture(TEXT("Subject<public>:int = (5)")), SetSubjectInt(-3), { { TEXT("(5)"), TEXT("(-3)") } } });
	Cases.Add({ TEXT("a negative int written with a blank after its sign made positive"), MakeFixture(TEXT("Subject<public>:int = - 5")), SetSubjectInt(6), { { TEXT("- 5"), TEXT("6") } } });
	Cases.Add({ TEXT("a negative int given another negative value"), MakeFixture(TEXT("Subject<public>:int = -5")), SetSubjectInt(-7), { { TEXT("-5"), TEXT("-7") } } });
	Cases.Add({ TEXT("a negative int after a comment made positive"), MakeFixture(TEXT("Subject<public>:int = <# sign #> -5")), SetSubjectInt(7), { { TEXT("-5"), TEXT("7") } } });

	Cases.Add({ TEXT("a float with an exponent"), MakeFixture(TEXT("Subject<public>:float = 1.0e3")),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFloatValue> Value = FindValue<FVerseCodeModelFloatValue>(Scope, TEXT("av_subject"), TEXT("Subject"));
			return Value.IsValid() && Value->SetValue(2.5);
		},
		{ { TEXT("1.0e3"), TEXT("2.5") } } });

	Cases.Add({ TEXT("a string with an escaped quote and a hash"), MakeFixture(TEXT("Subject<public>:string = \"a\\\"b\\#c\"")), SetString(TEXT("new")), { { TEXT("\"a\\\"b\\#c\""), TEXT("\"new\"") } } });

	Cases.Add({ TEXT("an element written with a character code is removed from an array of strings"),
		MakeFixture(TEXT("Subject<public>:[]string = array{\"a{0o41}b\", \"c\"}")),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Array = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Subject"));
			return Array.IsValid() && Array->RemoveElementAt(0);
		},
		{ { TEXT("\"a{0o41}b\", "), TEXT("") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialAtomsTest, "NamesAndLiteralsRespelled")
bool FVerseCodeModelRegenerateAdversarialAtomsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString SubjectPath = PathOf(TEXT("av_subject")).ToString();
	const FString ModulePath = SubjectPath.LeftChop(FString(TEXT("/av_subject")).Len());

	const auto SetFieldAccess = [](const TCHAR* FieldName, FVerseCodeModelAccessSpecifier Access)
	{
		return [FieldName, Access](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> Field = FindClass(Scope, TEXT("av_subject"))->GetMutableField(FieldName).Pin();
			return Field.IsValid() && Field->SetAccess(Access);
		};
	};

	const auto SetString = [](const TCHAR* FieldName, const TCHAR* NewValue)
	{
		return [FieldName, NewValue](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelStringValue> Value = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), FieldName);
			return Value.IsValid() && Value->SetValue(NewValue);
		};
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a public field is scoped to a module"),
		TEXT("av_subject<public> := class:\n    Open<public>:int = 1\n"),
		SetFieldAccess(TEXT("Open"), FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(ModulePath).GetValue() })),
		{ { TEXT("Open<public>"), FString::Printf(TEXT("Open<scoped{%s}>"), *ModulePath) } } });

	Cases.Add({ TEXT("a class named with its module in a field's type is renamed"),
		FString::Printf(TEXT("av_other<public> := class:\n    Count<public>:int = 1\n\nav_subject<public> := class:\n    Other<public>:(%s:)av_other = (%s:)av_other{}\n"), *ModulePath, *ModulePath),
		[](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RenameClass(PathOf(TEXT("av_other")), TEXT("av_renamed")).IsValid(); },
		{ { TEXT("av_other<public>"), TEXT("av_renamed<public>") },
			{ FString::Printf(TEXT("(%s:)av_other ="), *ModulePath), FString::Printf(TEXT("(%s:)av_renamed ="), *ModulePath) },
			{ FString::Printf(TEXT("(%s:)av_other{}"), *ModulePath), FString::Printf(TEXT("(%s:)av_renamed{}"), *ModulePath) } } });

	Cases.Add({ TEXT("a string written with an escape is set"),
		TEXT("av_subject<public> := class:\n    Text<public>:string = \"a\\tb\" # tail\n"),
		SetString(TEXT("Text"), TEXT("new")),
		{ { TEXT("\"a\\tb\""), TEXT("\"new\"") } } });

	Cases.Add({ TEXT("a string written with a comment in it is set"),
		TEXT("av_subject<public> := class:\n    Text<public>:string = \"a<# c #>b\" # tail\n"),
		SetString(TEXT("Text"), TEXT("new")),
		{ { TEXT("\"a<# c #>b\""), TEXT("\"new\"") } } });

	Cases.Add({ TEXT("a string is set to one that holds what a string escapes"),
		TEXT("av_subject<public> := class:\n    Text<public>:string = \"old\" # tail\n"),
		SetString(TEXT("Text"), TEXT("a\"b\\c{d}e#f<g>h&i~j\tk\nl'm")),
		{ { TEXT("\"old\""), TEXT("\"a\\\"b\\\\c\\{d\\}e\\#f\\<g\\>h\\&i\\~j\\tk\\nl\\'m\"") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialQualifiedNamesTest, "QualifiedNames")
bool FVerseCodeModelRegenerateAdversarialQualifiedNamesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field declared with its class as a qualifier is renamed"),
		TEXT("av_subject<public> := class:\n    (av_subject:)Value<public>:int = 1\n    Other<public>:int = 2\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RenameField(TEXT("Value"), TEXT("Renamed")).bOk; },
		{ { TEXT("(av_subject:)Value"), TEXT("(av_subject:)Renamed") } } });

	Cases.Add({ TEXT("a function declared with its class as a qualifier is renamed"),
		TEXT("av_subject<public> := class:\n    (av_subject:)Get<public>():int = 1\n    Other<public>:int = 2\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RenameFunction(TEXT("Get"), TEXT("Renamed")).bOk; },
		{ { TEXT("(av_subject:)Get"), TEXT("(av_subject:)Renamed") } } });

	Cases.Add({ TEXT("a field declared with its class as a qualifier is made a var"),
		TEXT("av_subject<public> := class:\n    (av_subject:)Value<public>:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> Field = FindClass(Scope, TEXT("av_subject"))->GetMutableField(TEXT("Value")).Pin();
			return Field.IsValid() && Field->SetStorage(EVerseCodeModelFieldStorage::Var);
		},
		{ { TEXT("    (av_subject:)Value"), TEXT("    var (av_subject:)Value") } } });

	Cases.Add({ TEXT("a field declared with its class as a qualifier is given another access level"),
		TEXT("av_subject<public> := class:\n    (av_subject:)Value:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> Field = FindClass(Scope, TEXT("av_subject"))->GetMutableField(TEXT("Value")).Pin();
			return Field.IsValid() && Field->SetAccess(EVerseCodeModelAccess::Public);
		},
		{ { TEXT("(av_subject:)Value"), TEXT("(av_subject:)Value<public>") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialClassSpecifiersTest, "ClassSpecifiers")
bool FVerseCodeModelRegenerateAdversarialClassSpecifiersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_base<public> := class {}\n")
		TEXT("av_contract<public> := interface {}\n")
		TEXT("\n")
		TEXT("av_subject<public> := class(<# the base #> av_base):\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_spread<public> := class<final>(\n")
		TEXT("    av_base, # the base\n")
		TEXT("    av_contract\n")
		TEXT("):\n")
		TEXT("    Size<public>:int = 2\n")
		TEXT("\n")
		TEXT("av_spaced<public> := class <final> (av_base) :\n")
		TEXT("    Depth<public>:int = 3\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a specifier is added to a class written with blanks"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spaced"))->AddSpecifier(EVerseCodeModelClassSpecifier::Concrete).bOk; },
		{ { TEXT("class <final> (av_base)"), TEXT("class <final><concrete> (av_base)") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialOwnTreeTest, "TextVerifiesAgainstItsOwnTree")
bool FVerseCodeModelRegenerateAdversarialOwnTreeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FText
	{
		const TCHAR* Name;

		FString Text;
	};

	const TArray<FText> Texts = {
		{ TEXT("empty"), TEXT("") },
		{ TEXT("only comments"), TEXT("# One.\n<# Two\n   lines. #>\n") },
		{ TEXT("lone CR"), TEXT("a := class:\r    X:int = 1\r    Y:int = 2\r") },
		{ TEXT("LF, CRLF and lone CR"), TEXT("# c\na := class:\r\n    X:int = 1\r    Y:int = 2\n") },
		{ TEXT("a lone CR in a block comment"), TEXT("<# one\rtwo #> a := class { X:int = 1 }\n") },
		{ TEXT("CRLF in a block comment"), TEXT("<# one\r\ntwo #> a := class { X:int = 1 }\r\n") },
		{ TEXT("non-ASCII before identifiers"), TEXT("<# \u00E9\u65E5\U0001F600 #> a := class { S:string = \"\u00E9\u65E5\U0001F600\"; X:int = 1 } # \U0001F600\n") },
		{ TEXT("tabs inside a line"), TEXT("a\t:=\tclass:\n\tX\t:\tint\t=\t1\n") },
		{ TEXT("next line and line separator characters in a comment"), TEXT("# a\u0085b\u2028c\na := class { X:int = 1 }\n") },
		{ TEXT("form feed and vertical tab in a comment"), TEXT("# a\fb\vc\na := class { X:int = 1 }\n") },
		{ TEXT("a string with escapes"), TEXT("a := class { S:string = \"q\\\"{1}\\n\"; X:int = 1 }\n") },
		{ TEXT("no final line break after a blank indented line"), TEXT("a := class:\n    X:int = 1\n    ") },
	};

	for (const FText& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text.Text);
		if (!Root.IsSet())
		{
			AddInfo(FString::Printf(TEXT("'%s' does not parse; not checked."), Text.Name));
			continue;
		}

		const FSourceText Source{ FString(Text.Text) };
		TestTrue(*FString::Printf(TEXT("'%s' verifies against its own tree"), Text.Name), IsSourceOfSnippet(Source, **Root));

		FSnippetSplicer Splicer(Source);
		FString Written;
		const FString ModulePath = TEXT("/Verse.org/Simulation");
		if (TestTrue(*FString::Printf(TEXT("'%s': a using is added (%s)"), Text.Name, *Splicer.GetFailureReason()), Splicer.AppendUsings(**Root, MakeArrayView(&ModulePath, 1)) && Splicer.Apply(Written)))
		{
			TestTrue(*FString::Printf(TEXT("'%s': the text after the added using is the text as it was:\n%s"), Text.Name, *Visible(Written)), Text.Text.IsEmpty() || Written.EndsWith(Text.Text, ESearchCase::CaseSensitive));
			TestTrue(*FString::Printf(TEXT("'%s': the text with the added using parses:\n%s"), Text.Name, *Visible(Written)), Private::ParseVerseText(Written).IsSet());
		}
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialOwnTree2Test, "UnusualTextsVerifyAgainstTheirOwnTree")
bool FVerseCodeModelRegenerateAdversarialOwnTree2Test::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FText
	{
		const TCHAR* Name;

		FString Text;
	};

	const TArray<FText> Texts = {
		{ TEXT("a block comment in a block comment"), TEXT("<# outer <# inner #> still outer #>\na := class { X:int = 1 }\n") },
		{ TEXT("a block comment in a block comment, on lines"), TEXT("a := class:\n    <# outer\n       <# inner #>\n       still outer #>\n    X:int = 1\n") },
		{ TEXT("an indented comment mark in a block comment"), TEXT("<# a <#> b #>\na := class { X:int = 1 }\n") },
		{ TEXT("a block comment started in a line comment"), TEXT("# line with <# a block\n   that goes on #>\na := class { X:int = 1 }\n") },
		{ TEXT("an indented comment mark in a line comment"), TEXT("# a <#> b\na := class { X:int = 1 }\n") },
		{ TEXT("an indented comment between members"), TEXT("a := class:\n    X:int = 1\n    <#> note\n        more words here\n\n        and after a blank line\n    Y:int = 2\n") },
		{ TEXT("an indented comment after a member on its line"), TEXT("a := class:\n    X:int = 1 <#> note\n        more words\n    Y:int = 2\n") },
		{ TEXT("an indented comment that ends the text"), TEXT("a := class { X:int = 1 }\n<#> the end\n    of it") },
		{ TEXT("an indented comment written with tabs"), TEXT("a := class:\n\tX:int = 1\n\t<#> note\n\t\tmore\n\tY:int = 2\n") },
		{ TEXT("an indented comment with a lone CR"), TEXT("a := class:\r    X:int = 1\r    <#> note\r        more\r    Y:int = 2\r") },
		{ TEXT("comments between every two tokens"), TEXT("a<# c #>:=<# d #>class<# e #>{ X<# f #>:<# g #>int = <# h #> 1 }\n") },
		{ TEXT("char literals"), TEXT("a := class:\n    C:char = 'x'\n    D:char = '#'\n    E:char = '\\n'\n    F:char = '\\''\n") },
		{ TEXT("char code literals"), TEXT("a := class:\n    F:char = 0o41\n    G:char32 = 0u1F600\n") },
		{ TEXT("a hexadecimal int"), TEXT("A:int = 0xFF\n") },
		{ TEXT("a float with an exponent"), TEXT("B:float = 1.5e3\n") },
		{ TEXT("a float with a negative exponent"), TEXT("B:float = 1.5e-3\n") },
		{ TEXT("a float with a suffix"), TEXT("C:float = 2.0f64\n") },
		{ TEXT("an int with a float suffix"), TEXT("C:float = 2f64\n") },
		{ TEXT("a number with a unit"), TEXT("C:float = 2.0m\n") },
		{ TEXT("a qualified name declared"), TEXT("a := class(b):\n    (super:)X:int = 1\n") },
		{ TEXT("a name qualified by a path"), TEXT("F():int = (/Verse.org/Verse:)Min(1, 2)\n") },
		{ TEXT("paths"), TEXT("using { /Verse.org/Simulation }\nusing { /user@example.com/Proj }\nusing { /localhost }\n") },
		{ TEXT("operators spelled as words"), TEXT("F(X:int, L:logic)<decides>:void =\n    not L? and X > 0 or X < -5\n    Y := if (X > 1) then 2 else 3\n") },
		{ TEXT("a for with a filter"), TEXT("F():void =\n    for (I := 0..3, I <> 2) { Print(\"{I}\") }\n") },
		{ TEXT("var, set and blocks"), TEXT("F():void =\n    var X:int = 0\n    set X += 1\n    set X *= 2\n    defer:\n        Print(\"x\")\n    loop:\n        break\n") },
		{ TEXT("a string with escapes, an interpolation and a comment"), TEXT("S:string = \"a\\{b\\}\\#\\<\\>\\&\\~ {X} <# c #> end\"\n") },
		{ TEXT("a string continued on the next line"), TEXT("S:string = \"a{\n}b\"\n") },
		{ TEXT("a string in an interpolation"), TEXT("S:string = \"{F(\"in\")}\"\n") },
		{ TEXT("a string of non-ASCII text with an interpolation"), TEXT("S:string = \"\u00E9\U0001F600{X}\u65E5\"; Y:int = 1\n") },
		{ TEXT("function, map, option and tuple types"), TEXT("F(G:type{_(:int):int}, M:[string]int, O:?int, T:tuple(int, float)):void = {}\n") },
		{ TEXT("a where clause"), TEXT("F(X:t where t:type):t = X\n") },
		{ TEXT("an attribute with arguments and a var with a specifier"), TEXT("a := class:\n    @editable{ToolTip := \"x\"}\n    var<private> X<public>:int = 0\n") },
		{ TEXT("declarations separated by semicolons with no space"), TEXT("X:int=1;Y:int=2\n") },
		{ TEXT("enums"), TEXT("e := enum{A, B}\nf := enum<open>:\n    C\n    D\n") },
		{ TEXT("calls, options, indexing and a named argument"), TEXT("F(A:[]int, O:?int)<decides>:int =\n    G(?Named := 1)\n    Y := option{A[0]}\n    O? + Y? + A.Length\n") },
		{ TEXT("a byte order mark alone"), TEXT("\uFEFF") },
		{ TEXT("a byte order mark before a class"), TEXT("\uFEFFa := class { X:int = 1 }\n") },
		{ TEXT("a non-ASCII identifier"), TEXT("caf\u00E9 := class { X:int = 1 }\n") },
		{ TEXT("a lambda"), TEXT("F():void =\n    G := (X:int):int => X + 1\n") },
		{ TEXT("a parenthesized list on lines"), TEXT("F(A:int,\n  B:int\n):int = A\n") },
		{ TEXT("a logic query and a pointer"), TEXT("F(var X:int):void =\n    set X = 1\n    Y := X^\n") },
	};

	for (const FText& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text.Text);
		if (!Root.IsSet())
		{
			AddInfo(FString::Printf(TEXT("'%s' does not parse; not checked."), Text.Name));
			continue;
		}

		const FSourceText Source{ FString(Text.Text) };
		FString Mismatch;
		const bool bVerified = IsSourceOfSnippet(Source, **Root, &Mismatch);
		TestTrue(*FString::Printf(TEXT("'%s' verifies against its own tree (%s):\n%s"), Text.Name, *Mismatch, *Visible(Text.Text)), bVerified);
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialOwnTree3Test, "MoreTextsVerifyAgainstTheirOwnTree")
bool FVerseCodeModelRegenerateAdversarialOwnTree3Test::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FText
	{
		const TCHAR* Name;

		FString Text;
	};

	const TArray<FText> Texts = {
		{ TEXT("an empty text"), TEXT("") },
		{ TEXT("only a line comment"), TEXT("# nothing here\n") },
		{ TEXT("only an indented comment"), TEXT("<#> nothing\n    here\n") },
		{ TEXT("only a block comment, not closed by the end of its line"), TEXT("<# nothing\nhere #>") },
		{ TEXT("a block comment after a value"), TEXT("X:int = 1 <# trailing #>\n") },
		{ TEXT("a block comment over a line break between two declarations"), TEXT("A:int = 1 <#\n#>\nB:int = 2\n") },
		{ TEXT("a block comment close with no open"), TEXT("X:int = 1 # c #> d\nY:int = 2\n") },
		{ TEXT("a block comment opened in a line comment and not closed on it"), TEXT("F():void =\n    X := 1 # c <# d\n    Y := 2 #> e\n    Z := 3\n") },
		{ TEXT("a lone CR and comments"), TEXT("# c\rX:int = 1 # d\rY:int = 2\r") },
		{ TEXT("non-ASCII comments before names on their lines"), TEXT("<# \u00E9\U0001F600 #> X:int = 1 # \u65E5\n<# \u00E9 #> Y:int = 2\n") },
		{ TEXT("a non-ASCII string before a name on its line"), TEXT("F(S:string, X:int):void = {}\nG():void = F(\"\U0001F600\u00E9\", 12)\n") },
		{ TEXT("a hash in a string"), TEXT("S:string = \"a # b\"\nT:int = 1\n") },
		{ TEXT("an escaped line break in a string"), TEXT("S:string = \"a\\nb\\r\\t\\\\\"\nT:int = 1\n") },
		{ TEXT("a binary int"), TEXT("X:int = 0b1010\n") },
		{ TEXT("an exponent with a plus"), TEXT("X:float = 1.0e+5\n") },
		{ TEXT("a percentage"), TEXT("X:float = 50.0%\n") },
		{ TEXT("concurrency blocks"), TEXT("F()<suspends>:void =\n    spawn{G()}\n    sync:\n        G()\n        H()\n    race{G(); H()}\n    branch:\n        G()\n") },
		{ TEXT("a case"), TEXT("F(X:int):string =\n    case (X):\n        1 => \"a\"\n        _ => \"b\"\n") },
		{ TEXT("a profile block"), TEXT("F():void =\n    profile(\"a\"):\n        G()\n") },
		{ TEXT("a using written with a dot"), TEXT("using. /Verse.org/Verse\nX:int = 1\n") },
		{ TEXT("an extension method"), TEXT("(X:int).Twice<public>():int = X + X\n") },
		{ TEXT("a tuple assignment"), TEXT("F():void =\n    var A:int = 0\n    var B:int = 0\n    set (A, B) = (1, 2)\n") },
		{ TEXT("negations"), TEXT("X:int = -(-1)\nY:float = 1.0 * -2.0\nZ:logic = not (A and B)\n") },
		{ TEXT("a module with a class"), TEXT("m<public> := module:\n    c<public> := class<internal>{}\n") },
		{ TEXT("a nested module path"), TEXT("m := module{ n := module{ X:int = 1 } }\n") },
		{ TEXT("an option chain"), TEXT("F(X:?c):int = X?.Y?.Z or 0\n") },
		{ TEXT("a lambda-like type"), TEXT("T := type{F(:int)<transacts>:void}\n") },
		{ TEXT("an external body"), TEXT("X:int = external {}\n") },
		{ TEXT("a non-ASCII identifier"), TEXT("Caf\u00E9:int = 1\n") },
		{ TEXT("a float range and unusual spacing"), TEXT("F( X : int ) : int =\n    for ( I:=0 .. X ) { I }\n    X\n") },
		{ TEXT("a string with a brace escape at its end"), TEXT("S:string = \"a\\{\"\nT:int = 1\n") },
		{ TEXT("an interpolation that holds a string with words"), TEXT("S:string = \"a {G(\"b c\", 1)} d\"\nT:int = 1\n") },
		{ TEXT("an array of floats with suffixes"), TEXT("X:[]float = array{1.0f64, 2e3, 0x1F, 7}\n") },
		{ TEXT("a set of an indexed member"), TEXT("F():void =\n    set A.B[0].C = 1\n    set A[1] += 2\n") },
		{ TEXT("an attribute before a specifier and a qualified attribute"), TEXT("c := class:\n    @editable X<public>:int = 1\n    @(/Verse.org/Simulation:)editable\n    Y:int = 2\n") },
		{ TEXT("a pointer and a query"), TEXT("F(P:^int, Q:?int)<decides>:int = P^ + Q?\n") },
		{ TEXT("comparison chains spelled with words between them"), TEXT("F(X:int)<decides>:void =\n    X > 0 and not X = 5 or X < -5\n    0 <= X\n") },
		{ TEXT("an at sign in a path and a version"), TEXT("using { /user@example.com/Proj/Sub }\nX:int = 1\n") },
	};

	int32 CheckedNum = 0;
	for (const FText& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text.Text);
		if (!Root.IsSet())
		{
			AddInfo(FString::Printf(TEXT("Skipped, does not parse: %s"), Text.Name));
			continue;
		}

		++CheckedNum;
		const FSourceText Source{ FString(Text.Text) };
		FString Mismatch;
		if (!IsSourceOfSnippet(Source, **Root, &Mismatch))
		{
			AddError(FString::Printf(TEXT("'%s' is not told to be the text its own tree was parsed from (%s):\n%s"), Text.Name, *Mismatch, *Visible(Text.Text)));
			continue;
		}

		// With no edit, the text as it is.
		FSnippetSplicer Splicer(Source);
		FString Result;
		TSet<const Verse::Vst::Node*> Reparsed;
		TestTrue(*FString::Printf(TEXT("'%s': no edit is applied"), Text.Name), Splicer.VerifyEditedText(**Root, Reparsed) && Splicer.Apply(Result));
		TestSameText(*this, FString::Printf(TEXT("'%s', with no edit"), Text.Name), Text.Text, Result);
	}

	AddInfo(FString::Printf(TEXT("%d texts checked."), CheckedNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialOwnTree4Test, "YetMoreTextsVerifyAgainstTheirOwnTree")
bool FVerseCodeModelRegenerateAdversarialOwnTree4Test::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FText
	{
		const TCHAR* Name;

		FString Text;
	};

	const TArray<FText> Texts = {
		{ TEXT("a live variable"), TEXT("F():void =\n    live X:int = 1\n") },
		{ TEXT("a var live"), TEXT("F():void =\n    var live X:int = 1\n") },
		{ TEXT("an at"), TEXT("A := B at C\n") },
		{ TEXT("an of"), TEXT("A := B of C\n") },
		{ TEXT("an is"), TEXT("A := B is C\n") },
		{ TEXT("a do and an until"), TEXT("F():void =\n    G() do { H() } until { K() }\n") },
		{ TEXT("an upon"), TEXT("F():void =\n    upon (X) { H() }\n") },
		{ TEXT("an arrow"), TEXT("T := int -> float\n") },
		{ TEXT("a lambda arrow"), TEXT("F():void =\n    G := X => X + 1\n") },
		{ TEXT("a subtype mark"), TEXT("F(X:subtype(c)):void = {}\nG(T:type, :T):void = {}\n") },
		{ TEXT("a string that holds only a comment"), TEXT("S:string = \"<# c #>\"\nT:int = 1\n") },
		{ TEXT("a string with an indented comment mark"), TEXT("S:string = \"a <#> b\"\nT:int = 1\n") },
		{ TEXT("a string with an empty interpolation"), TEXT("S:string = \"a{}b\"\nT:int = 1\n") },
		{ TEXT("a string with a comment in an interpolation"), TEXT("S:string = \"a{<# c #>}b { X <# d #> } e\"\nT:int = 1\n") },
		{ TEXT("a string with character codes"), TEXT("S:string = \"a{0o41}b{0u1F600}c\"\nT:int = 1\n") },
		{ TEXT("a string that ends with a backslash escape"), TEXT("S:string = \"a\\\\\"\nT:string = \"b\\\"\"\nU:int = 1\n") },
		{ TEXT("a string of two code units a character before a string"), TEXT("S:[]string = array{\"\U0001F600\", \"b\", \"\U0001F600\U0001F600 c\"}; T:int = 1\n") },
		{ TEXT("a name with an underscore and digits"), TEXT("_X1_2:int = 1\n__:int = 2\n") },
		{ TEXT("a path with a dash and a dot"), TEXT("using { /a.b-c/d_e }\nX:int = 1\n") },
		{ TEXT("a path as a value"), TEXT("P := /Verse.org/Verse\n") },
		{ TEXT("a qualified type and a qualified call"), TEXT("X:(/Verse.org/Verse:)int = (/Verse.org/Verse:)Max(1, 2)\n") },
		{ TEXT("a name qualified by a name"), TEXT("c := class(b):\n    (b:)X<override>:int = 1\n    F():int = (c:)X + (super:)G()\n") },
		{ TEXT("a float with an exponent and a suffix"), TEXT("X:float = 1.0e-5f64\nY:float = 1e5\n") },
		{ TEXT("a lone CR, then CRLF"), TEXT("a := class:\r\r\n    X:int = 1\r\n    Y:int = 2\r") },
		{ TEXT("a no-break space in a comment and in a string"), TEXT("X:string = \"a\u00A0b\" # c\u00A0d\nY:int = 1\n") },
		{ TEXT("a block comment that holds a quote"), TEXT("X:int = 1 <# \" #>\nY:string = \"<# not a comment? #>\"\n") },
		{ TEXT("a line comment that holds a quote, then a string with a hash"), TEXT("X:int = 1 # \"\nY:string = \"a \\# b\"\n") },
		{ TEXT("a char that is a quote, then a comment"), TEXT("X:char = '\"' # c\nY:char = '\\\\'\nZ:int = 1 # d\n") },
		{ TEXT("a char of two code units"), TEXT("X:char32 = '\U0001F600'\nY:int = 1\n") },
		{ TEXT("an indented comment under an indented comment"), TEXT("c := class:\n    <#> a\n        <#> b\n            c\n        d\n    X:int = 1\n") },
		{ TEXT("an indented comment mark after a hash"), TEXT("c := class:\n    X:int = 1 # a <#> b\n        Y:int = 2\n") },
		{ TEXT("an indented comment whose first line holds a block comment that runs on"), TEXT("c := class:\n    <#> a <# b\n    c #>\n    X:int = 1\n") },
		{ TEXT("a block comment in the indentation of an indented comment's lines"), TEXT("c := class:\n    X:int = 1 <#> a\n<# b #>    Y:int = 2\n") },
		{ TEXT("specifiers with arguments"), TEXT("c := class:\n    X<scoped{/a/b}>:int = 1\n    @editable{ToolTip := \"a b\", Categories := array{\"c d\"}}\n    Y<public><localizes>:int = 2\n") },
		{ TEXT("an empty tuple and unit"), TEXT("F():tuple() = ()\nG():void = {}\n") },
		{ TEXT("a set of an option and an array element"), TEXT("F():void =\n    set X?.Y = 1\n    if (set A[0] = 2) {}\n") },
		{ TEXT("an operator at a line's end and a continuation"), TEXT("F():int =\n    X +\n        Y *\n        2\n") },
		{ TEXT("an ampersand"), TEXT("F():void =\n    G(&X)\n") },
		{ TEXT("a compare chain"), TEXT("F()<decides>:void =\n    0 <= X < 10 <> Y\n") },
		{ TEXT("a tab between a name and its type"), TEXT("c := class:\n\tX\t:\tint\t=\t1\n") },
	};

	int32 CheckedNum = 0;
	for (const FText& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text.Text);
		if (!Root.IsSet())
		{
			UE_LOGF(LogVerseCodeModel, Display, "Adversarial: skipped, does not parse: %ls", Text.Name);
			continue;
		}

		++CheckedNum;
		const FSourceText Source{ FString(Text.Text) };
		FString Mismatch;
		if (!IsSourceOfSnippet(Source, **Root, &Mismatch))
		{
			AddError(FString::Printf(TEXT("'%s' is not told to be the text its own tree was parsed from (%s):\n%s"), Text.Name, *Mismatch, *Visible(Text.Text)));
			continue;
		}

		// With no edit, the text as it is.
		FSnippetSplicer Splicer(Source);
		FString Result;
		TSet<const Verse::Vst::Node*> Reparsed;
		TestTrue(*FString::Printf(TEXT("'%s': no edit is applied"), Text.Name), Splicer.VerifyEditedText(**Root, Reparsed) && Splicer.Apply(Result));
		TestSameText(*this, FString::Printf(TEXT("'%s', with no edit"), Text.Name), Text.Text, Result);
	}

	UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %d texts checked against their own tree.", CheckedNum);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialStaleTextTest, "StaleText")
bool FVerseCodeModelRegenerateAdversarialStaleTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Compiled =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    Name<public>:string = \"a\"\n");

	// A literal made longer at the end of its line moves no identifier.
	const FString OnDisk = Compiled.Replace(TEXT("= 1\n"), TEXT("= 100\n"));

	// The splicer alone, over the tree of one text and the characters of the other.
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Compiled);
		if (TestTrue(TEXT("The compiled text parses"), Root.IsSet()))
		{
			const FSourceText Source{ FString(OnDisk) };
			const bool bVerified = IsSourceOfSnippet(Source, **Root);
			TestFalse(TEXT("A text whose int literal was made longer since the build is told from the text the tree was parsed from"), bVerified);

			const Verse::Vst::Node* Literal = FindFirstNode(**Root, Verse::Vst::NodeType::IntLiteral);
			if (bVerified && TestNotNull(TEXT("The tree has an int literal"), Literal))
			{
				FSnippetSplicer Splicer(Source);
				FString Written;
				if (Splicer.ReplaceAtom(*Literal, TEXTVIEW("7")) && Splicer.Apply(Written))
				{
					TestSameText(*this, TEXT("Count set to 7 in the text as it is on disk"), Compiled.Replace(TEXT("= 1\n"), TEXT("= 7\n")), Written);
				}
			}
		}
	}

	// Other changes that move no identifier: each is to be told, or the edit made after it is to land where it belongs.
	struct FChange
	{
		const TCHAR* Name;

		const TCHAR* From;

		const TCHAR* To;

		/** What the edit made after the change is expected to write in place of To. */
		const TCHAR* Edited;

		TFunction<bool(FSnippetSplicer&, const Verse::Vst::Snippet&)> Edit;
	};

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Ratio<public>:float = 1.5\n")
		TEXT("    Items<public>:[]int = array{1, 2}\n")
		TEXT("    Name<public>:string = \"a\"\n");

	const TArray<FChange> Changes = {
		{ TEXT("a float literal made longer"), TEXT("= 1.5\n"), TEXT("= 1.25\n"), TEXT("= 3.0\n"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root) { return Splicer.ReplaceAtom(*FindFirstNode(Root, Verse::Vst::NodeType::FloatLiteral), TEXTVIEW("3.0")); } },
	};

	for (const FChange& Change : Changes)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Fixture);
		const FString Changed = Fixture.Replace(Change.From, Change.To, ESearchCase::CaseSensitive);
		if (!TestTrue(TEXT("The fixture parses"), Root.IsSet()) || !TestTrue(TEXT("The fixture is changed"), Changed != Fixture))
		{
			continue;
		}

		const FSourceText Source{ FString(Changed) };
		if (!IsSourceOfSnippet(Source, **Root))
		{
			continue;
		}

		FSnippetSplicer Splicer(Source);
		FString Written;
		if (!Change.Edit(Splicer, **Root) || !Splicer.Apply(Written))
		{
			continue;
		}

		TestSameText(*this, FString::Printf(TEXT("%s since the build is not told, and the edit made after it"), Change.Name), Fixture.Replace(Change.From, Change.Edited, ESearchCase::CaseSensitive), Written);
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialStaleNameTest, "StaleTextThatMovesNoName")
bool FVerseCodeModelRegenerateAdversarialStaleNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FChange
	{
		const TCHAR* Name;

		FString Compiled;

		const TCHAR* From;

		const TCHAR* To;

		/** An edit of the model the build made, written into the text as it is now. */
		TFunction<bool(FSnippetSplicer&, const Verse::Vst::Snippet&)> Edit;
	};

	const FString Fixture =
		TEXT("c := class:\n")
		TEXT("    A:int =  1   \n")
		TEXT("    B:[]logic = array{true}\n")
		TEXT("    C:int = 3\n");

	const TArray<FChange> Changes = {
		{ TEXT("a member commented out with a # in its indentation"), Fixture, TEXT("    A:int =  1   \n"), TEXT("#   A:int =  1   \n"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root) { return Splicer.ReplaceAtom(*FindFirstNode(Root, Verse::Vst::NodeType::IntLiteral), TEXTVIEW("7")); } },
		{ TEXT("an int made negative in the blank before it"), Fixture, TEXT("=  1"), TEXT("= -1"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root) { return Splicer.ReplaceAtom(*FindFirstNode(Root, Verse::Vst::NodeType::IntLiteral), TEXTVIEW("7")); } },
		{ TEXT("a specifier added to the class"), Fixture, TEXT("class:"), TEXT("class<final>:"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root) { return Splicer.AppendSpecifier(*FindIdentifier(Root, TEXT("class")), TEXTVIEW("final")); } },
	};

	for (const FChange& Change : Changes)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Change.Compiled);
		const FString Changed = Change.Compiled.Replace(Change.From, Change.To, ESearchCase::CaseSensitive);
		if (!TestTrue(TEXT("The fixture parses"), Root.IsSet()) || !TestTrue(*FString::Printf(TEXT("'%s': the fixture is changed"), Change.Name), Changed != Change.Compiled))
		{
			continue;
		}

		// The writer checks in two steps: the whole text against the tree, then what the edit lands in against a new
		// parse of it.
		const FSourceText Source{ FString(Changed) };
		bool bVerified = IsSourceOfSnippet(Source, **Root);

		FString Written = TEXT("(the edit is refused)");
		if (bVerified)
		{
			FSnippetSplicer Splicer(Source);
			FString Spliced;
			TSet<const Verse::Vst::Node*> Reparsed;
			if (Change.Edit(Splicer, **Root))
			{
				bVerified = Splicer.VerifyEditedText(**Root, Reparsed);
				if (bVerified && Splicer.Apply(Spliced))
				{
					Written = MoveTemp(Spliced);
				}
			}
		}

		TestFalse(*FString::Printf(TEXT("'%s' since the build is told from the text the tree was parsed from. The text as it is now:\n%s\nAn edit made after it writes:\n%s"), Change.Name, *Visible(Changed), *Visible(Written)), bVerified);
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialStaleCharacterTest, "EveryCharacterChangedSinceTheBuild")
bool FVerseCodeModelRegenerateAdversarialStaleCharacterTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Compiled =
		TEXT("using { /Verse.org/Verse }  \n")
		TEXT("\n")
		TEXT("c  :=  class  ( b )  :  \n")
		TEXT("    A  :  int  =  1   \n")
		TEXT("    B  :  [] int  =  array { 1 , 2 }   \n")
		TEXT("    F ( X : int )  :  int  =  X  +  1   \n")
		TEXT("    G ( )  :  void  =  { }   \n")
		TEXT("  \n")
		TEXT("d  :=  class  { }  \n");

	struct FEdit
	{
		const TCHAR* Name;

		TFunction<bool(FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)> Make;
	};

	const auto FindIntLiteral = [](const Verse::Vst::Node* Node)
	{
		while (Node != nullptr && Node->GetElementType() != Verse::Vst::NodeType::IntLiteral)
		{
			Node = Node->GetChildCount() > 0 ? &*Node->GetChildren()[Node->GetChildCount() - 1] : nullptr;
		}

		return Node;
	};

	const TArray<FEdit> Edits = {
		{ TEXT("a literal is respelled"), [FindIntLiteral](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Literal = FindIntLiteral(FindDefinition(Root, TEXT("A")));
				return Literal != nullptr && Splicer.ReplaceAtom(*Literal, TEXTVIEW("7"));
			} },
		{ TEXT("a specifier is added"), [](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Name = FindIdentifier(Root, TEXT("A"));
				return Name != nullptr && Splicer.AppendSpecifier(*Name, TEXTVIEW("public"));
			} },
		{ TEXT("a member is made a var"), [](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Name = FindIdentifier(Root, TEXT("A"));
				return Name != nullptr && Splicer.MakeVar(*Name);
			} },
	};

	const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Compiled);
	if (!TestTrue(TEXT("The fixture parses"), Root.IsSet()))
	{
		return false;
	}

	const FStringView Punctuation = TEXTVIEW(";,-(){}:#<>@=\".?^&|[]'!*/+");

	int32 ChangedNum = 0;
	int32 TakenNum = 0;
	int32 EditNum = 0;
	int32 SplicedNum = 0;
	int32 WrongNum = 0;
	for (int32 Offset = 0; Offset < Compiled.Len(); ++Offset)
	{
		const TCHAR Char = Compiled[Offset];
		if (FChar::IsAlnum(Char) || Char == TEXT('\n') || Char == TEXT('_'))
		{
			continue;
		}

		// A blank is made each punctuation character; a punctuation character is made a blank.
		const FStringView Replacements = Char == TEXT(' ') ? Punctuation : TEXTVIEW(" ");
		for (const TCHAR Replacement : Replacements)
		{
			FString Changed = Compiled;
			Changed[Offset] = Replacement;
			++ChangedNum;

			// A text that does not parse is no text the model can be asked to compare with.
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ChangedRoot = Private::ParseVerseText(Changed);
			const FSourceText Source{ FString(Changed) };
			if (!ChangedRoot.IsSet() || !IsSourceOfSnippet(Source, **Root))
			{
				continue;
			}

			++TakenNum;
			for (const FEdit& Edit : Edits)
			{
				++EditNum;

				FSnippetSplicer Splicer(Source);
				TSet<const Verse::Vst::Node*> Reparsed;
				FString Result;
				if (!Edit.Make(Splicer, **Root) || !Splicer.VerifyEditedText(**Root, Reparsed) || !Splicer.Apply(Result))
				{
					continue;
				}

				++SplicedNum;

				FSnippetSplicer FreshSplicer(Source);
				FString FreshResult;
				const bool bFreshSpliced = Edit.Make(FreshSplicer, **ChangedRoot) && FreshSplicer.Apply(FreshResult);

				// What the text as it is now no longer declares cannot be edited in it: the change is outside what is
				// edited, and is copied through as it is.
				if (!bFreshSpliced)
				{
					continue;
				}

				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ResultRoot = Private::ParseVerseText(Result);
				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> FreshResultRoot = Private::ParseVerseText(FreshResult);

				FString Problem;
				if (!ResultRoot.IsSet() && FreshResultRoot.IsSet())
				{
					Problem = TEXT("what is written does not parse");
				}
				else if (ResultRoot.IsSet() && FreshResultRoot.IsSet() && GetMeaning(**ResultRoot) != GetMeaning(**FreshResultRoot))
				{
					Problem = TEXT("what is written does not mean what the same edit gives with the tree of the text as it is now");
				}

				if (!Problem.IsEmpty() && WrongNum++ < 30)
				{
					AddError(FString::Printf(TEXT("'%s', after the character %d was made '%c': %s.\nThe text as it is now:\n%s\nWritten:\n%s\nWith the tree of the text as it is now:\n%s"),
						Edit.Name, Offset, Replacement, *Problem, *Visible(Changed), *Visible(Result), *Visible(FreshResult)));
				}
			}
		}
	}

	UE_LOGF(LogVerseCodeModel, Display, "Adversarial: %d texts changed in one character, %d of which parse and pass the check of the whole text; %d edits made in those, %d written, %d wrong.",
		ChangedNum, TakenNum, EditNum, SplicedNum, WrongNum);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialBlockCommentTest, "BlockCommentBesideMember")
bool FVerseCodeModelRegenerateAdversarialBlockCommentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString BeforeFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    <# first #> Count<public>:int = 1\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        X + X\n");

	const FString AfterFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1 <# one #>\n")
		TEXT("    Name<public>:string = \"a\" # the name\n")
		TEXT("    # About Ratio.\n")
		TEXT("    Ratio<public>:float = 1.5\n")
		TEXT("    Last<public>:logic = false\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is added after a function, in a body one member of which follows a block comment"), BeforeFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("        X + X\n"), TEXT("        X + X\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a field is added to a body one member of which is followed by a block comment"), AfterFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a function is added to a body one member of which is followed by a block comment"), AfterFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n") } } });

	Cases.Add({ TEXT("a field is removed before the comment of the next one, in a body one member of which is followed by a block comment"), AfterFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Name")).bOk; },
		{ { TEXT("    Name<public>:string = \"a\" # the name\n"), TEXT("") } } });

	Cases.Add({ TEXT("the member followed by a block comment is removed"), AfterFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1 <# one #>\n"), TEXT("") } } });

	const FString AboveFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    <# About Name,\n")
		TEXT("       on two lines. #>\n")
		TEXT("    Name<public>:string = \"a\"\n")
		TEXT("    Last<public>:logic = false\n");

	Cases.Add({ TEXT("a field is removed under a block comment about it"), AboveFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Name")).bOk; },
		{ { TEXT("    <# About Name,\n       on two lines. #>\n    Name<public>:string = \"a\"\n"), TEXT("") } } });

	const FString OnlyCommentFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    # Nothing yet.\n")
		TEXT("\n")
		TEXT("av_other<public> := class {\n")
		TEXT("    # Nothing yet either.\n")
		TEXT("}\n");

	Cases.Add({ TEXT("a field is added to a colon body holding only a comment"), OnlyCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    # Nothing yet.\n"), TEXT("    # Nothing yet.\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a field is added to a braced body holding only a comment line"), OnlyCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_other")); },
		{ { TEXT("    # Nothing yet either.\n"), TEXT("    # Nothing yet either.\n    Added<public>:int = 5\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialStringElementsTest, "StringElements")
bool FVerseCodeModelRegenerateAdversarialStringElementsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Names<public>:[]string = array{\"a\", \"b\"}\n")
		TEXT("    Count<public>:int = 1\n");

	const FString LinesFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Names<public>:[]string = array{\n")
		TEXT("        \"a\",\n")
		TEXT("        \"b\"\n")
		TEXT("    }\n")
		TEXT("    Count<public>:int = 1\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a string element is added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->AddElement().IsValid() && Names->TrySetElementValue<FVerseCodeModelStringValue>(2, FString(TEXT("c")));
		},
		{ { TEXT("\"b\"}"), TEXT("\"b\", \"c\"}") } } });

	Cases.Add({ TEXT("every string element is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->RemoveElementAt(1) && Names->RemoveElementAt(0);
		},
		{ { TEXT("array{\"a\", \"b\"}"), TEXT("array{}") } } });

	Cases.Add({ TEXT("the first string element is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->RemoveElementAt(0);
		},
		{ { TEXT("array{\"a\", \"b\"}"), TEXT("array{\"b\"}") } } });

	Cases.Add({ TEXT("the last string element is removed and another added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->RemoveElementAt(1) && Names->AddElement().IsValid() && Names->TrySetElementValue<FVerseCodeModelStringValue>(1, FString(TEXT("c")));
		},
		{ { TEXT("array{\"a\", \"b\"}"), TEXT("array{\"a\", \"c\"}") } } });

	Cases.Add({ TEXT("a string element is added to a list written one item a line"), LinesFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->AddElement().IsValid() && Names->TrySetElementValue<FVerseCodeModelStringValue>(2, FString(TEXT("c")));
		},
		{ { TEXT("        \"b\"\n"), TEXT("        \"b\",\n        \"c\"\n") } } });

	Cases.Add({ TEXT("the last string element is removed from a list written one item a line"), LinesFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Names = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Names"));
			return Names.IsValid() && Names->RemoveElementAt(1);
		},
		{ { TEXT("        \"a\",\n        \"b\"\n"), TEXT("        \"a\"\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialCommentsInListsTest, "CommentsInLists")
bool FVerseCodeModelRegenerateAdversarialCommentsInListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString LineFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Items<public>:[]int = array{1, <# two #> 2 <# still two #>, 3}\n");

	const FString LinesFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Items<public>:[]int = array{\n")
		TEXT("        1, # one\n")
		TEXT("        2, # two\n")
		TEXT("        3 # three\n")
		TEXT("    }\n");

	const FString PartFixture =
		TEXT("av_part<public> := struct:\n")
		TEXT("    Width<public>:int = 1\n")
		TEXT("    Depth<public>:int = 2\n")
		TEXT("\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Part<public>:av_part = av_part{\n")
		TEXT("        Width := 3, # the width\n")
		TEXT("        Depth := 4\n")
		TEXT("    }\n");

	const auto GetItems = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Items"));
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the element before a block comment is removed"), LineFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(0).bOk; },
		{ { TEXT("array{1, <#"), TEXT("array{<#") } } });

	Cases.Add({ TEXT("the element after a block comment is removed"), LineFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(2).bOk; },
		{ { TEXT("#>, 3}"), TEXT("#>}") } } });

	Cases.Add({ TEXT("the last element is removed from a list of commented lines"), LinesFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(2).bOk; },
		{ { TEXT("        2, # two\n        3 # three\n"), TEXT("        2 # two\n") } } });

	Cases.Add({ TEXT("the first element is removed from a list of commented lines"), LinesFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(0).bOk; },
		{ { TEXT("        1, # one\n"), TEXT("") } } });

	Cases.Add({ TEXT("an element is added to a list of commented lines"), LinesFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = GetItems(Scope);
			return Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(3, 9);
		},
		{ { TEXT("        3 # three\n"), TEXT("        3, # three\n        9\n") } } });

	Cases.Add({ TEXT("the last argument is removed after a commented one"), PartFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 2);
		},
		{ { TEXT("        Width := 3, # the width\n        Depth := 4\n"), TEXT("        Width := 3 # the width\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialNoFinalLineBreakTest, "NoFinalLineBreak")
bool FVerseCodeModelRegenerateAdversarialNoFinalLineBreakTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("  Count<public>:int = 1\n")
		TEXT("  Name<public>:string = \"a\"");

	const FString NestedFixture =
		TEXT("av_part<public> := struct:\n")
		TEXT("  Width<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("  Count<public>:int = 1\n")
		TEXT("  Part<public>:av_part = av_part:\n")
		TEXT("    Width := 3");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the last field is removed and another added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Name")) && AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("  Name<public>:string = \"a\""), TEXT("  Added<public>:int = 5") } } });

	Cases.Add({ TEXT("every field is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("av_subject"));
			return Subject->RemoveField(TEXT("Name")) && Subject->RemoveField(TEXT("Count"));
		},
		{ { TEXT("class:\n  Count<public>:int = 1\n  Name<public>:string = \"a\""), TEXT("class {}") } } });

	Cases.Add({ TEXT("a field is added after an archetype that ends the text"), NestedFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Width := 3"), TEXT("    Width := 3\n  Added<public>:int = 5") } } });

	Cases.Add({ TEXT("an argument and a field are added where the text ends"), NestedFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 1) && AddIntField(Scope, TEXT("av_subject"));
		},
		{ { TEXT("av_part:\n    Width := 3"), TEXT("av_part {}\n  Added<public>:int = 5") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialFunctionCommentsTest, "FunctionComments")
bool FVerseCodeModelRegenerateAdversarialFunctionCommentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    # About Twice.\n")
		TEXT("    Twice<public>(X:int):int = # doubles\n")
		TEXT("        X + X\n")
		TEXT("        # End of Twice.\n")
		TEXT("    Next<public>:int = 2\n")
		TEXT("    Last<public>:logic = false\n");

	const FString LastFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        X + X\n")
		TEXT("        # End of Twice.\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the field after a function ending in a comment is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Next")).bOk; },
		{ { TEXT("    Next<public>:int = 2\n"), TEXT("") } } });

	Cases.Add({ TEXT("a function ending in a comment is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveFunction(TEXT("Twice")).bOk; },
		{ { TEXT("    # About Twice.\n    Twice<public>(X:int):int = # doubles\n        X + X\n        # End of Twice.\n"), TEXT("") } } });

	Cases.Add({ TEXT("a field is added after a function ending in a comment"), LastFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("        # End of Twice.\n"), TEXT("        # End of Twice.\n    Added<public>:int = 5\n") } } });

	const FString BracesFixture =
		TEXT("av_subject<public> := class\r\n")
		TEXT("{\r\n")
		TEXT("\tTwice<public>(X:int):int =\r\n")
		TEXT("\t\tX + X\r\n")
		TEXT("\r\n")
		TEXT("\tBraced<public>(X:int):int = { X + X }\r\n")
		TEXT("}\r\n");

	Cases.Add({ TEXT("tabs and CRLF: a function body is replaced"), BracesFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Twice = FindClass(Scope, TEXT("av_subject"))->GetMutableFunction(TEXT("Twice")).Pin();
			return Twice.IsValid() && Twice->SetBodyText(TEXT("X * 2"));
		},
		{ { TEXT("\t\tX + X\r\n"), TEXT("\t\tX * 2\r\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialClassAttributesTest, "ClassAttributes")
bool FVerseCodeModelRegenerateAdversarialClassAttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("@attribscope_class\n")
		TEXT("av_marker<public> := class<computes>(attribute) {}\n")
		TEXT("\n")
		TEXT("@attribscope_class\n")
		TEXT("av_tagged<public> := class<computes>(attribute) {}\n")
		TEXT("\n")
		TEXT("# About av_plain.\n")
		TEXT("@av_marker\n")
		TEXT("av_plain<public> := class {}\n")
		TEXT("\n")
		TEXT("@av_marker @av_tagged\n")
		TEXT("av_both<public> := class {}\n")
		TEXT("\n")
		TEXT("@av_marker av_inline<public> := class {}\n")
		TEXT("\n")
		TEXT("# About av_target.\n")
		TEXT("av_target<public> := class {} # trailing\n")
		TEXT("\n")
		TEXT("av_outer<public> := module:\n")
		TEXT("    av_nested<public> := class {}\n")
		TEXT("    av_after<public> := class {}\n");

	const auto EpicPath = [](const TCHAR* Name)
	{
		return FVerseCodeModelTestScope::MakeTestVersePath(Name, EVerseCodeModelTestRoot::Epic);
	};

	const auto Find = [EpicPath](const FVerseCodeModelTestScope& Scope, const TCHAR* Name)
	{
		return Scope.GetCodeModel().FindClass(EpicPath(Name)).Pin();
	};

	const auto MakeCase = [](const TCHAR* Name, const FString& CaseFixture, TFunction<bool(const FVerseCodeModelTestScope&)> Edit, TArray<FTextChange> Changes)
	{
		return FCase{ Name, CaseFixture, MoveTemp(Edit), MoveTemp(Changes), /*bCompiles*/ true, TEXT("av_target"), EVerseCodeModelTestRoot::Epic };
	};

	TArray<FCase> Cases;

	Cases.Add(MakeCase(TEXT("an attribute is added under a comment line"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_target"))->AddAttribute(EpicPath(TEXT("av_marker"))).bOk; },
		{ { TEXT("av_target<public>"), TEXT("@av_marker\nav_target<public>") } }));

	Cases.Add(MakeCase(TEXT("two attributes are added"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_target"))->AddAttribute(EpicPath(TEXT("av_marker"))) && Find(Scope, TEXT("av_target"))->AddAttribute(EpicPath(TEXT("av_tagged"))); },
		{ { TEXT("av_target<public>"), TEXT("@av_marker\n@av_tagged\nav_target<public>") } }));

	Cases.Add(MakeCase(TEXT("an attribute is added under another"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_plain"))->AddAttribute(EpicPath(TEXT("av_tagged"))).bOk; },
		{ { TEXT("@av_marker\nav_plain"), TEXT("@av_marker\n@av_tagged\nav_plain") } }));

	Cases.Add(MakeCase(TEXT("an attribute is added to a class with one on its line"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_inline"))->AddAttribute(EpicPath(TEXT("av_tagged"))).bOk; },
		{ { TEXT("@av_marker av_inline"), TEXT("@av_marker @av_tagged av_inline") } }));

	Cases.Add(MakeCase(TEXT("an attribute is added to a class in a module"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_outer/av_nested"))->AddAttribute(EpicPath(TEXT("av_marker"))).bOk; },
		{ { TEXT("    av_nested<public>"), TEXT("    @av_marker\n    av_nested<public>") } }));

	Cases.Add(MakeCase(TEXT("the first of two attributes on a line is removed"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_both"))->RemoveAttribute(EpicPath(TEXT("av_marker"))).bOk; },
		{ { TEXT("@av_marker @av_tagged\n"), TEXT("@av_tagged\n") } }));

	Cases.Add(MakeCase(TEXT("the second of two attributes on a line is removed"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_both"))->RemoveAttribute(EpicPath(TEXT("av_tagged"))).bOk; },
		{ { TEXT("@av_marker @av_tagged\n"), TEXT("@av_marker\n") } }));

	Cases.Add(MakeCase(TEXT("both attributes on a line are removed"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_both"))->RemoveAttribute(EpicPath(TEXT("av_marker"))) && Find(Scope, TEXT("av_both"))->RemoveAttribute(EpicPath(TEXT("av_tagged"))); },
		{ { TEXT("@av_marker @av_tagged\n"), TEXT("") } }));

	Cases.Add(MakeCase(TEXT("an attribute written on its class's line is removed"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_inline"))->RemoveAttribute(EpicPath(TEXT("av_marker"))).bOk; },
		{ { TEXT("@av_marker av_inline"), TEXT("av_inline") } }));

	Cases.Add(MakeCase(TEXT("an attribute is swapped for another"), Fixture,
		[Find, EpicPath](const FVerseCodeModelTestScope& Scope) { return Find(Scope, TEXT("av_plain"))->RemoveAttribute(EpicPath(TEXT("av_marker"))) && Find(Scope, TEXT("av_plain"))->AddAttribute(EpicPath(TEXT("av_tagged"))); },
		{ { TEXT("@av_marker\nav_plain"), TEXT("@av_tagged\nav_plain") } }));

	Cases.Add(MakeCase(TEXT("a class with an attribute and a comment is removed"), Fixture,
		[EpicPath](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(EpicPath(TEXT("av_plain"))).bOk; },
		{ { TEXT("# About av_plain.\n@av_marker\nav_plain<public> := class {}\n\n"), TEXT("") } }));

	Cases.Add(MakeCase(TEXT("the class above a commented one is removed"), Fixture,
		[EpicPath](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(EpicPath(TEXT("av_inline"))).bOk; },
		{ { TEXT("@av_marker av_inline<public> := class {}\n\n"), TEXT("") } }));

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialCommentAboveNextTest, "CommentAboveNextMember")
bool FVerseCodeModelRegenerateAdversarialCommentAboveNextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("using { /Verse.org/Simulation }\n")
		TEXT("\n")
		TEXT("av_first<public> := class {}\n")
		TEXT("# About av_subject.\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    # About Plain.\n")
		TEXT("    Plain<public>:int = 0\n")
		TEXT("    @editable\n")
		TEXT("    Marked<public>:int = 2\n")
		TEXT("    # About Twice.\n")
		TEXT("    Twice<public>(X:int):int =\n")
		TEXT("        X + X\n")
		TEXT("    # About Last.\n")
		TEXT("    Last<public>:logic = false\n")
		TEXT("# About av_tail.\n")
		TEXT("av_tail<public> := class {}\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is removed above the comment of the next one"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("") } } });

	Cases.Add({ TEXT("a field with an attribute is removed above the comment of the next one"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Marked")).bOk; },
		{ { TEXT("    @editable\n    Marked<public>:int = 2\n"), TEXT("") } } });

	Cases.Add({ TEXT("a function is removed above the comment of the next member"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveFunction(TEXT("Twice")).bOk; },
		{ { TEXT("    # About Twice.\n    Twice<public>(X:int):int =\n        X + X\n"), TEXT("") } } });

	Cases.Add({ TEXT("a class is removed above the comment of the next one"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_first"))).bOk; },
		{ { TEXT("av_first<public> := class {}\n"), TEXT("") } } });

	Cases.Add({ TEXT("the last field is removed above the comment of the next class"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Last")).bOk; },
		{ { TEXT("    # About Last.\n    Last<public>:logic = false\n"), TEXT("") } } });

	Cases.Add({ TEXT("a field is added above the comment of the next class"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Added<public>:int = 5\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialEveryItemTest, "EveryItemRemoved")
bool FVerseCodeModelRegenerateAdversarialEveryItemTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class: # the subject\n")
		TEXT("    # Only one member.\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_line<public> := class{Count<public>:int=1; Name<public>:string=\"a\"}\n")
		TEXT("\n")
		TEXT("av_other<public> := class {}\n");

	const FString TwoClassesFixture =
		TEXT("av_subject<public> := class {}\n")
		TEXT("\n")
		TEXT("av_other<public> := class {}\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the only member of a commented colon body is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("class: # the subject\n    # Only one member.\n    Count<public>:int = 1\n"), TEXT("class {} # the subject\n") } } });

	Cases.Add({ TEXT("the only member of a commented colon body is removed and another added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")) && AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    # Only one member.\n    Count<public>:int = 1\n"), TEXT("    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("the last member, a string, is removed from a class written on one line"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_line"))->RemoveField(TEXT("Name")).bOk; },
		{ { TEXT("class{Count<public>:int=1; Name<public>:string=\"a\"}"), TEXT("class{Count<public>:int=1}") } } });

	Cases.Add({ TEXT("every member is removed from a class written on one line"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_line"))->RemoveField(TEXT("Name")) && FindClass(Scope, TEXT("av_line"))->RemoveField(TEXT("Count")); },
		{ { TEXT("class{Count<public>:int=1; Name<public>:string=\"a\"}"), TEXT("class{}") } } });

	Cases.Add({ TEXT("every member is removed from a class written on one line and another added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_line"))->RemoveField(TEXT("Name")) && FindClass(Scope, TEXT("av_line"))->RemoveField(TEXT("Count")) && AddIntField(Scope, TEXT("av_line")); },
		{ { TEXT("class{Count<public>:int=1; Name<public>:string=\"a\"}"), TEXT("class{Added<public>:int = 5}") } } });

	Cases.Add({ TEXT("every class of a file is removed"), TwoClassesFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			// Found first: a removed class is regenerated only when it was open.
			return FindClass(Scope, TEXT("av_subject")).IsValid()
				&& Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_other")))
				&& Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_subject")));
		},
		{ { TEXT("av_subject<public> := class {}\n\nav_other<public> := class {}\n"), TEXT("") } }, /*bCompiles*/ false });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialUsingsTest, "Usings")
bool FVerseCodeModelRegenerateAdversarialUsingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString CommentedFixture =
		TEXT("using { /Verse.org/Random } # dice\r\n")
		TEXT("# Right under the usings.\r\n")
		TEXT("av_subject<public> := class:\r\n")
		TEXT("    Count<public>:int = 1\r\n");

	const FString BlankFirstFixture =
		TEXT("\n")
		TEXT("# The header of the file.\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n");

	const auto AddEditableField = [](const FVerseCodeModelTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelField> Added = FindClass(Scope, TEXT("av_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
		return Added.IsValid() && Added->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable")));
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a using is added after one with a comment, in a CRLF file"), CommentedFixture, AddEditableField,
		{
			{ TEXT("# dice\r\n"), TEXT("# dice\r\nusing { /Verse.org/Simulation }\r\n") },
			{ TEXT("    Count<public>:int = 1\r\n"), TEXT("    Count<public>:int = 1\r\n    @editable\r\n    Added<public>:int = 5\r\n") },
		} });

	Cases.Add({ TEXT("a using is added to a file that starts with a blank line"), BlankFirstFixture, AddEditableField,
		{
			{ TEXT("\n# The header of the file.\n"), TEXT("using { /Verse.org/Simulation }\n\n# The header of the file.\n") },
			{ TEXT("    Count<public>:int = 1\n"), TEXT("    Count<public>:int = 1\n    @editable\n    Added<public>:int = 5\n") },
		} });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialNestedListsTest, "NestedLists")
bool FVerseCodeModelRegenerateAdversarialNestedListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FScopedRegenerateBySplicing Splicing(true);

	const FString Fixture =
		TEXT("av_part<public> := struct:\n")
		TEXT("    Width<public>:int = 1\n")
		TEXT("    Depth<public>:int = 2\n")
		TEXT("    Label<public>:string = \"x\"\n")
		TEXT("\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Part<public>:av_part = av_part{Label := \"p\"}\n")
		TEXT("    Parts<public>:[]av_part = array{av_part{}, av_part{Width := 2}}\n")
		TEXT("    Spread<public>:[]av_part = array{\n")
		TEXT("        av_part{Width := 5},\n")
		TEXT("        av_part:\n")
		TEXT("            Width := 6\n")
		TEXT("            Label := \"q\"\n")
		TEXT("    }\n")
		TEXT("    Last<public>:logic = false\n");

	const auto GetArray = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FieldName)
	{
		return FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), FieldName);
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("an argument is added after a string argument"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 5);
		},
		{ { TEXT("Label := \"p\"}"), TEXT("Label := \"p\", Depth := 5}") } } });

	Cases.Add({ TEXT("the only argument, a string, is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Part = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Part"));
			return Part.IsValid() && Part->TrySetElementValueByName<FVerseCodeModelStringValue>(TEXT("Label"), FString(TEXT("x")));
		},
		{ { TEXT("av_part{Label := \"p\"}"), TEXT("av_part{}") } } });

	Cases.Add({ TEXT("arguments are added to both elements and an element is added"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Parts = GetArray(Scope, TEXT("Parts"));
			const TSharedPtr<FVerseCodeModelArchetypeValue> First = FindElement<FVerseCodeModelArchetypeValue>(Parts, 0);
			const TSharedPtr<FVerseCodeModelArchetypeValue> Second = FindElement<FVerseCodeModelArchetypeValue>(Parts, 1);
			return First.IsValid() && Second.IsValid()
				&& First->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 7)
				&& Second->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 8)
				&& Parts->AddElement().IsValid();
		},
		{ { TEXT("array{av_part{}, av_part{Width := 2}}"), TEXT("array{av_part{Depth := 7}, av_part{Width := 2, Depth := 8}, av_part {}}") } } });

	Cases.Add({ TEXT("the last element is removed and an argument added to the first"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Parts = GetArray(Scope, TEXT("Parts"));
			const TSharedPtr<FVerseCodeModelArchetypeValue> First = FindElement<FVerseCodeModelArchetypeValue>(Parts, 0);
			return First.IsValid() && First->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 7) && Parts->RemoveElementAt(1);
		},
		{ { TEXT("array{av_part{}, av_part{Width := 2}}"), TEXT("array{av_part{Depth := 7}}") } } });

	Cases.Add({ TEXT("an argument is added to an archetype written with a colon inside a list of lines"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Second = FindElement<FVerseCodeModelArchetypeValue>(GetArray(Scope, TEXT("Spread")), 1);
			return Second.IsValid() && Second->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Depth"), 8);
		},
		{ { TEXT("            Label := \"q\"\n"), TEXT("            Label := \"q\"\n            Depth := 8\n") } } });

	Cases.Add({ TEXT("the last element, written with a colon, is removed from a list of lines"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Spread"))->RemoveElementAt(1).bOk; },
		{ { TEXT("        av_part{Width := 5},\n        av_part:\n            Width := 6\n            Label := \"q\"\n"), TEXT("        av_part{Width := 5}\n") } } });

	const FString ParenthesesFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Items<public>:[]int = array{(1), (2), (3)}\n");

	Cases.Add({ TEXT("the last element in parentheses is removed"), ParenthesesFixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Items"))->RemoveElementAt(2).bOk; },
		{ { TEXT("array{(1), (2), (3)}"), TEXT("array{(1), (2)}") } } });

	Cases.Add({ TEXT("the first element in parentheses is removed and one added"), ParenthesesFixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = GetArray(Scope, TEXT("Items"));
			return Items->RemoveElementAt(0) && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(2, 9);
		},
		{ { TEXT("array{(1), (2), (3)}"), TEXT("array{(2), (3), 9}") } } });

	Cases.Add({ TEXT("every element in parentheses is removed"), ParenthesesFixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = GetArray(Scope, TEXT("Items"));
			return Items->RemoveElementAt(2) && Items->RemoveElementAt(1) && Items->RemoveElementAt(0);
		},
		{ { TEXT("array{(1), (2), (3)}"), TEXT("array{}") } } });

	Cases.Add({ TEXT("an argument of an element is changed and the element removed"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Parts = GetArray(Scope, TEXT("Parts"));
			const TSharedPtr<FVerseCodeModelArchetypeValue> Second = FindElement<FVerseCodeModelArchetypeValue>(Parts, 1);
			return Second.IsValid() && Second->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 9) && Parts->RemoveElementAt(1);
		},
		{ { TEXT("array{av_part{}, av_part{Width := 2}}"), TEXT("array{av_part{}}") } } });

	Cases.Add({ TEXT("an element is removed and an argument of the one after it changed"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Parts = GetArray(Scope, TEXT("Parts"));
			const TSharedPtr<FVerseCodeModelArchetypeValue> Second = FindElement<FVerseCodeModelArchetypeValue>(Parts, 1);
			return Second.IsValid() && Second->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Width"), 9) && Parts->RemoveElementAt(0);
		},
		{ { TEXT("array{av_part{}, av_part{Width := 2}}"), TEXT("array{av_part{Width := 9}}") } } });

	RunCases(*this, Cases);

	// No layout is expected of an element added after one written with a colon, only that what is written compiles.
	{
		const FVerseCodeModelTestScope Scope(Fixture);
		FString Regenerated;
		if (Scope.ReportCompiled(*this)
			&& TestTrue(TEXT("An element is added to a list of lines whose last is written with a colon"), GetArray(Scope, TEXT("Spread"))->AddElement().IsValid())
			&& Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
		{
			TestTrue(*FString::Printf(TEXT("An element added to a list of lines whose last is written with a colon compiles:\n%s"), *Visible(Regenerated)), Scope.RecompileWithTexts(Regenerated));
		}
	}
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialSemicolonsTest, "MembersWithSemicolons")
bool FVerseCodeModelRegenerateAdversarialSemicolonsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class {\n")
		TEXT("    Count<public>:int = 1;\n")
		TEXT("    Name<public>:string = \"a\";\n")
		TEXT("    Last<public>:logic = false\n")
		TEXT("}\n");

	const FString ClosedOnLastLineFixture =
		TEXT("av_subject<public> := class {\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    Last<public>:logic = false }\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the last member is removed after one ending in a semicolon"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Last")).bOk; },
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("") } } });

	Cases.Add({ TEXT("a member is added after members ending in semicolons"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("    Last<public>:logic = false\n"), TEXT("    Last<public>:logic = false\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a member ending in a semicolon is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Name")).bOk; },
		{ { TEXT("    Name<public>:string = \"a\";\n"), TEXT("") } } });

	Cases.Add({ TEXT("a function is added to a body closed on its last member's line"), ClosedOnLastLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("    Last<public>:logic = false }\n"), TEXT("    Last<public>:logic = false\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n}\n") } } });

	Cases.Add({ TEXT("the first member is removed from a body closed on its last member's line"), ClosedOnLastLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialIndentUnitTest, "IndentUnit")
bool FVerseCodeModelRegenerateAdversarialIndentUnitTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString CommentFixture =
		TEXT("<# A block\n")
		TEXT("      comment. #>\n")
		TEXT("av_subject<public> := class {}\n");

	const FString DeepFirstFixture =
		TEXT("av_other<public> := class<final>(\n")
		TEXT("\t\t\tav_base):\n")
		TEXT("\tSize<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_base<public> := class {}\n")
		TEXT("\n")
		TEXT("av_subject<public> := class {}\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a function is added to an empty class under an indented comment line"), CommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("class {}"), TEXT("class {\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n}") } } });

	Cases.Add({ TEXT("a function is added to an empty class of a file whose first indented line is a continuation"), DeepFirstFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("av_subject<public> := class {}"), TEXT("av_subject<public> := class {\n\tThrice<public>(X:int):int =\n\t\tLocal := X + X\n\t\tLocal + X\n}") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialSeveralClassesTest, "SeveralClasses")
bool FVerseCodeModelRegenerateAdversarialSeveralClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("# The header of the file.\n")
		TEXT("av_first<public> := class {}\n")
		TEXT("\n")
		TEXT("av_outer<public> := module:\n")
		TEXT("\tav_inner<public> := module:\n")
		TEXT("\t\tav_deep<public> := class:\n")
		TEXT("\t\t\tCount<public>:int = 1\n")
		TEXT("\n")
		TEXT("\t\t# About av_mid.\n")
		TEXT("\t\tav_mid<public> := class<final>(av_deep):\n")
		TEXT("\t\t\tSize<public>:int = 2 # the size\n")
		TEXT("\n")
		TEXT("\t\tav_subject<public> := class {}\n")
		TEXT("# The end of the file.\n");

	static const TCHAR* Subject = TEXT("av_outer/av_inner/av_subject");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the first class of a file is removed under the file's header comment"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_first"))).bOk; },
		{ { TEXT("av_first<public> := class {}\n\n"), TEXT("") } }, /*bCompiles*/ true, Subject });

	Cases.Add({ TEXT("three classes of nested modules are edited at once"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Mid = FindClass(Scope, TEXT("av_outer/av_inner/av_mid"));
			return FindClass(Scope, TEXT("av_outer/av_inner/av_deep"))->RenameField(TEXT("Count"), TEXT("Total"))
				&& Mid->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final)
				&& Mid->RemoveField(TEXT("Size"))
				&& AddIntField(Scope, TEXT("av_outer/av_inner/av_mid"))
				&& AddIntField(Scope, Subject)
				&& AddIntField(Scope, TEXT("av_first"));
		},
		{
			{ TEXT("av_first<public> := class {}"), TEXT("av_first<public> := class {\n\tAdded<public>:int = 5\n}") },
			{ TEXT("Count<public>"), TEXT("Total<public>") },
			{ TEXT("class<final>("), TEXT("class(") },
			{ TEXT("\t\t\tSize<public>:int = 2 # the size\n"), TEXT("\t\t\tAdded<public>:int = 5\n") },
			{ TEXT("av_subject<public> := class {}"), TEXT("av_subject<public> := class {\n\t\t\tAdded<public>:int = 5\n\t\t}") },
		}, /*bCompiles*/ true, Subject });

	Cases.Add({ TEXT("the class in the middle is removed with its comment"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_outer/av_inner/av_mid"))).bOk; },
		{ { TEXT("\t\t# About av_mid.\n\t\tav_mid<public> := class<final>(av_deep):\n\t\t\tSize<public>:int = 2 # the size\n\n"), TEXT("") } }, /*bCompiles*/ true, Subject });

	Cases.Add({ TEXT("the supertype of a class is removed with the class it names"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return FindClass(Scope, TEXT("av_outer/av_inner/av_mid"))->RemoveSupertype(PathOf(TEXT("av_outer/av_inner/av_deep")))
				&& Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_outer/av_inner/av_deep")));
		},
		{ { TEXT("\t\tav_deep<public> := class:\n\t\t\tCount<public>:int = 1\n\n"), TEXT("") }, { TEXT("class<final>(av_deep):"), TEXT("class<final>:") } }, /*bCompiles*/ true, Subject });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialSuccessiveTest, "SuccessiveRegenerations")
bool FVerseCodeModelRegenerateAdversarialSuccessiveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FScopedRegenerateBySplicing Splicing(true);

	const FString Fixture =
		TEXT("av_subject<public> := class:\r\n")
		TEXT("\tCount<public>:int = 1 # the count\r\n")
		TEXT("\tName<public>:string = \"a\"\r\n");

	const FVerseCodeModelTestScope Scope(Fixture);
	if (!Scope.ReportCompiled(*this) || !Scope.FindSubjectClass(*this, TEXT("av_subject")).IsValid())
	{
		return false;
	}

	const int32 WholeFileNumBefore = FWriter::GetRegenerateStats().WholeFileNum;

	const FString WithCount = Fixture.Replace(TEXT("= 1 #"), TEXT("= 25 #"), ESearchCase::CaseSensitive);
	const FString WithField = WithCount + TEXT("\tAdded<public>:int = 5\r\n");
	const FString WithName = WithField.Replace(TEXT("= 25 #"), TEXT("= 7 #"), ESearchCase::CaseSensitive).Replace(TEXT("\"a\""), TEXT("\"b\""), ESearchCase::CaseSensitive);

	FString Regenerated;
	if (TestTrue(TEXT("Count is set"), SetInt(Scope, TEXT("av_subject"), TEXT("Count"), 25)) && Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
	{
		TestSameText(*this, TEXT("After a first edit"), WithCount, Regenerated);
	}

	if (TestTrue(TEXT("A field is added"), AddIntField(Scope, TEXT("av_subject"))) && Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
	{
		TestSameText(*this, TEXT("After a second edit, before any build"), WithField, Regenerated);
	}

	// A build puts every open class back as the program declares it: the edits no save wrote are gone.
	Scope.SimulateEmptyBuild();
	if (Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
	{
		TestSameText(*this, TEXT("After a build that compiled nothing"), Fixture, Regenerated);
	}

	if (TestTrue(TEXT("What was written compiles"), Scope.RecompileWithTexts(WithField)) && Scope.FindSubjectClass(*this, TEXT("av_subject")).IsValid())
	{
		if (Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
		{
			TestSameText(*this, TEXT("After the build, with no edit"), WithField, Regenerated);
		}

		const TSharedPtr<FVerseCodeModelStringValue> Name = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), TEXT("Name"));
		if (TestTrue(TEXT("Count and Name are set after the build"), SetInt(Scope, TEXT("av_subject"), TEXT("Count"), 7) && Name.IsValid() && Name->SetValue(TEXT("b")))
			&& Scope.RegenerateSource(*this, TEXT("av_subject"), Regenerated))
		{
			TestSameText(*this, TEXT("After the build and a third edit"), WithName, Regenerated);
		}
	}

	TestEqual(*FString::Printf(TEXT("No regeneration printed the file whole (%s)"), *FWriter::GetRegenerateStats().LastWholeFileReason), FWriter::GetRegenerateStats().WholeFileNum, WholeFileNumBefore);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2SameOffsetTest, "InsertionsAtOneOffset")
bool FVerseCodeModelRegenerateAdversarial2SameOffsetTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString AdjacentFixture =
		TEXT("@attribscope_class\n")
		TEXT("av_marker<public> := class<computes>(attribute) {}\n")
		TEXT("\n")
		TEXT("av_first<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("av_target<public> := class {}\n");

	const FString UsingFixture =
		TEXT("using { /Verse.org/Random }\n")
		TEXT("av_target<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("@attribscope_class\n")
		TEXT("av_marker<public> := class<computes>(attribute) {}\n");

	const FString NoUsingFixture =
		TEXT("av_target<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("@attribscope_class\n")
		TEXT("av_marker<public> := class<computes>(attribute) {}\n");

	const FString NoFinalLineBreakFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_other<public> := class {}");

	const auto AddEditableField = [](const FVerseCodeModelTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelField> Added = FindClass(Scope, TEXT("av_target"), EVerseCodeModelTestRoot::Epic)->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
		return Added.IsValid() && Added->AddAttribute(MakeVersePath(TEXT("/Verse.org/Simulation/editable")));
	};

	const auto AddMarker = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindClass(Scope, TEXT("av_target"), EVerseCodeModelTestRoot::Epic)->AddAttribute(PathOf(TEXT("av_marker"), EVerseCodeModelTestRoot::Epic)).bOk;
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is added to a class and an attribute to the class declared on the next line"), AdjacentFixture,
		[AddMarker](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_first"), EVerseCodeModelTestRoot::Epic) && AddMarker(Scope); },
		{ { TEXT("    Count<public>:int = 1\nav_target<public>"), TEXT("    Count<public>:int = 1\n    Added<public>:int = 5\n@av_marker\nav_target<public>") } },
		/*bCompiles*/ true, TEXT("av_target"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("an attribute is added to the class declared under the usings, and a using"), UsingFixture,
		[AddMarker, AddEditableField](const FVerseCodeModelTestScope& Scope) { return AddMarker(Scope) && AddEditableField(Scope); },
		{
			{ TEXT("using { /Verse.org/Random }\nav_target<public>"), TEXT("using { /Verse.org/Random }\nusing { /Verse.org/Simulation }\n@av_marker\nav_target<public>") },
			{ TEXT("    Count<public>:int = 1\n"), TEXT("    Count<public>:int = 1\n    @editable\n    Added<public>:int = 5\n") },
		},
		/*bCompiles*/ true, TEXT("av_target"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("an attribute is added to the class that starts a file with no using, and a using"), NoUsingFixture,
		[AddMarker, AddEditableField](const FVerseCodeModelTestScope& Scope) { return AddMarker(Scope) && AddEditableField(Scope); },
		{
			{ TEXT("av_target<public> := class:\n"), TEXT("using { /Verse.org/Simulation }\n\n@av_marker\nav_target<public> := class:\n") },
			{ TEXT("    Count<public>:int = 1\n"), TEXT("    Count<public>:int = 1\n    @editable\n    Added<public>:int = 5\n") },
		},
		/*bCompiles*/ true, TEXT("av_target"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("no final line break: the last class is removed and a field added to the one before it"), NoFinalLineBreakFixture,
		[](const FVerseCodeModelTestScope& Scope) { return Scope.GetMutableCodeModel().RemoveClass(PathOf(TEXT("av_other"))) && AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("\n\nav_other<public> := class {}"), TEXT("\n    Added<public>:int = 5") } } });

	RunCases(*this, Cases);

	// The splicer alone: an argument added to an archetype written with a colon lands where the next member starts,
	// which is where an attribute added to that member lands too.
	{
		const FString Text =
			TEXT("c := class:\n")
			TEXT("    X:t = t:\n")
			TEXT("        A := 1\n")
			TEXT("    Y:int = 2\n");

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		if (TestTrue(TEXT("The text parses"), Root.IsSet()))
		{
			const Verse::Vst::Node* Archetype = FindMacro(**Root, TEXT("t"));
			const Verse::Vst::Node* Declaration = FindDefinition(**Root, TEXT("Y"));
			const FSourceText Source{ FString(Text) };
			FSnippetSplicer Splicer(Source);
			FString Written;
			if (TestNotNull(TEXT("The archetype is found"), Archetype) && TestNotNull(TEXT("The declaration of Y is found"), Declaration)
				&& TestTrue(TEXT("An argument and an attribute are added"), Splicer.AppendAttribute(*Declaration, TEXTVIEW("@editable")) && Splicer.AppendArgument(*Archetype, TEXTVIEW("B := 2")) && Splicer.Apply(Written)))
			{
				TestSameText(*this, TEXT("An argument added to the archetype above a member and an attribute added to that member"),
					Text.Replace(TEXT("        A := 1\n"), TEXT("        A := 1\n        B := 2\n    @editable\n")), Written);
			}
		}
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2FunctionsTest, "ChangedFunctions")
bool FVerseCodeModelRegenerateAdversarial2FunctionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Single<public>(X:int):int = # doubles\n")
		TEXT("        X + X\n")
		TEXT("    Pick<public>(X:int):int =\n")
		TEXT("        if (X  >  0): # positive\n")
		TEXT("            return 1\n")
		TEXT("        X + 2\n")
		TEXT("    Loop<public>(X:int):int =\n")
		TEXT("        var Sum:int = 0\n")
		TEXT("        for (I := 0..X):\n")
		TEXT("            # Adds one.\n")
		TEXT("            set Sum += 1\n")
		TEXT("        Sum\n")
		TEXT("    Effect<public>(X:int)<transacts>:int =\n")
		TEXT("        # Doubles.\n")
		TEXT("        X   +   X\n")
		TEXT("    Two<public>(A:int, B:int):int = A\n")
		TEXT("    Three<public>(A:int, <# second #> B:int, C:int):int = A\n")
		TEXT("    One<public>(A:int):int = 7\n")
		TEXT("    Zero<public>():int = 7\n")
		TEXT("    Id<public>(X:int):int = X # as it is\n")
		TEXT("    Greet<public>(Name:string):string =\n")
		TEXT("        return \"\u00E9\" + Name\n")
		TEXT("    Steps<public>(X:int):int =\n")
		TEXT("        A := X + 1\n")
		TEXT("        # About B.\n")
		TEXT("        B := A + 2\n")
		TEXT("        # About C.\n")
		TEXT("        C := B + 3\n")
		TEXT("        C\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the second of two parameters is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Two = FindFunction(Scope, TEXT("Two"));
			return Two.IsValid() && Two->RemoveParameter(1);
		},
		{ { TEXT("(A:int, B:int):int = A\n"), TEXT("(A:int):int = A\n") } } });

	Cases.Add({ TEXT("the commented one of three parameters is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Three = FindFunction(Scope, TEXT("Three"));
			return Three.IsValid() && Three->RemoveParameter(1);
		},
		{ { TEXT("(A:int, <# second #> B:int, C:int)"), TEXT("(A:int, C:int)") } } });

	Cases.Add({ TEXT("the only parameter is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> One = FindFunction(Scope, TEXT("One"));
			return One.IsValid() && One->RemoveParameter(0);
		},
		{ { TEXT("One<public>(A:int)"), TEXT("One<public>()") } } });

	Cases.Add({ TEXT("a first parameter is added"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Zero = FindFunction(Scope, TEXT("Zero"));
			return Zero.IsValid() && Zero->AddParameter(TEXT("Z:int"));
		},
		{ { TEXT("Zero<public>()"), TEXT("Zero<public>(Z:int)") } } });

	Cases.Add({ TEXT("a return type is changed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Two = FindFunction(Scope, TEXT("Two"));
			return Two.IsValid() && Two->SetReturnType(TEXT("any"));
		},
		{ { TEXT("B:int):int = A\n"), TEXT("B:int):any = A\n") } } });

	Cases.Add({ TEXT("a parameter is renamed in a body with comment lines"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Steps = FindFunction(Scope, TEXT("Steps"));
			return Steps.IsValid() && Steps->RenameParameter(0, TEXT("Y"));
		},
		{ { TEXT("Steps<public>(X:int):int =\n        A := X + 1\n"), TEXT("Steps<public>(Y:int):int =\n        A := Y + 1\n") } } });

	Cases.Add({ TEXT("a name is changed in a statement that holds a non-ASCII string"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Greet"), TEXT("return \"\u00E9\" + Name + Name")); },
		{ { TEXT("\" + Name\n"), TEXT("\" + Name + Name\n") } } });

	Cases.Add({ TEXT("a statement is removed above the comment of the next one, by a text with the comments"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Steps"), TEXT("A := X + 1\n# About C.\nC := A + 3\nC")); },
		{ { TEXT("        # About B.\n        B := A + 2\n"), TEXT("") }, { TEXT("C := B + 3"), TEXT("C := A + 3") } } });

	const FString WideFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Wide<public>(A:int,\n")
		TEXT("                 B:int):int = A\n");

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2ListsTest, "ListsOfOtherKinds")
bool FVerseCodeModelRegenerateAdversarial2ListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Negatives<public>:[]int = array{-1, -2, -3}\n")
		TEXT("    Flags<public>:[]logic = array{true, false}\n")
		TEXT("    Ratios<public>:[]float = array{1.5, -2.5}\n")
		TEXT("    Mixed<public>:[]int = array{1, 2,\n")
		TEXT("        3, 4}\n")
		TEXT("    Last<public>:logic = false\n");

	const auto GetArray = [](const FVerseCodeModelTestScope& Scope, const TCHAR* FieldName)
	{
		return FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), FieldName);
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a negative element is removed from the middle"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Negatives"))->RemoveElementAt(1).bOk; },
		{ { TEXT("array{-1, -2, -3}"), TEXT("array{-1, -3}") } } });

	Cases.Add({ TEXT("the last negative element is removed and the first made positive"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Negatives = GetArray(Scope, TEXT("Negatives"));
			return Negatives->RemoveElementAt(2) && Negatives->TrySetElementValue<FVerseCodeModelIntValue>(0, 5);
		},
		{ { TEXT("array{-1, -2, -3}"), TEXT("array{5, -2}") } } });

	Cases.Add({ TEXT("the first negative element is removed and one added"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Negatives = GetArray(Scope, TEXT("Negatives"));
			return Negatives->RemoveElementAt(0) && Negatives->AddElement().IsValid() && Negatives->TrySetElementValue<FVerseCodeModelIntValue>(2, -9);
		},
		{ { TEXT("array{-1, -2, -3}"), TEXT("array{-2, -3, -9}") } } });

	Cases.Add({ TEXT("the first logic element is removed"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Flags"))->RemoveElementAt(0).bOk; },
		{ { TEXT("array{true, false}"), TEXT("array{false}") } } });

	Cases.Add({ TEXT("a negative float element is made positive and a positive one negative"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Ratios = GetArray(Scope, TEXT("Ratios"));
			return Ratios->TrySetElementValue<FVerseCodeModelFloatValue>(0, -1.5) && Ratios->TrySetElementValue<FVerseCodeModelFloatValue>(1, 2.5);
		},
		{ { TEXT("array{1.5, -2.5}"), TEXT("array{-1.5, 2.5}") } } });

	Cases.Add({ TEXT("the element that ends the first line of a list on two lines is removed"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Mixed"))->RemoveElementAt(1).bOk; },
		{ { TEXT("array{1, 2,\n"), TEXT("array{1,\n") } } });

	Cases.Add({ TEXT("the element that starts the second line of a list on two lines is removed"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope) { return GetArray(Scope, TEXT("Mixed"))->RemoveElementAt(2).bOk; },
		{ { TEXT("        3, 4}"), TEXT("        4}") } } });

	Cases.Add({ TEXT("an element is added to a list on two lines"), Fixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Mixed = GetArray(Scope, TEXT("Mixed"));
			return Mixed->AddElement().IsValid() && Mixed->TrySetElementValue<FVerseCodeModelIntValue>(4, 5);
		},
		{ { TEXT("3, 4}"), TEXT("3, 4, 5}") } } });

	const FString GridFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Grid<public>:[][]int = array{array{1, 2}, array{3}}\n");

	Cases.Add({ TEXT("an element is added to an array in an array and the array after it removed"), GridFixture,
		[GetArray](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Grid = GetArray(Scope, TEXT("Grid"));
			const TSharedPtr<FVerseCodeModelArrayValue> First = FindElement<FVerseCodeModelArrayValue>(Grid, 0);
			return First.IsValid() && First->AddElement().IsValid() && First->TrySetElementValue<FVerseCodeModelIntValue>(2, 9) && Grid->RemoveElementAt(1);
		},
		{ { TEXT("array{array{1, 2}, array{3}}"), TEXT("array{array{1, 2, 9}}") } } });

	const FString StringsFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Name<public>:string = \"a\" # the name\n");

	Cases.Add({ TEXT("a string is set to one of characters the source escapes and of one outside the basic plane"), StringsFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelStringValue> Name = FindValue<FVerseCodeModelStringValue>(Scope, TEXT("av_subject"), TEXT("Name"));
			return Name.IsValid() && Name->SetValue(TEXT("\n\t\U0001F600<>&~'{}#\\\""));
		},
		{ { TEXT("\"a\""), TEXT("\"\\n\\t\U0001F600\\<\\>\\&\\~\\'\\{\\}\\#\\\\\\\"\"") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2BodiesTest, "BodiesEmptiedAndFilled")
bool FVerseCodeModelRegenerateAdversarial2BodiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString SupertypeFixture =
		TEXT("av_base<public> := class {}\n")
		TEXT("\n")
		TEXT("av_subject<public> := class<final>(av_base): # note\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_plain<public> := class(av_base):\n")
		TEXT("    Size<public>:int = 2\n")
		TEXT("av_last<public> := class {}\n");

	const FString OneLineFixture =
		TEXT("av_subject<public> := class { Count<public>:int = 1 }\n");

	const FString IndentedCommentFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("    <#> About nothing\n")
		TEXT("        in particular.\n")
		TEXT("    Name<public>:string = \"a\"\n")
		TEXT("    Last<public>:logic = false\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the only member of a class with a specifier, a supertype and a comment on its line is removed"), SupertypeFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("class<final>(av_base): # note\n    Count<public>:int = 1\n"), TEXT("class<final>(av_base) {} # note\n") } } });

	Cases.Add({ TEXT("the only member of a class with a supertype is removed above a class on the next line"), SupertypeFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_plain"))->RemoveField(TEXT("Size")).bOk; },
		{ { TEXT("class(av_base):\n    Size<public>:int = 2\n"), TEXT("class(av_base) {}\n") } } });

	Cases.Add({ TEXT("the only member of a class is removed with the supertype of the class"), SupertypeFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Plain = FindClass(Scope, TEXT("av_plain"));
			return Plain->RemoveField(TEXT("Size")) && Plain->RemoveSupertype(PathOf(TEXT("av_base")));
		},
		{ { TEXT("class(av_base):\n    Size<public>:int = 2\n"), TEXT("class {}\n") } } });

	Cases.Add({ TEXT("a function is added to a class written on one line"), OneLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("{ Count<public>:int = 1 }"), TEXT("{ Count<public>:int = 1\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n}") } } });

	Cases.Add({ TEXT("the member under an indented comment is removed"), IndentedCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Name")).bOk; },
		{ { TEXT("    Name<public>:string = \"a\"\n"), TEXT("") } } });

	Cases.Add({ TEXT("the member above an indented comment is removed"), IndentedCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("") } } });

	Cases.Add({ TEXT("the members around an indented comment are removed and one added"), IndentedCommentFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("av_subject"));
			return Subject->RemoveField(TEXT("Count")) && Subject->RemoveField(TEXT("Name")) && Subject->RemoveField(TEXT("Last")) && AddIntField(Scope, TEXT("av_subject"));
		},
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("") }, { TEXT("    Name<public>:string = \"a\"\n    Last<public>:logic = false\n"), TEXT("    Added<public>:int = 5\n") } } });

	const FString SectionFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("    # Section two.\n")
		TEXT("\n")
		TEXT("    Name<public>:string = \"a\"\n")
		TEXT("    Last<public>:logic = false\n");

	Cases.Add({ TEXT("the members on both sides of a comment that stands alone are removed"), SectionFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Subject = FindClass(Scope, TEXT("av_subject"));
			return Subject->RemoveField(TEXT("Count")) && Subject->RemoveField(TEXT("Name"));
		},
		{ { TEXT("    Count<public>:int = 1\n\n"), TEXT("") }, { TEXT("    Name<public>:string = \"a\"\n"), TEXT("") } } });

	const FString SharedLineFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    First<public>:int = 1; Second<public>:int = 2\n")
		TEXT("    Third<public>:int = 3\n");

	Cases.Add({ TEXT("the second of two members written on one line is removed"), SharedLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Second")).bOk; },
		{ { TEXT("; Second<public>:int = 2"), TEXT("") } } });

	Cases.Add({ TEXT("the first of two members written on one line is removed"), SharedLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("First")).bOk; },
		{ { TEXT("First<public>:int = 1; "), TEXT("") } } });

	Cases.Add({ TEXT("a function is added to a class two members of which are written on one line"), SharedLineFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("    Third<public>:int = 3\n"), TEXT("    Third<public>:int = 3\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n") } } });

	const FString TrailingBlockCommentFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Count<public>:int = 1 <# spans\n")
		TEXT("       lines #>\n")
		TEXT("    Name<public>:string = \"a\"\n");

	Cases.Add({ TEXT("a member followed by a block comment that runs over its line is removed"), TrailingBlockCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Count")).bOk; },
		{ { TEXT("    Count<public>:int = 1 <# spans\n       lines #>\n"), TEXT("") } } });

	Cases.Add({ TEXT("a member is added after one followed by a block comment that runs over its line"), TrailingBlockCommentFixture.Replace(TEXT("    Name<public>:string = \"a\"\n"), TEXT("")),
		[](const FVerseCodeModelTestScope& Scope) { return AddIntField(Scope, TEXT("av_subject")); },
		{ { TEXT("       lines #>\n"), TEXT("       lines #>\n    Added<public>:int = 5\n") } } });

	const FString OddCommentFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("  # A comment indented as its writer liked.\n")
		TEXT("    Count<public>:int = 1\n");

	Cases.Add({ TEXT("a function is added under a member that follows a comment line indented less than it"), OddCommentFixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("    Count<public>:int = 1\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2ColonListsTest, "ListsWrittenWithAColon")
bool FVerseCodeModelRegenerateAdversarial2ColonListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString NestedFixture =
		TEXT("av_inner<public> := struct:\n")
		TEXT("    A<public>:int = 0\n")
		TEXT("    B<public>:int = 0\n")
		TEXT("\n")
		TEXT("av_outer<public> := struct:\n")
		TEXT("    Inner<public>:av_inner = av_inner{}\n")
		TEXT("    Other<public>:int = 0\n")
		TEXT("\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Whole<public>:av_outer = av_outer:\n")
		TEXT("        Inner := av_inner:\n")
		TEXT("            A := 1\n")
		TEXT("    Last<public>:logic = false\n");

	const auto SetInner = [](const FVerseCodeModelTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelArchetypeValue> Whole = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Whole"));
		const TSharedPtr<FVerseCodeModelArchetypeValue> Inner = Whole.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Whole->GetMutableElementValueByName(TEXT("Inner")).Pin()) : nullptr;
		return Inner.IsValid() && Inner->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("B"), 2);
	};

	const auto SetOther = [](const FVerseCodeModelTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelArchetypeValue> Whole = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Whole"));
		return Whole.IsValid() && Whole->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("Other"), 3);
	};

	const TArray<FTextChange> BothAdded = { { TEXT("            A := 1\n"), TEXT("            A := 1\n            B := 2\n        Other := 3\n") } };

	TArray<FCase> Cases;

	Cases.Add({ TEXT("an argument is added to an archetype written with a colon, then one to the archetype that holds it"), NestedFixture,
		[SetInner, SetOther](const FVerseCodeModelTestScope& Scope) { return SetInner(Scope) && SetOther(Scope); }, BothAdded });

	Cases.Add({ TEXT("an argument is added to an archetype written with a colon, then one to the archetype it holds"), NestedFixture,
		[SetInner, SetOther](const FVerseCodeModelTestScope& Scope) { return SetOther(Scope) && SetInner(Scope); }, BothAdded });

	Cases.Add({ TEXT("an argument is added to an archetype in an archetype, both written with a colon"), NestedFixture, SetInner,
		{ { TEXT("            A := 1\n"), TEXT("            A := 1\n            B := 2\n") } } });

	Cases.Add({ TEXT("the only argument of an archetype in an archetype, both written with a colon, is removed"), NestedFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArchetypeValue> Whole = FindValue<FVerseCodeModelArchetypeValue>(Scope, TEXT("av_subject"), TEXT("Whole"));
			const TSharedPtr<FVerseCodeModelArchetypeValue> Inner = Whole.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Whole->GetMutableElementValueByName(TEXT("Inner")).Pin()) : nullptr;
			return Inner.IsValid() && Inner->TrySetElementValueByName<FVerseCodeModelIntValue>(TEXT("A"), 0);
		},
		{ { TEXT("av_outer:\n        Inner := av_inner:\n            A := 1\n"), TEXT("av_outer {}\n") } } });

	const FString ArrayFixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Items<public>:[]int = array:\n")
		TEXT("        1\n")
		TEXT("        2\n")
		TEXT("    Last<public>:logic = false\n");

	const auto GetItems = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Items"));
	};

	Cases.Add({ TEXT("an element is added to an array written with a colon"), ArrayFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = GetItems(Scope);
			return Items.IsValid() && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(2, 3);
		},
		{ { TEXT("        2\n"), TEXT("        2\n        3\n") } } });

	Cases.Add({ TEXT("the last element is removed from an array written with a colon"), ArrayFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(1).bOk; },
		{ { TEXT("        2\n"), TEXT("") } } });

	Cases.Add({ TEXT("every element is removed from an array written with a colon"), ArrayFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope) { return GetItems(Scope)->RemoveElementAt(1) && GetItems(Scope)->RemoveElementAt(0); },
		{ { TEXT("array:\n        1\n        2\n"), TEXT("array {}\n") } } });

	Cases.Add({ TEXT("every element is removed from an array written with a colon and one added"), ArrayFixture,
		[GetItems](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Items = GetItems(Scope);
			return Items->RemoveElementAt(1) && Items->RemoveElementAt(0) && Items->AddElement().IsValid() && Items->TrySetElementValue<FVerseCodeModelIntValue>(0, 9);
		},
		{ { TEXT("        1\n        2\n"), TEXT("        9\n") } } });

	const FString SpreadFixture =
		TEXT("av_part<public> := struct:\n")
		TEXT("    Width<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_subject<public> := class:\n")
		TEXT("    Spread<public>:[]av_part = array{\n")
		TEXT("        av_part{Width := 5},\n")
		TEXT("        av_part:\n")
		TEXT("            Width := 6\n")
		TEXT("    }\n");

	Cases.Add({ TEXT("the first element is removed and one added in a list of lines whose last is written with a colon"), SpreadFixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Spread = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Spread"));
			return Spread.IsValid() && Spread->RemoveElementAt(0) && Spread->AddElement().IsValid();
		},
		{ { TEXT("        av_part{Width := 5},\n"), TEXT("") }, { TEXT("            Width := 6\n"), TEXT("            Width := 6\n        av_part {}\n") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2RetypedTest, "RetypedFieldsOfOtherKinds")
bool FVerseCodeModelRegenerateAdversarial2RetypedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FRetyped
	{
		const TCHAR* Name;

		/** The declaration of a field named Subject, which is retyped to a float of 2.5. */
		const TCHAR* Declaration;
	};

	const TArray<FRetyped> Retyped = {
		{ TEXT("a char"), TEXT("Subject<public>:char = 'x'") },
		{ TEXT("a tuple"), TEXT("Subject<public>:tuple(int, int) = (1, 2)") },
		{ TEXT("an option"), TEXT("Subject<public>:?int = option{1}") },
		{ TEXT("an empty option"), TEXT("Subject<public>:?int = false") },
		{ TEXT("a map"), TEXT("Subject<public>:[string]int = map{\"a\" => 1}") },
		{ TEXT("an array of arrays"), TEXT("Subject<public>:[][]int = array{array{1}, array{}}") },
		{ TEXT("a sum"), TEXT("Subject<public>:int = 1 + 2") },
		{ TEXT("a sum in parentheses"), TEXT("Subject<public>:int = (1 + 2)") },
		{ TEXT("a difference of three"), TEXT("Subject<public>:int = 9 - 2 - 1") },
		{ TEXT("a product"), TEXT("Subject<public>:int = 2 * 3") },
		{ TEXT("a quotient of floats"), TEXT("Subject<public>:float = 3.0 / 2.0") },
		{ TEXT("a negated sum"), TEXT("Subject<public>:int = -(1 + 2)") },
		{ TEXT("a string joined to another"), TEXT("Subject<public>:string = \"a\" + \"b\"") },
		{ TEXT("a string with an escape"), TEXT("Subject<public>:string = \"a\\\"b\"") },
		{ TEXT("a declaration with no value"), TEXT("Subject<public>:tuple(int, int)") },
	};

	TArray<FCase> Cases;
	for (const FRetyped& Field : Retyped)
	{
		const FString Fixture = FString::Printf(TEXT("av_subject<public> := class:\n    %s # trailing\n    Last<public>:logic = false\n"), Field.Declaration);
		Cases.Add({ Field.Name, Fixture,
			[](const FVerseCodeModelTestScope& Scope)
			{
				const TSharedPtr<FVerseCodeModelClass> Class = FindClass(Scope, TEXT("av_subject"));
				const TSharedPtr<FVerseCodeModelField> Subject = Class.IsValid() ? Class->GetMutableField(TEXT("Subject")).Pin() : nullptr;
				return Subject.IsValid() && Subject->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(2.5));
			},
			{ { FString::Printf(TEXT("%s #"), Field.Declaration), TEXT("Subject<public>:float = 2.5 #") } } });
	}

	RunCases(*this, Cases);

	// The splicer alone: an initializer goes after everything the declaration's type is written with.
	{
		const FString Text =
			TEXT("c := class:\n")
			TEXT("    P:tuple(int, int)\n")
			TEXT("    Q:[]int # trailing\n")
			TEXT("    R:?int\n")
			TEXT("    S:type{_(:int):int}\n")
			TEXT("    T:int<# why #>\n")
			TEXT("    U:(int)\n");

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		if (TestTrue(TEXT("The text parses"), Root.IsSet()))
		{
			FString Expected = Text;
			const FSourceText Source{ FString(Text) };
			FSnippetSplicer Splicer(Source);
			bool bAllAdded = true;
			for (const TCHAR* Name : { TEXT("P"), TEXT("Q"), TEXT("R"), TEXT("S"), TEXT("T"), TEXT("U") })
			{
				const Verse::Vst::Node* Identifier = FindIdentifier(**Root, Name);
				const Verse::Vst::Node* TypeSpec = Identifier != nullptr ? Identifier->GetParent() : nullptr;
				bAllAdded &= TypeSpec != nullptr && TypeSpec->GetElementType() == Verse::Vst::NodeType::TypeSpec && Splicer.AppendInitializer(*TypeSpec, TEXTVIEW("0"));
			}

			Expected.ReplaceInline(TEXT("tuple(int, int)\n"), TEXT("tuple(int, int) = 0\n"));
			Expected.ReplaceInline(TEXT("[]int #"), TEXT("[]int = 0 #"));
			Expected.ReplaceInline(TEXT("?int\n"), TEXT("?int = 0\n"));
			Expected.ReplaceInline(TEXT("):int}\n"), TEXT("):int} = 0\n"));
			Expected.ReplaceInline(TEXT("T:int<# why #>\n"), TEXT("T:int = 0<# why #>\n"));
			Expected.ReplaceInline(TEXT("U:(int)\n"), TEXT("U:(int) = 0\n"));

			FString Written;
			if (TestTrue(*FString::Printf(TEXT("Every declaration is given an initializer (%s)"), *Splicer.GetFailureReason()), bAllAdded && Splicer.Apply(Written)))
			{
				TestSameText(*this, TEXT("Declarations of types of every kind are given initializers"), Expected, Written);
			}
		}
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2SupertypesTest, "SupertypesWrittenWithComments")
bool FVerseCodeModelRegenerateAdversarial2SupertypesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_base<public> := class {}\n")
		TEXT("av_contract<public> := interface {}\n")
		TEXT("\n")
		TEXT("av_subject<public> := class(<# the base #> av_base):\n")
		TEXT("    Count<public>:int = 1\n")
		TEXT("\n")
		TEXT("av_spread<public> := class<final>(\n")
		TEXT("    av_base, # the base\n")
		TEXT("    av_contract\n")
		TEXT("):\n")
		TEXT("    Size<public>:int = 2\n")
		TEXT("\n")
		TEXT("av_spaced<public> := class <final> (av_base) :\n")
		TEXT("    Depth<public>:int = 3\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the only supertype is removed after a comment in its parentheses"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveSupertype(PathOf(TEXT("av_base"))).bOk; },
		{ { TEXT("class(<# the base #> av_base):"), TEXT("class:") } } });

	Cases.Add({ TEXT("a supertype is added after a comment in the parentheses"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->AddSupertype(PathOf(TEXT("av_contract"))).bOk; },
		{ { TEXT("av_base):\n    Count"), TEXT("av_base, av_contract):\n    Count") } } });

	Cases.Add({ TEXT("the last of the supertypes written one a line is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spread"))->RemoveSupertype(PathOf(TEXT("av_contract"))).bOk; },
		{ { TEXT("    av_base, # the base\n    av_contract\n"), TEXT("    av_base # the base\n") } } });

	Cases.Add({ TEXT("the first of the supertypes written one a line is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spread"))->RemoveSupertype(PathOf(TEXT("av_base"))).bOk; },
		{ { TEXT("    av_base, # the base\n"), TEXT("") } } });

	Cases.Add({ TEXT("every supertype written one a line is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelClass> Spread = FindClass(Scope, TEXT("av_spread"));
			return Spread->RemoveSupertype(PathOf(TEXT("av_base"))) && Spread->RemoveSupertype(PathOf(TEXT("av_contract")));
		},
		{ { TEXT("class<final>(\n    av_base, # the base\n    av_contract\n):"), TEXT("class<final>:") } } });

	Cases.Add({ TEXT("the specifier of a class written with blanks is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spaced"))->RemoveSpecifier(EVerseCodeModelClassSpecifier::Final).bOk; },
		{ { TEXT("class <final> (av_base)"), TEXT("class  (av_base)") } } });

	Cases.Add({ TEXT("a specifier is added to a class written with blanks"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spaced"))->AddSpecifier(EVerseCodeModelClassSpecifier::Concrete).bOk; },
		{ { TEXT("class <final> (av_base)"), TEXT("class <final><concrete> (av_base)") } } });

	Cases.Add({ TEXT("the only supertype of a class written with blanks is removed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_spaced"))->RemoveSupertype(PathOf(TEXT("av_base"))).bOk; },
		{ { TEXT("class <final> (av_base) :"), TEXT("class <final>  :") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2EveryItemTest, "EveryItemOfEveryList")
bool FVerseCodeModelRegenerateAdversarial2EveryItemTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Texts = {
		TEXT("e := enum{A, B, C}\n"),
		TEXT("e := enum:\n    A\n    B\n    C\n"),
		TEXT("e := enum{\n    A,\n    B\n}\n"),
		TEXT("X:[]int = array{1,2,3}\n"),
		TEXT("X:[]int = array{ 1 , 2 , 3 }\n"),
		TEXT("X:[]int = array{1; 2; 3}\n"),
		TEXT("X:[]int = array{\n    1\n    2\n    3\n}\n"),
		TEXT("X:[]int = array{1, # one\n    2, # two\n    3} # three\n"),
		TEXT("X:[]int = array{\n    1, 2,\n    3, 4\n}\n"),
		TEXT("X:[]int = array{<# a #> 1 <# b #>, <# c #> 2 <# d #>}\n"),
		TEXT("X:[]int = array{F(1), G(2)[0], H?, -I, (J), K.L}\n"),
		TEXT("X:[]string = array{\"a\", \"\", \"{B}\", \"c{D}e\", \"\\\"\"}\n"),
		TEXT("X:[]char = array{'a', 'b'}\n"),
		TEXT("X:t = t{A := 1, B := 2, C := 3}\n"),
		TEXT("X:t = t{\n    A := 1\n    B := 2\n}\n"),
		TEXT("X:t = t{A := 1; B := 2}\n"),
		TEXT("X:t = t:\n    A := 1; B := 2\n    C := 3\n"),
		TEXT("X:t = t:\n    A := u:\n        B := 1\n        C := 2\n    D := 3\n"),
		TEXT("X:[string]int = map{\"a\" => 1, \"b\" => 2}\n"),
		TEXT("c := class(a, b, d) {}\n"),
		TEXT("c := class<final><abstract>(a):\n    X:int = 1\n    Y:int = 2\n"),
		TEXT("c := class{A:int=1;B:int=2;D:int=3}\n"),
		TEXT("c := class {\n    A:int = 1; B:int = 2;\n    D:int = 3;\n}\n"),
		TEXT("c := class:\n\tA:int = 1 # one\n\n\t# About B.\n\tB:int = 2\n\n\n\tD:int = 3\n"),
		TEXT("c := class:\r\n    A:int = 1\r\n    B:int = 2\r\n\r\nd := class {}\r\n"),
		TEXT("m := module:\n    c := class {}\n    d := class:\n        X:int = 1\n    e := class {}\n"),
		TEXT("using { /Verse.org/Simulation }\nusing { /Verse.org/Random }\n\nc := class {}\nd := class {}"),
		TEXT("c := class:\n    F(A:int, B:int):int =\n        A + B\n    G():void = {}\n    H:int = 1\n"),
		TEXT("X:[]t = array{\n    t{A := 1},\n    t{B := 2}, # two\n    t:\n        D := 3\n}\n"),
		TEXT("X:[]int = array{\n    1,\n    2,\n    3 }\n"),
		TEXT("X:[]int = array{ 1,\n    2,\n    3\n}\n"),
		TEXT("X:[]int = array{\n    1 # one\n    2 # two\n    3 # three\n}\n"),
		TEXT("c := class { A:int = 1\n    B:int = 2\n    D:int = 3 }\n"),
		TEXT("c := class:\n    A:int = 1 <# a #>; <# b #> B:int = 2\n    <# d #> D:int = 3 # end\n"),
		TEXT("c := class:\n    @a\n    A:int = 1\n    @b @d B:int = 2\n\n    # About D.\n    @e\n    D:int = 3"),
	};

	const TFunction<int32(const Verse::Vst::Node&)> CountAtoms = [&CountAtoms](const Verse::Vst::Node& Node)
	{
		int32 Num = 0;
		switch (Node.GetElementType())
		{
		case Verse::Vst::NodeType::Identifier:
		case Verse::Vst::NodeType::IntLiteral:
		case Verse::Vst::NodeType::FloatLiteral:
		case Verse::Vst::NodeType::StringLiteral:
		case Verse::Vst::NodeType::PathLiteral:
		case Verse::Vst::NodeType::CharLiteral:
			Num = 1;
			break;

		default:
			break;
		}

		if (Node.GetAux().IsValid())
		{
			Num += CountAtoms(*Node.GetAux());
		}

		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
		{
			Num += CountAtoms(*Child);
		}

		return Num;
	};

	const TFunction<void(const Verse::Vst::Node&, TArray<const Verse::Vst::Node*>&)> CollectNodes = [&CollectNodes](const Verse::Vst::Node& Node, TArray<const Verse::Vst::Node*>& OutNodes)
	{
		OutNodes.Add(&Node);
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
		{
			CollectNodes(*Child, OutNodes);
		}
	};

	int32 EditNum = 0;
	int32 RefusedNum = 0;
	TMap<FString, int32> RefusedReasons;
	for (const FString& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		if (!Root.IsSet())
		{
			AddInfo(FString::Printf(TEXT("Does not parse; not checked:\n%s"), *Visible(Text)));
			continue;
		}

		const FSourceText Source{ FString(Text) };
		if (!TestTrue(*FString::Printf(TEXT("The text verifies against its own tree:\n%s"), *Visible(Text)), IsSourceOfSnippet(Source, **Root)))
		{
			continue;
		}

		const int32 AtomNum = CountAtoms(**Root);
		TArray<const Verse::Vst::Node*> Nodes;
		CollectNodes(**Root, Nodes);

		const auto Check = [this, &Text, AtomNum, &EditNum, &RefusedNum, &RefusedReasons, &CountAtoms](const TCHAR* What, int32 ExpectedAtomNum, FSnippetSplicer& Splicer, bool bEdited)
		{
			FString Written;
			if (!bEdited || !Splicer.Apply(Written))
			{
				++RefusedNum;
				++RefusedReasons.FindOrAdd(Splicer.GetFailureReason());
				return;
			}

			++EditNum;
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Written);
			if (!Reparsed.IsSet())
			{
				AddError(FString::Printf(TEXT("%s: what is written does not parse.\nThe text:\n%s\nWritten:\n%s"), What, *Visible(Text), *Visible(Written)));
			}
			else if (CountAtoms(**Reparsed) != ExpectedAtomNum)
			{
				AddError(FString::Printf(TEXT("%s: what is written holds %d names and literals, not %d of the text's %d.\nThe text:\n%s\nWritten:\n%s"),
					What, CountAtoms(**Reparsed), ExpectedAtomNum, AtomNum, *Visible(Text), *Visible(Written)));
			}
		};

		for (const Verse::Vst::Node* Node : Nodes)
		{
			const Verse::Vst::Node* Parent = Node->GetParent();
			const bool bIsListItem = Parent != nullptr
				&& (Parent->GetElementType() == Verse::Vst::NodeType::Clause || Parent->GetElementType() == Verse::Vst::NodeType::Snippet)
				&& Parent->GetChildCount() >= 2
				&& Node->GetElementType() != Verse::Vst::NodeType::Comment;
			if (bIsListItem)
			{
				FSnippetSplicer Splicer(Source);
				Check(TEXT("An item is removed"), AtomNum - CountAtoms(*Node), Splicer, Splicer.RemoveNode(*Node));
			}

			const bool bIsMacro = Node->GetElementType() == Verse::Vst::NodeType::Macro
				&& Node->GetChildCount() >= 2
				&& Node->GetChildren()[Node->GetChildCount() - 1]->GetElementType() == Verse::Vst::NodeType::Clause
				&& Node->GetChildren()[Node->GetChildCount() - 1]->GetChildCount() >= 1;
			if (bIsMacro)
			{
				FSnippetSplicer Splicer(Source);
				Check(TEXT("An item is added"), AtomNum + 1, Splicer, Splicer.AppendArgument(*Node, TEXTVIEW("appended_item")));

				FSnippetSplicer LineSplicer(Source);
				Check(TEXT("A member is added"), AtomNum + 1, LineSplicer, LineSplicer.AppendMember(*Node, TEXTVIEW("appended_item")));

				FSnippetSplicer FunctionSplicer(Source);
				Check(TEXT("A member of several lines is added"), AtomNum + 3, FunctionSplicer, FunctionSplicer.AppendMember(*Node, TEXTVIEW("appended_item():int =\n    1")));

				// Every two of its items removed, alone and with one added.
				const Verse::Vst::Node& Pairs = *Node->GetChildren()[Node->GetChildCount() - 1];
				for (int32 First = 0; First < Pairs.GetChildCount(); ++First)
				{
					for (int32 Second = First + 1; Second < Pairs.GetChildCount() && Pairs.GetChildCount() >= 3; ++Second)
					{
						const Verse::Vst::Node& FirstItem = *Pairs.GetChildren()[First];
						const Verse::Vst::Node& SecondItem = *Pairs.GetChildren()[Second];
						if (FirstItem.GetElementType() == Verse::Vst::NodeType::Comment || SecondItem.GetElementType() == Verse::Vst::NodeType::Comment)
						{
							continue;
						}

						const int32 LeftNum = AtomNum - CountAtoms(FirstItem) - CountAtoms(SecondItem);
						FSnippetSplicer PairSplicer(Source);
						Check(TEXT("Two items are removed"), LeftNum, PairSplicer, PairSplicer.RemoveNode(FirstItem) && PairSplicer.RemoveNode(SecondItem));

						FSnippetSplicer PairAndOneSplicer(Source);
						Check(TEXT("Two items are removed and one added"), LeftNum + 1, PairAndOneSplicer,
							PairAndOneSplicer.RemoveNode(SecondItem) && PairAndOneSplicer.AppendArgument(*Node, TEXTVIEW("appended_item")) && PairAndOneSplicer.RemoveNode(FirstItem));
					}
				}

				// Its first item removed and one added, and its last.
				const Verse::Vst::Node& Items = *Node->GetChildren()[Node->GetChildCount() - 1];
				for (const int32 Index : { 0, Items.GetChildCount() - 1 })
				{
					const Verse::Vst::Node& Item = *Items.GetChildren()[Index];
					if (Items.GetChildCount() >= 2 && Item.GetElementType() != Verse::Vst::NodeType::Comment)
					{
						FSnippetSplicer MemberSplicer(Source);
						Check(TEXT("An item is removed and a member of several lines added"), AtomNum - CountAtoms(Item) + 3, MemberSplicer,
							MemberSplicer.RemoveNode(Item) && MemberSplicer.AppendMember(*Node, TEXTVIEW("appended_item():int =\n    1")));

						FSnippetSplicer BothSplicer(Source);
						Check(TEXT("An item is removed and one added"), AtomNum - CountAtoms(Item) + 1, BothSplicer, BothSplicer.RemoveNode(Item) && BothSplicer.AppendArgument(*Node, TEXTVIEW("appended_item")));
					}
				}
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d edits written, %d refused."), EditNum, RefusedNum));
	for (const TPair<FString, int32>& Reason : RefusedReasons)
	{
		AddInfo(FString::Printf(TEXT("%d edits written, refused %d times: %s."), EditNum, Reason.Value, *Reason.Key));
	}
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2EveryFunctionTest, "EveryChangeOfEveryFunction")
bool FVerseCodeModelRegenerateAdversarial2EveryFunctionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	// Each spells F(X:int, Y:int):int with the statements A := X + 1, B := A * 2 and B.
	const TArray<FString> Written = {
		TEXT("c := class:\n    F(X:int, Y:int):int =\n        A := X + 1\n        B := A * 2\n        B\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int =\n    {\n        A := X + 1\n        B := A * 2\n        B\n    }\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int = { A := X + 1; B := A * 2; B }\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int = {\n        A := X + 1\n        B := A * 2\n        B }\n    Last:int = 0\n"),
		TEXT("c := class:\n    # About F.\n    F(X:int, Y:int):int = # header\n        # About A.\n        A := X + 1 # a\n        # About B.\n        B := A * 2 # b\n        # The result.\n        B # result\n        # The end.\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int =\n\n        A := X + 1\n\n        B := A * 2\n\n        B\n\n    Last:int = 0\n"),
		TEXT("c := class:\r\n\tF(X:int, Y:int):int =\r\n\t\tA := X + 1\r\n\t\tB := A * 2\r\n\t\tB\r\n\tLast:int = 0\r\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int =\n        A := X + 1; B := A * 2\n        B\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int,\n      Y:int):int =\n        A := X + 1\n        B := A * 2\n        B\n    Last:int = 0\n"),
		TEXT("c := class:\n    F<# f #>(<# x #>X<# c #>:<# i #>int<# d #>,<# y #>Y:int<# e #>)<# r #>:<# t #>int<# q #>=\n        A<# a #>:=<# b #>X<# p #>+<# o #>1\n        B := A * 2\n        B\n    Last:int = 0\n"),
		TEXT("c := class:\n    F(X:int, Y:int):int =\n        A  :=  X  +  1\n        B  :=  A  *  2\n        B"),
		TEXT("c := class {\n    F(X:int, Y:int):int = {\n        A := X + 1;\n        B := A * 2;\n        B\n    }\n}\n"),
	};

	const TArray<FString> Headers = {
		TEXT("F(X:int, Y:int):int"),
		TEXT("G(X:int, Y:int):int"),
		TEXT("F(X:int):int"),
		TEXT("F(Y:int):int"),
		TEXT("F():int"),
		TEXT("F(X:int, Y:int, Z:int):int"),
		TEXT("F(W:int, X:int, Y:int):int"),
		TEXT("F(Y:int, X:int):int"),
		TEXT("F(X:float, Y:[]int):?int"),
		TEXT("F(X:int, Y:int)<transacts>:int"),
		TEXT("F<public>(X:int, Y:int):int"),
	};

	const TArray<FString> Bodies = {
		TEXT("A := X + 1\nB := A * 2\nB"),
		TEXT("A := X + 7\nB := A * 2\nB"),
		TEXT("A := X + 1\nB := Y * 2\nB"),
		TEXT("B := X * 2\nB"),
		TEXT("A := X + 1\nB"),
		TEXT("A := X + 1\nB := A * 2"),
		TEXT("Z := 0\nA := X + 1\nB := A * 2\nB"),
		TEXT("A := X + 1\nZ := 0\nB := A * 2\nB"),
		TEXT("A := X + 1\nB := A * 2\nB\nZ"),
		TEXT("A := X + 1\nB := A * 2\nZ\nB"),
		TEXT("X"),
		TEXT("Q := 1\nR := 2\nS := 3\nT"),
		TEXT("A := X + 1\nif (A > 0):\n    return A\nB := A * 2\nB"),
		TEXT("A := X + 1\nB := A * 2\nreturn B"),
		TEXT("A := X - 1\nB := A * 2\nB"),
		TEXT("A := (X + 1)\nB := A * 2\nB"),
		TEXT("A := \"X\"\nB := A * 2\nB"),
		TEXT("B := A * 2\nA := X + 1\nB"),
		TEXT("Z := 0\nB"),
	};

	const TFunction<void(const Verse::Vst::Node&, TArray<FString>&)> CollectAtoms = [&CollectAtoms](const Verse::Vst::Node& Node, TArray<FString>& OutAtoms)
	{
		switch (Node.GetElementType())
		{
		case Verse::Vst::NodeType::Identifier:
			OutAtoms.Add(Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()));
			break;

		case Verse::Vst::NodeType::IntLiteral:
			OutAtoms.Add(Private::ToFString(Node.As<Verse::Vst::IntLiteral>().GetSourceText()));
			break;

		case Verse::Vst::NodeType::StringLiteral:
			OutAtoms.Add(TEXT("\"") + Private::ToFString(Node.As<Verse::Vst::StringLiteral>().GetSourceText()) + TEXT("\""));
			break;

		case Verse::Vst::NodeType::Operator:
			OutAtoms.Add(Private::ToFString(Node.As<Verse::Vst::Operator>().GetSourceText()));
			break;

		default:
			break;
		}

		if (Node.GetAux().IsValid())
		{
			CollectAtoms(*Node.GetAux(), OutAtoms);
		}

		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
		{
			CollectAtoms(*Child, OutAtoms);
		}
	};

	int32 EditNum = 0;
	int32 ErrorNum = 0;
	TSet<FString> Reported;
	for (const FString& Text : Written)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		const Verse::Vst::Node* Function = Root.IsSet() ? FindDefinition(**Root, TEXT("F")) : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("The text parses and declares F:\n%s"), *Visible(Text)), Function))
		{
			continue;
		}

		const FSourceText Source{ FString(Text) };
		TArray<FString> AtomsAround;
		CollectAtoms(**Root, AtomsAround);
		TArray<FString> OldAtoms;
		CollectAtoms(*Function, OldAtoms);

		for (int32 HeaderIndex = 0; HeaderIndex < Headers.Num(); ++HeaderIndex)
		{
			for (int32 BodyIndex = 0; BodyIndex < Bodies.Num(); ++BodyIndex)
			{
				const FString NewText = Headers[HeaderIndex] + TEXT(" =\n    ") + Bodies[BodyIndex].Replace(TEXT("\n"), TEXT("\n    "));
				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> NewRoot = Private::ParseVerseText(NewText);
				const Verse::Vst::Node* NewFunction = NewRoot.IsSet() && (*NewRoot)->GetChildCount() == 1 ? &*(*NewRoot)->GetChildren()[0] : nullptr;
				if (NewFunction == nullptr || NewFunction->GetElementType() != Verse::Vst::NodeType::Definition)
				{
					AddError(FString::Printf(TEXT("The new function does not parse as one definition:\n%s"), *Visible(NewText)));
					continue;
				}

				FSnippetSplicer Splicer(Source);
				FString Result;
				if (!Splicer.ReplaceNodeWith(*Function, NewText) || !Splicer.Apply(Result))
				{
					AddError(FString::Printf(TEXT("Refused (%s). The text:\n%s\nThe new function:\n%s"), *Splicer.GetFailureReason(), *Visible(Text), *Visible(NewText)));
					continue;
				}

				++EditNum;

				// The names, literals and operators of the text, with those of the new function in place of the old one's.
				TArray<FString> Expected = AtomsAround;
				for (const FString& Atom : OldAtoms)
				{
					Expected.RemoveSingle(Atom);
				}
				CollectAtoms(*NewFunction, Expected);
				Expected.Sort();

				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
				TArray<FString> Got;
				if (Reparsed.IsSet())
				{
					CollectAtoms(**Reparsed, Got);
					Got.Sort();
				}

				FString Problem;
				if (!Reparsed.IsSet())
				{
					Problem = TEXT("what is written does not parse");
				}
				else if (Got != Expected)
				{
					Problem = FString::Printf(TEXT("what is written spells [%s], not [%s]"), *FString::Join(Got, TEXT(" ")), *FString::Join(Expected, TEXT(" ")));
				}

				// Once for each way of writing the function and each new body, whatever the new header.
				bool bAlreadyReported = false;
				if (!Problem.IsEmpty())
				{
					++ErrorNum;
					Reported.Add(FString::Printf(TEXT("%s|%d"), *Text, BodyIndex), &bAlreadyReported);
				}

				if (!Problem.IsEmpty() && !bAlreadyReported)
				{
					AddError(FString::Printf(TEXT("%s.\nThe text:\n%s\nThe new function:\n%s\nWritten:\n%s"), *Problem, *Visible(Text), *Visible(NewText), *Visible(Result)));
				}
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d function edits written, %d wrong."), EditNum, ErrorNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial2PairsTest, "EveryTwoEditsAtOnce")
bool FVerseCodeModelRegenerateAdversarial2PairsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FOp
	{
		const TCHAR* Name;

		/** False, with no failure reason in the splicer, when the text does not have what the edit is made to. */
		TFunction<bool(FSnippetSplicer&, const Verse::Vst::Snippet&)> Apply;

		/** Where the writer makes an edit of this kind among those of one regeneration: the lower first. */
		int32 Rank = 0;
	};

	constexpr int32 AttributeRank = 1;
	constexpr int32 StorageRank = 2;
	constexpr int32 ReplacementRank = 3;
	constexpr int32 ArgumentRank = 4;
	constexpr int32 MemberRank = 5;
	constexpr int32 RemovalRank = 6;
	constexpr int32 SupertypeRank = 7;
	constexpr int32 UsingRank = 8;

	const auto FindClassMacro = [](const Verse::Vst::Snippet& Root, const TCHAR* Name)
	{
		const Verse::Vst::Node* Definition = FindDefinition(Root, Name);
		return Definition != nullptr ? FindMacro(*Definition, TEXT("class")) : nullptr;
	};

	const auto AddMember = [FindClassMacro](const TCHAR* ClassName, const TCHAR* MemberText)
	{
		return [FindClassMacro, ClassName, MemberText](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
		{
			const Verse::Vst::Node* Macro = FindClassMacro(Root, ClassName);
			return Macro != nullptr && Splicer.AppendMember(*Macro, MemberText);
		};
	};

	const auto AddAttribute = [](const TCHAR* Name, const TCHAR* AttributeText)
	{
		return [Name, AttributeText](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
		{
			const Verse::Vst::Node* Definition = FindDefinition(Root, Name);
			return Definition != nullptr && Splicer.AppendAttribute(*Definition, AttributeText);
		};
	};

	const auto Remove = [](const TCHAR* Name)
	{
		return [Name](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
		{
			const Verse::Vst::Node* Definition = FindDefinition(Root, Name);
			return Definition != nullptr && Splicer.RemoveNode(*Definition);
		};
	};

	const TArray<FOp> Ops = {
		{ TEXT("a member is added to c"), AddMember(TEXT("c"), TEXT("M:int = 9")), MemberRank },
		{ TEXT("a function is added to c"), AddMember(TEXT("c"), TEXT("N():int =\n    9")), MemberRank },
		{ TEXT("a member is added to d"), AddMember(TEXT("d"), TEXT("O:int = 8")), MemberRank },
		{ TEXT("a member is added to e"), AddMember(TEXT("e"), TEXT("Q:int = 7")), MemberRank },
		{ TEXT("an argument is added to the archetype of B"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Macro = FindMacro(Root, TEXT("t"));
				return Macro != nullptr && Splicer.AppendArgument(*Macro, TEXTVIEW("R := 2"));
			}, ArgumentRank },
		{ TEXT("an attribute is added to c"), AddAttribute(TEXT("c"), TEXT("@on_c")), AttributeRank },
		{ TEXT("an attribute is added to d"), AddAttribute(TEXT("d"), TEXT("@on_d")), AttributeRank },
		{ TEXT("an attribute is added to e"), AddAttribute(TEXT("e"), TEXT("@on_e")), AttributeRank },
		{ TEXT("an attribute is added to D"), AddAttribute(TEXT("D"), TEXT("@on_member")), AttributeRank },
		{ TEXT("an attribute is added to F"), AddAttribute(TEXT("F"), TEXT("@on_function")), AttributeRank },
		{ TEXT("a using is added"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const FString ModulePath = TEXT("/Verse.org/Simulation");
				return Splicer.AppendUsings(Root, MakeArrayView(&ModulePath, 1));
			}, UsingRank },
		{ TEXT("c is removed"), Remove(TEXT("c")), RemovalRank },
		{ TEXT("d is removed"), Remove(TEXT("d")), RemovalRank },
		{ TEXT("e is removed"), Remove(TEXT("e")), RemovalRank },
		{ TEXT("A is removed"), Remove(TEXT("A")), RemovalRank },
		{ TEXT("B is removed"), Remove(TEXT("B")), RemovalRank },
		{ TEXT("F is removed"), Remove(TEXT("F")), RemovalRank },
		{ TEXT("D is removed"), Remove(TEXT("D")), RemovalRank },
		{ TEXT("D is made a var"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Name = FindIdentifier(Root, TEXT("D"));
				return Name != nullptr && Splicer.MakeVar(*Name);
			}, StorageRank },
		{ TEXT("e is given a supertype"),
			[FindClassMacro](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const FString Name = TEXT("c");
				const Verse::Vst::Node* Macro = FindClassMacro(Root, TEXT("e"));
				return Macro != nullptr && Splicer.AppendSupertypes(*Macro, MakeArrayView(&Name, 1));
			}, SupertypeRank },
		{ TEXT("d loses its supertype"),
			[FindClassMacro](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const Verse::Vst::Node* Macro = FindClassMacro(Root, TEXT("d"));
				return Macro != nullptr && Macro->GetChildCount() > 2 && Macro->GetChildren()[1]->GetChildCount() == 1 && Splicer.RemoveNode(*Macro->GetChildren()[1]->GetChildren()[0]);
			}, RemovalRank },
		{ TEXT("a statement is added to F"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)
			{
				const FString NewText = TEXT("F(X:int):int =\n    X\n    X + 1");
				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> NewRoot = Private::ParseVerseText(NewText);
				const Verse::Vst::Node* Function = FindDefinition(Root, TEXT("F"));
				return Function != nullptr && NewRoot.IsSet() && (*NewRoot)->GetChildCount() == 1 && Splicer.ReplaceNodeWith(*Function, NewText);
			}, ReplacementRank },
	};

	const TArray<FString> Texts = {
		TEXT("using { /Verse.org/Random }\nc := class:\n    A:int = 1\n    B:t = t:\n        P := 1\nd := class(c):\n    D:int = 2\n    F(X:int):int =\n        X\ne := class {}\n"),
		TEXT("using { /Verse.org/Random }\n\nc := class:\n    A:int = 1\n    B:t = t:\n        P := 1\n\nd := class(c):\n    D:int = 2\n    F(X:int):int =\n        X\n\ne := class {}\n"),
		TEXT("c := class:\n\tA:int = 1\n\tB:t = t:\n\t\tP := 1\nd := class(c):\n\tD:int = 2\n\tF(X:int):int =\n\t\tX\ne := class {}"),
		TEXT("m := module:\n    c := class:\n        A:int = 1\n        B:t = t:\n            P := 1\n    d := class(c):\n        D:int = 2\n        F(X:int):int =\n            X\ne := class {}\n"),
	};

	enum class EOutcome : uint8
	{
		Written,
		NotApplicable,
		Refused
	};

	const auto Run = [](const FString& Text, TConstArrayView<const FOp*> Edits, FString& OutText, FString& OutReason)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		if (!Root.IsSet())
		{
			return EOutcome::NotApplicable;
		}

		const FSourceText Source{ FString(Text) };
		FSnippetSplicer Splicer(Source);
		for (const FOp* Edit : Edits)
		{
			if (!Edit->Apply(Splicer, **Root))
			{
				OutReason = Splicer.GetFailureReason();
				return OutReason.IsEmpty() ? EOutcome::NotApplicable : EOutcome::Refused;
			}
		}

		if (!Splicer.Apply(OutText))
		{
			OutReason = Splicer.GetFailureReason();
			return EOutcome::Refused;
		}

		return EOutcome::Written;
	};

	int32 PairNum = 0;
	int32 DifferentNum = 0;
	int32 RefusedNum = 0;
	for (const FString& Text : Texts)
	{
		for (int32 First = 0; First < Ops.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Ops.Num(); ++Second)
			{
				// In the order the writer makes the edits of one regeneration.
				const bool bFirstIsMadeFirst = Ops[First].Rank <= Ops[Second].Rank;
				const FOp* Both[] = { &Ops[bFirstIsMadeFirst ? First : Second], &Ops[bFirstIsMadeFirst ? Second : First] };
				const FOp* FirstOnly[] = { &Ops[First] };
				const FOp* SecondOnly[] = { &Ops[Second] };

				// One after the other, in both orders: either is what the two at once may give.
				FString Reason;
				FString AfterFirst;
				FString FirstThenSecond;
				const bool bFirstThenSecond = Run(Text, FirstOnly, AfterFirst, Reason) == EOutcome::Written && Run(AfterFirst, SecondOnly, FirstThenSecond, Reason) == EOutcome::Written;

				FString AfterSecond;
				FString SecondThenFirst;
				const bool bSecondThenFirst = Run(Text, SecondOnly, AfterSecond, Reason) == EOutcome::Written && Run(AfterSecond, FirstOnly, SecondThenFirst, Reason) == EOutcome::Written;
				if (!bFirstThenSecond || !bSecondThenFirst)
				{
					continue;
				}

				++PairNum;

				FString AtOnce;
				const EOutcome Outcome = Run(Text, Both, AtOnce, Reason);
				if (Outcome != EOutcome::Written)
				{
					++RefusedNum;
					AddError(FString::Printf(TEXT("'%s' and '%s' at once are refused (%s), and are written one after the other. The text:\n%s"), Ops[First].Name, Ops[Second].Name, *Reason, *Visible(Text)));
				}
				else if (AtOnce != FirstThenSecond && AtOnce != SecondThenFirst)
				{
					++DifferentNum;
					AddError(FString::Printf(TEXT("'%s' and '%s' at once do not give what they give one after the other.\nAt once:\n%s\nOne after the other:\n%s"),
						Ops[First].Name, Ops[Second].Name, *Visible(AtOnce), *Visible(FirstThenSecond)));
				}
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d pairs of edits written, %d differ, %d refused."), PairNum, DifferentNum, RefusedNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3EveryBodyTest, "EveryBodyAsEveryOther")
bool FVerseCodeModelRegenerateAdversarial3EveryBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	TArray<TArray<FString>> Bodies = {
		{ TEXT("A := X + 1"), TEXT("B := A * 2"), TEXT("B") },
		{ TEXT("A := G(X)"), TEXT("B") },
		{ TEXT("A := G[X]"), TEXT("B") },
		{ TEXT("A := G(X, Y)"), TEXT("B") },
		{ TEXT("A := \"vw\""), TEXT("B") },
		{ TEXT("A := \"v\\tw\""), TEXT("B") },
		{ TEXT("A := 'a'"), TEXT("B") },
		{ TEXT("A := 'b'"), TEXT("B") },
		{ TEXT("if (X > 0):\n    return 1"), TEXT("B") },
		{ TEXT("if (X >= 0):\n    return 1"), TEXT("B") },
		{ TEXT("if (X > 0):\n    return 1\nelse:\n    return 2"), TEXT("B") },
		{ TEXT("if (X > 0):\n    A := 1\n    return A"), TEXT("B") },
		{ TEXT("if (X > 0):\n    A := 1\n    return A\nelse:\n    return 2"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    G(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    G(I)\n    H(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    H(I)\n    G(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X, I > Y):\n    G(I)"), TEXT("B") },
		{ TEXT("var S:int = 0"), TEXT("set S += X"), TEXT("S") },
		{ TEXT("var S:int = 0"), TEXT("set S = X"), TEXT("S") },
		{ TEXT("var S:int = 0"), TEXT("set S -= X"), TEXT("S") },
		{ TEXT("S:int = 0"), TEXT("set S -= X"), TEXT("S") },
		{ TEXT("A := -X"), TEXT("B") },
		{ TEXT("A := X?"), TEXT("B") },
		{ TEXT("A := not X?"), TEXT("B") },
		{ TEXT("A := X.Y"), TEXT("B") },
		{ TEXT("A := X.Y.Z"), TEXT("B") },
		{ TEXT("A := X.Y(Z)"), TEXT("B") },
		{ TEXT("A := X.Y[Z]"), TEXT("B") },
		{ TEXT("A := array{X, Y}"), TEXT("B") },
		{ TEXT("A := array{X}"), TEXT("B") },
		{ TEXT("A := array{}"), TEXT("B") },
		{ TEXT("A := (X, Y)"), TEXT("B") },
		{ TEXT("A := X < Y"), TEXT("B") },
		{ TEXT("A := X <= Y"), TEXT("B") },
		{ TEXT("A := X = Y"), TEXT("B") },
		{ TEXT("A := X <> Y"), TEXT("B") },
		{ TEXT("A := X and Y"), TEXT("B") },
		{ TEXT("A := X or Y"), TEXT("B") },
		{ TEXT("return X") },
		{ TEXT("X") },
		{ TEXT("A := X[Y]"), TEXT("B") },
		{ TEXT("A := X(Y)"), TEXT("B") },
		{ TEXT("A := option{X}"), TEXT("B") },
		{ TEXT("A := 1.5"), TEXT("B") },
		{ TEXT("A := 2.5"), TEXT("B") },
		{ TEXT("A := X * Y"), TEXT("B") },
		{ TEXT("A := X / Y"), TEXT("B") },
		{ TEXT("A := X - Y"), TEXT("B") },
		{ TEXT("A := if (X > 0) then 1 else 2"), TEXT("B") },
		{ TEXT("A := if (X > 0) then 3 else 2"), TEXT("B") },
		{ TEXT("block:\n    G(X)"), TEXT("B") },
		{ TEXT("loop:\n    break"), TEXT("B") },
		{ TEXT("G(X)"), TEXT("G(Y)"), TEXT("G(X)"), TEXT("B") },
		{ TEXT("G(Y)"), TEXT("G(X)"), TEXT("G(Y)"), TEXT("B") },
		{ TEXT("A := X + 1 + Y"), TEXT("B") },
		{ TEXT("A := X + (1 + Y)"), TEXT("B") },
		{ TEXT("A := G(?N := 1)"), TEXT("B") },
		{ TEXT("A := G(?N := 2, ?M := 3)"), TEXT("B") },
		{ TEXT("A := map{1 => X}"), TEXT("B") },
		{ TEXT("A:int = X"), TEXT("B") },
		{ TEXT("A:float = X"), TEXT("B") },
		{ TEXT("A := c{P := X}"), TEXT("B") },
		{ TEXT("A := c{P := X, Q := Y}"), TEXT("B") },
		{ TEXT("A := c:\n    P := X\n    Q := Y"), TEXT("B") },
	};

	// Strings that interpolate: the printer does not print the part between braces alone.
	Bodies.Add({ TEXT("A := \"v{X}w\""), TEXT("B") });
	Bodies.Add({ TEXT("A := \"q{X}w\""), TEXT("B") });
	Bodies.Add({ TEXT("A := \"v{Y}w\""), TEXT("B") });
	Bodies.Add({ TEXT("A := \"v{X}\""), TEXT("B") });

	CheckEveryBodyAsEveryOther(*this, Bodies);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3EveryNestedBodyTest, "EveryNestedBodyAsEveryOther")
bool FVerseCodeModelRegenerateAdversarial3EveryNestedBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<TArray<FString>> Bodies = {
		{ TEXT("G(X)"), TEXT("B") },
		{ TEXT("G(X, Y)"), TEXT("B") },
		{ TEXT("G(Y, X)"), TEXT("B") },
		{ TEXT("G()"), TEXT("B") },
		{ TEXT("G(X, Y, 1)"), TEXT("B") },
		{ TEXT("G(1, X, Y)"), TEXT("B") },
		{ TEXT("G(\n    X,\n    Y)"), TEXT("B") },
		{ TEXT("G(\n    X,\n    Y,\n    1)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)\nelse:\n    G(Y)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)\nelse if (Y > 0):\n    G(Y)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)\nelse if (Y > 0):\n    G(Y)\nelse:\n    G(1)"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X) }"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X); G(Y) }"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X) } else { G(Y) }"), TEXT("B") },
		{ TEXT("if (X > 0, Y > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0) then G(X) else G(Y)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    if (I > 0):\n        G(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    if (I > 0):\n        G(I)\n        G(Y)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    if (I > 0):\n        G(I)\n    G(Y)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    G(Y)\n    if (I > 0):\n        G(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    if (I > 0):\n        G(I)"), TEXT("G(Y)"), TEXT("B") },
		{ TEXT("A := (X + 1) * 2"), TEXT("B") },
		{ TEXT("A := X + 1 * 2"), TEXT("B") },
		{ TEXT("A := -1"), TEXT("B") },
		{ TEXT("A := 1"), TEXT("B") },
		{ TEXT("A := \"a\\\"b\""), TEXT("B") },
		{ TEXT("A := \"a\\\"c\""), TEXT("B") },
		{ TEXT("A := \"\""), TEXT("B") },
		{ TEXT("A := X?.Y"), TEXT("B") },
		{ TEXT("A := X.Y"), TEXT("B") },
		{ TEXT("defer:\n    G(X)"), TEXT("B") },
		{ TEXT("G(1)"), TEXT("G(2)"), TEXT("G(3)"), TEXT("G(4)"), TEXT("B") },
		{ TEXT("G(1)"), TEXT("G(3)"), TEXT("G(4)"), TEXT("B") },
		{ TEXT("G(2)"), TEXT("G(1)"), TEXT("G(3)"), TEXT("G(4)"), TEXT("B") },
		{ TEXT("G(1)"), TEXT("G(2)"), TEXT("G(9)"), TEXT("G(3)"), TEXT("G(4)"), TEXT("B") },
		{ TEXT("G(4)"), TEXT("G(3)"), TEXT("G(2)"), TEXT("G(1)"), TEXT("B") },
		{ TEXT("A := array{X, Y, 1}"), TEXT("B") },
		{ TEXT("A := array{\n    X,\n    Y}"), TEXT("B") },
		{ TEXT("A := array{\n    X,\n    Y,\n    1}"), TEXT("B") },
		{ TEXT("A := array:\n    X\n    Y"), TEXT("B") },
		{ TEXT("A := array:\n    X\n    Y\n    1"), TEXT("B") },
		{ TEXT("A := G(H(X), H(Y))"), TEXT("B") },
		{ TEXT("A := G(H(X, 1), H(Y))"), TEXT("B") },
		{ TEXT("A := c{P := X}.Q"), TEXT("B") },
		{ TEXT("var A:int = X"), TEXT("set A = A + 1"), TEXT("B") },
		{ TEXT("var A:int = X"), TEXT("set A = A + 2"), TEXT("set A = A + 1"), TEXT("B") },
		{ TEXT("G(X); G(Y)"), TEXT("B") },
		{ TEXT("G(X); G(Y); G(1)"), TEXT("B") },
	};

	CheckEveryBodyAsEveryOther(*this, Bodies);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3EveryHeaderTest, "EveryHeaderAsEveryOther")
bool FVerseCodeModelRegenerateAdversarial3EveryHeaderTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Headers = {
		TEXT("F(X:int, Y:int):int"),
		TEXT("F<public>(X:int, Y:int):int"),
		TEXT("F<private>(X:int, Y:int):int"),
		// One order of two specifiers only: the same specifiers in another order mean the same, and are left as they are.
		TEXT("F<public><final>(X:int, Y:int):int"),
		TEXT("F(X:int, Y:int)<transacts>:int"),
		TEXT("F(X:int, Y:int)<decides>:int"),
		TEXT("F(X:int, Y:int)<transacts><decides>:int"),
		TEXT("F<public>(X:int, Y:int)<transacts>:int"),
		TEXT("F(X:int, ?Y:int = 1):int"),
		TEXT("F(X:int, ?Y:int = 2):int"),
		TEXT("F(X:int, ?Y:int):int"),
		TEXT("F(X:int, Y:[]int):int"),
		TEXT("F(X:int, Y:?int):int"),
		TEXT("F(X:int, Y:[int]int):int"),
		TEXT("F(X:int, Y:tuple(int, int)):int"),
		TEXT("F(X:int, Y:tuple(int, float)):int"),
		TEXT("F(X:int, Y:type{_(:int):int}):int"),
		TEXT("F(X:int, Y:type{_(:int)<decides>:int}):int"),
		TEXT("F(X:int, Y:int):?int"),
		TEXT("F(X:int, Y:int):[]int"),

		TEXT("F(X:int, (Y:int, Z:int)):int"),
		TEXT("F(X:int, Y:t where t:type):int"),
		TEXT("(X:int).F(Y:int):int"),
		TEXT("F<override>(X:int, Y:int)<suspends>:int"),
	};

	const TArray<FString> Statements = { TEXT("A := X + 1"), TEXT("A") };

	FFunctionEditStats Stats;
	for (int32 OldIndex = 0; OldIndex < Headers.Num(); ++OldIndex)
	{
		if (!Private::ParseVerseText(WriteFunction(Headers[OldIndex], Statements)).IsSet())
		{
			AddError(FString::Printf(TEXT("The header %d does not parse."), OldIndex));
			continue;
		}

		for (int32 NewIndex = 0; NewIndex < Headers.Num(); ++NewIndex)
		{
			CheckFunctionEdit(*this, Headers[OldIndex], Statements, Headers[NewIndex], Statements,
				FString::Printf(TEXT("header %d as header %d"), OldIndex, NewIndex), Stats);
		}
	}

	AddInfo(FString::Printf(TEXT("%d function edits written: %d refused, %d wrong."), Stats.EditNum, Stats.RefusedNum, Stats.WrongNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3FunctionsTest, "ChangedFunctions3")
bool FVerseCodeModelRegenerateAdversarial3FunctionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const auto MakeFixture = [](const TCHAR* Members)
	{
		return FString(TEXT("av_subject<public> := class:\n")) + Members;
	};

	TArray<FCase> Cases;

	// What a statement spells that is in none of its names: the operator of a comparison and of an assignment, `:=`
	// against `:` and `=`, the brackets of a call.
	Cases.Add({ TEXT("a comparison is changed for another"),
		MakeFixture(TEXT("    Sign<public>(X:int):int =\n        if (X > 0):\n            return 1\n        0\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Sign"), TEXT("if (X >= 0):\n    return 1\n0")); },
		{ { TEXT("X > 0"), TEXT("X >= 0") } } });

	Cases.Add({ TEXT("an assignment is changed for another"),
		MakeFixture(TEXT("    Sum<public>(X:int):int =\n        var S:int = 1\n        set S += X\n        S\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Sum"), TEXT("var S:int = 1\nset S = X\nS")); },
		{ { TEXT("set S += X"), TEXT("set S = X") } } });

	Cases.Add({ TEXT("a constant declared with its type is declared without"),
		MakeFixture(TEXT("    Twice<public>(X:int):int =\n        A:int = X + X\n        A\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Twice"), TEXT("A := X + X\nA")); },
		{ { TEXT("A:int = X + X"), TEXT("A := X + X") } } });

	Cases.Add({ TEXT("a constant declared without its type is declared with it"),
		MakeFixture(TEXT("    Twice<public>(X:int):int =\n        A := X + X\n        A\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Twice"), TEXT("A:int = X + X\nA")); },
		{ { TEXT("A := X + X"), TEXT("A:int = X + X") } } });

	Cases.Add({ TEXT("a member of another object is set, then a local"),
		MakeFixture(TEXT("    var Total<public>:int = 0\n    Store<public>(O:av_subject, X:int):int =\n        var A:int = 0\n        set O.Total = X\n        A\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Store"), TEXT("var A:int = 0\nset A = X\nA")); },
		{ { TEXT("set O.Total = X"), TEXT("set A = X") } } });

	Cases.Add({ TEXT("a call that may fail is made one that may not"),
		MakeFixture(TEXT("    Check<public>(X:int)<transacts><decides>:int =\n        X > 0\n        X\n    Call<public>(X:int)<transacts><decides>:int =\n        Y := Check[X]\n        Y\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Call"), TEXT("Y := Check(X)\nY")); },
		{ { TEXT("Check[X]"), TEXT("Check(X)") } }, /*bCompiles*/ false });

	// Comments and blank lines around the statements of a body.
	Cases.Add({ TEXT("a statement followed by a block comment that ends on the next line is removed"),
		MakeFixture(TEXT("    Lead<public>(X:int):int =\n        A := X + 1\n        B := A <# a comment\n           on two lines #>\n        A\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Lead"), TEXT("A := X + 1\nA")); },
		{ { TEXT("        B := A <# a comment\n           on two lines #>\n"), TEXT("") } } });

	Cases.Add({ TEXT("the first of two statements on one line is given a block"),
		MakeFixture(TEXT("    Lead<public>(X:int):int =\n        var A:int = 0\n        set A = X; set A += 1\n        A\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Lead"), TEXT("var A:int = 0\nif (X > 0):\n    set A = X\nset A += 1\nA")); },
		{ { TEXT("        set A = X; set A += 1\n"), TEXT("        if (X > 0):\n            set A = X\n        set A += 1\n") } } });

	Cases.Add({ TEXT("a statement between two blank lines is removed"),
		MakeFixture(TEXT("    Gap<public>(X:int):int =\n        A := X + 1\n\n        B := A + 2\n\n        B\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Gap"), TEXT("A := X + 1\n\nA")); },
		{ { TEXT("        B := A + 2\n\n        B\n"), TEXT("        A\n") } } });

	Cases.Add({ TEXT("a char is changed"),
		MakeFixture(TEXT("    Letter<public>():char =\n        'a'\n")),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Letter"), TEXT("'b'")); },
		{ { TEXT("'a'"), TEXT("'b'") } } });

	Cases.Add({ TEXT("the access level of a function is changed in its declaration"),
		MakeFixture(TEXT("    Hidden<private>(X:int):int = X\n")),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Hidden = FindFunction(Scope, TEXT("Hidden"));
			return Hidden.IsValid() && Hidden->SetDeclarationText(Hidden->GetDeclarationText().Replace(TEXT("<private>"), TEXT("<protected>"), ESearchCase::CaseSensitive));
		},
		{ { TEXT("<private>"), TEXT("<protected>") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3MemberCommentsTest, "CommentsBesideMembers")
bool FVerseCodeModelRegenerateAdversarial3MemberCommentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const auto RemoveField = [](const TCHAR* FieldName)
	{
		return [FieldName](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(FieldName).bOk; };
	};

	const auto AddField = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindClass(Scope, TEXT("av_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a member under a block comment closed on a line of its own is removed"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    <# About Second,\n       on two lines.\n    #>\n    Second<public>:int = 2\n    Third<public>:int = 3\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("    <# About Second,\n       on two lines.\n    #>\n    Second<public>:int = 2\n"), TEXT("") } } });

	Cases.Add({ TEXT("a member under a block comment that holds a line starting with a hash is removed"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    <#\n    # About Second.\n    #>\n    Second<public>:int = 2\n    Third<public>:int = 3\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("    <#\n    # About Second.\n    #>\n    Second<public>:int = 2\n"), TEXT("") } } });

	Cases.Add({ TEXT("a member followed by an indented comment is removed"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    Second<public>:int = 2 <#> About Second,\n        on two lines.\n    Third<public>:int = 3\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("    Second<public>:int = 2 <#> About Second,\n        on two lines.\n"), TEXT("") } } });

	Cases.Add({ TEXT("a member is added after one followed by an indented comment"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    Second<public>:int = 2 <#> About Second,\n        on two lines.\n"),
		AddField,
		{ { TEXT("        on two lines.\n"), TEXT("        on two lines.\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a member is added after an indented comment on lines of its own"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    <#> About nothing,\n        on two lines.\n"),
		AddField,
		{ { TEXT("    First<public>:int = 1\n"), TEXT("    First<public>:int = 1\n    Added<public>:int = 5\n") } } });

	const FString BaseClass = TEXT("av_base<public> := class {}\n\n");

	Cases.Add({ TEXT("a first supertype is added to a class whose specifier follows a blank"),
		BaseClass + TEXT("av_subject<public> := class <final>:\n    First<public>:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("av_base"), EVerseCodeModelTestRoot::User)).bOk; },
		{ { TEXT("class <final>:"), TEXT("class <final>(av_base):") } } });

	Cases.Add({ TEXT("a first supertype is added to a class followed by a comment that holds an angle bracket"),
		BaseClass + TEXT("av_subject<public> := class<# -> a class #>:\n    First<public>:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("av_base"), EVerseCodeModelTestRoot::User)).bOk; },
		{ { TEXT("class<# -> a class #>:"), TEXT("class(av_base)<# -> a class #>:") } } });

	Cases.Add({ TEXT("the only supertype is removed, written after a comment that holds another"),
		BaseClass + TEXT("av_subject<public> := class(<# the <# only #> one #> av_base):\n    First<public>:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("av_base"), EVerseCodeModelTestRoot::User)).bOk; },
		{ { TEXT("class(<# the <# only #> one #> av_base):"), TEXT("class:") } } });

	Cases.Add({ TEXT("an access level is stated on a name followed by a comment that holds an angle bracket"),
		TEXT("av_subject<public> := class:\n    First<# -> the first #>:int = 1\n"),
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelField> First = FindClass(Scope, TEXT("av_subject"))->GetMutableField(TEXT("First")).Pin();
			return First.IsValid() && First->SetAccess(EVerseCodeModelAccess::Public);
		},
		{ { TEXT("First<# -> the first #>"), TEXT("First<public><# -> the first #>") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3InterpolatedTest, "InterpolatedStrings")
bool FVerseCodeModelRegenerateAdversarial3InterpolatedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;


	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    Greet<public>(Name:string):string =\n")
		TEXT("        \"Hello, {Name}!\"\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("the text before an interpolation is changed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Greet"), TEXT("\"Hi, {Name}!\"")); },
		{ { TEXT("Hello, "), TEXT("Hi, ") } } });

	Cases.Add({ TEXT("a parameter named in an interpolation is renamed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Greet = FindFunction(Scope, TEXT("Greet"));
			return Greet.IsValid() && Greet->RenameParameter(0, TEXT("Who"));
		},
		{ { TEXT("Greet<public>(Name:string)"), TEXT("Greet<public>(Who:string)") }, { TEXT("{Name}"), TEXT("{Who}") } } });

	Cases.Add({ TEXT("the text after an interpolation is changed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Greet"), TEXT("\"Hello, {Name}?\"")); },
		{ { TEXT("}!"), TEXT("}?") } } });

	// An interpolation calls ToString, which the fixture does not spell.
	for (FCase& Case : Cases)
	{
		Case.NativeVersePaths = { TEXT("/Verse.org/Verse") };
	}

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3StaleNeighbourTest, "StaleTextBesideWhatIsEdited")
bool FVerseCodeModelRegenerateAdversarial3StaleNeighbourTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FChange
	{
		const TCHAR* Name;

		FString Compiled;

		const TCHAR* From;

		const TCHAR* To;

		TFunction<bool(FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root)> Edit;

		/** What the edit is to give in the text as it is now, when it is not refused. */
		FString Expected;
	};

	const FString TwoClasses =
		TEXT("av_subject := class:\n")
		TEXT("    Count:int = 1\n")
		TEXT("\n")
		TEXT("av_other := class {}\n");

	const TArray<FChange> Changes = {
		{ TEXT("the last class of the file, its closing brace moved to the next line; a class is added under it"), TwoClasses,
			TEXT("class {}\n"), TEXT("class {\n}\n"),
			[](FSnippetSplicer& Splicer, const Verse::Vst::Snippet& Root) { return Splicer.AppendTopLevelDeclaration(Root, TEXTVIEW("av_new := class {}")); },
			TEXT("av_subject := class:\n    Count:int = 1\n\nav_other := class {\n}\nav_new := class {}\n") },
	};

	for (const FChange& Change : Changes)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Change.Compiled);
		const FString Changed = Change.Compiled.Replace(Change.From, Change.To, ESearchCase::CaseSensitive);
		if (!TestTrue(TEXT("The fixture parses"), Root.IsSet()) || !TestTrue(*FString::Printf(TEXT("'%s': the fixture is changed"), Change.Name), Changed != Change.Compiled))
		{
			continue;
		}

		const FSourceText Source{ FString(Changed) };
		if (!IsSourceOfSnippet(Source, **Root))
		{
			continue;
		}

		FSnippetSplicer Splicer(Source);
		FString Spliced;
		TSet<const Verse::Vst::Node*> Reparsed;
		if (!Change.Edit(Splicer, **Root) || !Splicer.VerifyEditedText(**Root, Reparsed) || !Splicer.Apply(Spliced))
		{
			continue;
		}

		// Not refused: what is written is then to be the edit made in the text as it is now.
		if (Spliced != Change.Expected)
		{
			AddError(FString::Printf(TEXT("'%s': the text is taken for the one the tree was parsed from, and the edit lands wrong.\nThe text as it is now:\n%s\nWritten:\n%s"), Change.Name, *Visible(Changed), *Visible(Spliced)));
		}
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3EveryValueTest, "EveryValueAndTypeAsEveryOther")
bool FVerseCodeModelRegenerateAdversarial3EveryValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Values = {
		TEXT("1"), TEXT("-1"), TEXT("1.5"), TEXT("-1.5"), TEXT("\"a\""), TEXT("\"\""), TEXT("'a'"), TEXT("true"),
		TEXT("array{}"), TEXT("array{1}"), TEXT("array{1, 2}"), TEXT("array{-1, 2}"), TEXT("array{\"a\", \"b\"}"), TEXT("array{array{1}, array{}}"),
		TEXT("c{}"), TEXT("c{P := 1}"), TEXT("c{P := 1, Q := 2}"), TEXT("d{P := 1}"), TEXT("c{P := d{Q := 2}}"),
		TEXT("e.A"), TEXT("e.B"), TEXT("m.e.A"), TEXT("(/p:)e.A"), TEXT("A"),
		TEXT("option{1}"), TEXT("option{}"), TEXT("(1, 2)"), TEXT("(1, 2, 3)"), TEXT("map{1 => 2}"), TEXT("map{1 => 2, 3 => 4}"),
		TEXT("G(1)"), TEXT("G[1]"), TEXT("1 + 2"), TEXT("(1 + 2)"),
	};

	const TArray<FString> Types = {
		TEXT("int"), TEXT("float"), TEXT("[]int"), TEXT("?int"), TEXT("[int]string"), TEXT("[string]int"), TEXT("tuple(int, int)"), TEXT("tuple(int, float)"),
		TEXT("type{_(:int):int}"), TEXT("type{_(:int)<decides>:int}"), TEXT("t(int)"), TEXT("t(float)"), TEXT("m.t"), TEXT("(/p:)t"), TEXT("[]?int"), TEXT("?[]int"), TEXT("[][]int"),
	};

	// How the field is written: its text before the type, between the type and the value, and after the value.
	struct FWritten
	{
		const TCHAR* Name;

		const TCHAR* BeforeType;

		const TCHAR* BetweenTypeAndValue;

		const TCHAR* AfterValue;
	};

	const TArray<FWritten> Layouts = {
		{ TEXT("plain"), TEXT("c := class:\n    V<public>:"), TEXT(" = "), TEXT("\n    Last:int = 0\n") },
		{ TEXT("commented"), TEXT("c := class:\n    # About V.\n    V<public> <# name #> : <# type #> "), TEXT(" <# is #> = <# value #> "), TEXT(" # tail\n    Last:int = 0\n") },
		{ TEXT("tabs and CRLF"), TEXT("c := class:\r\n\tV<public>:"), TEXT(" = "), TEXT("\r\n\tLast:int = 0\r\n") },
		{ TEXT("on one line"), TEXT("c := class { V<public>:"), TEXT(" = "), TEXT("; Last:int = 0 }\n") },
		{ TEXT("no final line break"), TEXT("c := class:\n    V<public>:"), TEXT(" = "), TEXT("") },
	};

	int32 EditNum = 0;
	int32 RefusedNum = 0;
	int32 WrongNum = 0;
	TSet<FString> Reported;
	const auto Check = [this, &EditNum, &RefusedNum, &WrongNum, &Reported](const FWritten& Layout, const FString& Type, const FString& Value, const FString& NewType, const FString& NewValue)
	{
		const FString Text = FString(Layout.BeforeType) + Type + Layout.BetweenTypeAndValue + Value + Layout.AfterValue;
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> NewRoot = Private::ParseVerseText(TEXT("V<public>:") + NewType + TEXT(" = ") + NewValue);
		const Verse::Vst::Node* Field = Root.IsSet() ? FindDefinition(**Root, TEXT("V")) : nullptr;
		const Verse::Vst::Node* NewField = NewRoot.IsSet() && (*NewRoot)->GetChildCount() == 1 ? &*(*NewRoot)->GetChildren()[0] : nullptr;
		if (Field == nullptr || NewField == nullptr || Field->GetChildCount() != 2 || NewField->GetChildCount() != 2
			|| Field->GetChildren()[0]->GetElementType() != Verse::Vst::NodeType::TypeSpec || NewField->GetChildren()[0]->GetElementType() != Verse::Vst::NodeType::TypeSpec)
		{
			AddError(FString::Printf(TEXT("Not a field with a type and a value: %s, or %s"), *OnOneLine(Text), *NewType));
			return;
		}

		const FSourceText Source{ FString(Text) };
		FSnippetSplicer Splicer(Source);
		FString Result;
		++EditNum;

		// As the writer does for a retyped field: the type, then the value, each replaced by a tree printed for it.
		bool bWritten = true;
		if (Type != NewType)
		{
			bWritten &= Splicer.ReplaceNodeWith(*Field->GetChildren()[0]->GetChildren()[1], NewType);
		}

		if (Value != NewValue)
		{
			bWritten &= Splicer.ReplaceNodeWith(*Field->GetChildren()[1], NewValue);
		}

		if (!bWritten || !Splicer.Apply(Result))
		{
			++RefusedNum;
			bool bAlreadyReported = false;
			Reported.Add(Value + TEXT(" => ") + NewValue + TEXT("|") + Type + TEXT(" => ") + NewType, &bAlreadyReported);
			if (!bAlreadyReported && Reported.Num() <= 40)
			{
				AddError(FString::Printf(TEXT("%s: refused (%s). The text: %s The new type and value: %s = %s"), Layout.Name, *Splicer.GetFailureReason(), *OnOneLine(Text), *NewType, *NewValue));
			}
			return;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
		const FString Expected = FString(Layout.BeforeType) + NewType + Layout.BetweenTypeAndValue + NewValue + Layout.AfterValue;
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ExpectedRoot = Private::ParseVerseText(Expected);
		if (!ExpectedRoot.IsSet() || (Reparsed.IsSet() && GetShape(**Reparsed) == GetShape(**ExpectedRoot)))
		{
			return;
		}

		++WrongNum;
		bool bAlreadyReported = false;
		Reported.Add(Value + TEXT(" => ") + NewValue + TEXT("|") + Type + TEXT(" => ") + NewType, &bAlreadyReported);
		if (!bAlreadyReported && Reported.Num() <= 40)
		{
			AddError(FString::Printf(TEXT("%s: what is written %s. The text: %s The new type and value: %s = %s Written: %s"), Layout.Name,
				Reparsed.IsSet() ? TEXT("does not spell the field with the new type and value") : TEXT("does not parse"), *OnOneLine(Text), *NewType, *NewValue, *OnOneLine(Result)));
		}
	};

	for (const FWritten& Layout : Layouts)
	{
		for (const FString& Value : Values)
		{
			for (const FString& NewValue : Values)
			{
				Check(Layout, TEXT("t"), Value, TEXT("t"), NewValue);
			}
		}

		for (const FString& Type : Types)
		{
			for (const FString& NewType : Types)
			{
				Check(Layout, Type, TEXT("1"), NewType, TEXT("1"));
				Check(Layout, Type, TEXT("array{1, 2}"), NewType, TEXT("\"a\""));
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d fields written: %d refused, %d wrong."), EditNum, RefusedNum, WrongNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3InitializersTest, "InitializersAfterTypes")
bool FVerseCodeModelRegenerateAdversarial3InitializersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Declarations = {
		TEXT("A:t(int)"),
		TEXT("B:[]int"),
		TEXT("C:?int"),
		TEXT("D:type{_(:int):int}"),
		TEXT("E:tuple(int, float)"),
		TEXT("F:[string]int"),
		TEXT("G<public>:int"),
		TEXT("var H<public>:(/Verse.org/Verse:)int"),
		TEXT("I:[][]?int"),
		TEXT("J:m.t"),
		TEXT("K : int"),
		TEXT("@editable L:int"),
	};

	for (const TCHAR* Tail : { TEXT(""), TEXT(" # tail"), TEXT(" <# tail #>"), TEXT("; Z:int = 0") })
	{
		for (const FString& Declaration : Declarations)
		{
			const FString Text = TEXT("c := class:\n    ") + Declaration + Tail + TEXT("\n    Last:int = 0\n");
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
			const Verse::Vst::Node* Name = Root.IsSet() ? FindIdentifier(**Root, *Declaration.Mid(Declaration.Find(TEXT(":")) - 1 - (Declaration.Contains(TEXT("<public>")) ? 8 : 0) - (Declaration.Contains(TEXT(" :")) ? 1 : 0), 1)) : nullptr;
			const Verse::Vst::Node* TypeSpec = Name;
			while (TypeSpec != nullptr && TypeSpec->GetElementType() != Verse::Vst::NodeType::TypeSpec)
			{
				TypeSpec = TypeSpec->GetParent();
			}

			if (!TestNotNull(*FString::Printf(TEXT("The text parses and declares with a type:\n%s"), *Visible(Text)), TypeSpec))
			{
				continue;
			}

			const FSourceText Source{ FString(Text) };
			FSnippetSplicer Splicer(Source);
			FString Result;
			if (!TestTrue(*FString::Printf(TEXT("'%s' is given a value"), *Declaration), Splicer.AppendInitializer(*TypeSpec, TEXTVIEW("Zz")) && Splicer.Apply(Result)))
			{
				continue;
			}

			TestSameText(*this, FString::Printf(TEXT("'%s%s' given a value"), *Declaration, Tail), Text.Replace(*(Declaration + Tail), *(Declaration + TEXT(" = Zz") + Tail), ESearchCase::CaseSensitive), Result);
		}
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3DeclarationsTest, "EveryDeclarationGivenVarSpecifierAttribute")
bool FVerseCodeModelRegenerateAdversarial3DeclarationsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Declarations = {
		TEXT("Xx:int = 1"),
		TEXT("Xx<public>:int = 1"),
		TEXT("@editable Xx:int = 1"),
		TEXT("@editable\n    Xx<public>:int = 1"),
		TEXT("<# c #> Xx:int = 1"),
		TEXT("Xx <# c #> :int = 1"),
		TEXT("(super:)Xx:int = 1"),
		TEXT("Aa:int = 1; Xx:int = 2"),
		TEXT("Xx:int"),
		TEXT("Xx:int = 1 # tail"),
		TEXT("var Xx:int = 1"),
		TEXT("var<private> Xx<public>:int = 1"),
		TEXT("@editable var Xx:int = 1"),
		TEXT("var <# c #> Xx:int = 1"),
	};

	struct FWritten
	{
		const TCHAR* Name;

		const TCHAR* Before;

		const TCHAR* After;

		bool bUsesTabsAndCrLf;
	};

	const TArray<FWritten> Layouts = {
		{ TEXT("on lines"), TEXT("c := class:\n    First:int = 0\n    "), TEXT("\n    Last:int = 0\n"), false },
		{ TEXT("tabs and CRLF"), TEXT("c := class:\n    First:int = 0\n    "), TEXT("\n    Last:int = 0\n"), true },
		{ TEXT("first in its class"), TEXT("# The file.\nc := class:\n    "), TEXT("\n"), false },
		{ TEXT("no final line break"), TEXT("c := class:\n    First:int = 0\n    "), TEXT(""), false },
		{ TEXT("between braces"), TEXT("c := class {\n    "), TEXT(" }\n"), false },
	};

	const TArray<FString> Starts = { TEXT("Xx"), TEXT("(super:)Xx"), TEXT("var") };
	const auto StartsDeclaration = [&Starts](const FString& Text, int32 Index)
	{
		return Starts.ContainsByPredicate([&Text, Index](const FString& Start) { return FStringView(Text).RightChop(Index).StartsWith(Start, ESearchCase::CaseSensitive); });
	};

	int32 EditNum = 0;
	for (const FWritten& Layout : Layouts)
	{
		for (const FString& Declaration : Declarations)
		{
			// A line comment would take the closing brace with it.
			if (Declaration.Contains(TEXT(" # ")) && FStringView(Layout.After).StartsWith(TEXT(" }")))
			{
				continue;
			}

			FString Text = Layout.Before + Declaration + Layout.After;
			if (Layout.bUsesTabsAndCrLf)
			{
				Text = Text.Replace(TEXT("    "), TEXT("\t")).Replace(TEXT("\n"), TEXT("\r\n"));
			}

			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
			const Verse::Vst::Node* Name = Root.IsSet() ? FindIdentifier(**Root, TEXT("Xx")) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("The text parses and declares Xx:\n%s"), *Visible(Text)), Name))
			{
				continue;
			}

			const Verse::Vst::Node* Declared = Name;
			const Verse::Vst::Node* Mutation = nullptr;
			while (Declared->GetParent() != nullptr && &*Declared->GetParent()->GetChildren()[0] == Declared
				&& (Declared->GetParent()->GetElementType() == Verse::Vst::NodeType::Definition
					|| Declared->GetParent()->GetElementType() == Verse::Vst::NodeType::TypeSpec
					|| Declared->GetParent()->GetElementType() == Verse::Vst::NodeType::Mutation))
			{
				Declared = Declared->GetParent();
				if (Declared->GetElementType() == Verse::Vst::NodeType::Mutation)
				{
					Mutation = Declared;
				}
			}

			const FSourceText Source{ FString(Text) };
			const auto Report = [this, &Layout, &Text](const TCHAR* What, const FString& Result)
			{
				AddError(FString::Printf(TEXT("%s, %s: not its own text put in or taken out where it belongs.\nThe text:\n%s\nWritten:\n%s"), What, Layout.Name, *Visible(Text), *Visible(Result)));
			};

			const auto Splice = [this, &Source, &EditNum](TFunctionRef<bool(FSnippetSplicer&)> Edit, FString& OutResult)
			{
				FSnippetSplicer Splicer(Source);
				++EditNum;
				if (!Edit(Splicer) || !Splicer.Apply(OutResult))
				{
					OutResult = FString::Printf(TEXT("(refused: %s)"), *Splicer.GetFailureReason());
					return false;
				}

				return Private::ParseVerseText(OutResult).IsSet();
			};

			FString Result;
			if (Mutation == nullptr)
			{
				const bool bSpliced = Splice([Name](FSnippetSplicer& Splicer) { return Splicer.MakeVar(*Name); }, Result);
				const int32 Index = Result.Find(TEXT("var "), ESearchCase::CaseSensitive);
				if (!bSpliced || Index == INDEX_NONE || Result.Left(Index) + Result.RightChop(Index + 4) != Text || !StartsDeclaration(Text, Index))
				{
					Report(TEXT("`var` written"), Result);
				}
			}
			else
			{
				const bool bSpliced = Splice([Mutation](FSnippetSplicer& Splicer) { return Splicer.MakeValue(*Mutation); }, Result);
				const int32 Index = Text.Find(TEXT("var"), ESearchCase::CaseSensitive);
				const int32 RemovedLen = Text.Len() - Result.Len();
				if (!bSpliced || RemovedLen < 4 || Text.Left(Index) + Text.RightChop(Index + RemovedLen) != Result
					|| Text.Mid(Index, RemovedLen).Contains(TEXT("Xx")) || Text.Mid(Index, RemovedLen).Contains(TEXT("#")))
				{
					Report(TEXT("`var` taken off"), Result);
				}
			}

			{
				const bool bSpliced = Splice([Name](FSnippetSplicer& Splicer) { return Splicer.AppendSpecifier(*Name, TEXTVIEW("internal")); }, Result);
				const int32 Index = Result.Find(TEXT("<internal>"), ESearchCase::CaseSensitive);

				// After the name and the specifiers it has, or after a comment that follows them: the name is then to
				// have the specifier in the text as it parses.
				const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
				const Verse::Vst::Node* NewName = Reparsed.IsSet() ? FindIdentifier(**Reparsed, TEXT("Xx")) : nullptr;
				const int32 SpecifierNum = Name->GetAux().IsValid() ? Name->GetAux()->GetChildCount() : 0;
				const bool bHasSpecifier = NewName != nullptr && NewName->GetAux().IsValid() && NewName->GetAux()->GetChildCount() == SpecifierNum + 1
					&& FindIdentifier(*NewName->GetAux()->GetChildren()[SpecifierNum], TEXT("internal")) != nullptr;
				if (!bSpliced || Index == INDEX_NONE || Result.Left(Index) + Result.RightChop(Index + 10) != Text || !bHasSpecifier)
				{
					Report(TEXT("A specifier written"), Result);
				}
			}

			{
				const bool bSpliced = Splice([Declared](FSnippetSplicer& Splicer) { return Splicer.AppendAttribute(*Declared, TEXTVIEW("@attr")); }, Result);
				const int32 Index = Result.Find(TEXT("@attr"), ESearchCase::CaseSensitive);

				// Beside the declaration on its line, or on a line of its own above it and indented like it.
				bool bIsRight = false;
				if (bSpliced && Index != INDEX_NONE && Result.Left(Index) + Result.RightChop(Index + 6) == Text && Result[Index + 5] == TEXT(' '))
				{
					bIsRight = StartsDeclaration(Text, Index);
				}
				else if (bSpliced && Index != INDEX_NONE)
				{
					int32 LineStart = Index;
					while (LineStart > 0 && Result[LineStart - 1] != TEXT('\n') && Result[LineStart - 1] != TEXT('\r'))
					{
						--LineStart;
					}

					int32 NextLine = Index + 5;
					while (NextLine < Result.Len() && (Result[NextLine] == TEXT('\n') || Result[NextLine] == TEXT('\r')))
					{
						++NextLine;
					}

					const FString Indent = Result.Mid(LineStart, Index - LineStart);
					bIsRight = Indent.TrimStartAndEnd().IsEmpty()
						&& Result.Left(LineStart) + Result.RightChop(NextLine) == Text
						&& Result.Mid(NextLine, Indent.Len()) == Indent
						&& StartsDeclaration(Text, LineStart + Indent.Len())
						&& Result.Mid(Index + 5, NextLine - Index - 5) == (Layout.bUsesTabsAndCrLf ? TEXT("\r\n") : TEXT("\n"));
				}

				if (!bIsRight)
				{
					Report(TEXT("An attribute written"), Result);
				}
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d edits written."), EditNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial3ExtentsTest, "EveryNodeReplacedByAName")
bool FVerseCodeModelRegenerateAdversarial3ExtentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Texts = {
		TEXT("c := class:\n    A:t(int) = t(int){}\n    B:[]int = array{1, 2}\n    C:?int = false\n    D:type{_(:int):int} = G\n    E:tuple(int, float) = (1, 2.0)\n    F:[string]int = map{\"a\" => 1}\n"),
		TEXT("c := class<final>(b, i):\n    var<private> A<public>:int = -1\n    @editable B<public>:string = \"x{A}y\"\n    C:char = 'c'\n    D:float = 1.0 * -2.0\n"),
		TEXT("F(X:int, ?Y:int = 1)<transacts><decides>:int =\n    A := G[X, ?N := Y]\n    B := A.M(X)?.N^\n    if (X > 0 and not Y = 2):\n        return (X)\n    set A.Z[0] += B\n    for (I := 0..X, J := Arr[I]):\n        H(I, J)\n    X\n"),
		TEXT("F(X:int):string =\n    S := \"a{X}b{G(\"c\")}d\"\n    T := if (X > 0) then \"p\" else \"q\"\n    U := c{P := X, Q := array{X, X}}\n    V := option{X}\n    case (X):\n        1 => S\n        _ => T\n"),
		TEXT("e := enum{A, B}\nm := module:\n    using { /Verse.org/Verse }\n    c<public> := class<internal>{ X:int = 1; Y:int = 2 }\n    (Z:int).Ext():int = Z * (Z + 1) / 2\n"),
		TEXT("F(X:int):int =\r\n\tA := X +\r\n\t\t1\r\n\tB := G(\r\n\t\tA,\r\n\t\t2)\r\n\tB\r\n"),
		TEXT("F(X:int):int = { A := X + 1; B := (A, X)(0); B }\nG<public>(X:t where t:type):t = X\n"),
	};

	TSet<FString> Reported;
	int32 ReplacedNum = 0;
	int32 WrongNum = 0;
	for (const FString& Text : Texts)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> NameRoot = Private::ParseVerseText(TEXT("Zz"));
		if (!TestTrue(*FString::Printf(TEXT("The text parses:\n%s"), *Visible(Text)), Root.IsSet() && NameRoot.IsSet() && (*NameRoot)->GetChildCount() == 1))
		{
			continue;
		}

		const Verse::Vst::Node& Name = *(*NameRoot)->GetChildren()[0];
		const FSourceText Source{ FString(Text) };

		TArray<const Verse::Vst::Node*> Nodes;
		const TFunction<void(const Verse::Vst::Node&)> Collect = [&Nodes, &Collect](const Verse::Vst::Node& Node)
		{
			const Verse::Vst::NodeType Type = Node.GetElementType();
			const Verse::Vst::Node* Parent = Node.GetParent();
			const Verse::Vst::NodeType ParentType = Parent != nullptr ? Parent->GetElementType() : Verse::Vst::NodeType::Snippet;

			// What a name can stand for: an expression that is the operand of another, the item of a list, a value, a type.
			const bool bIsExpression = Type != Verse::Vst::NodeType::Clause && Type != Verse::Vst::NodeType::Comment && Type != Verse::Vst::NodeType::Operator
				&& Type != Verse::Vst::NodeType::Snippet && Type != Verse::Vst::NodeType::Interpolant && Type != Verse::Vst::NodeType::Mutation;
			const bool bIsInString = ParentType == Verse::Vst::NodeType::InterpolatedString || ParentType == Verse::Vst::NodeType::Interpolant;
			const bool bIsFirstChild = Parent != nullptr && Parent->GetChildCount() > 0 && &*Parent->GetChildren()[0] == &Node;
			const bool bIsKeywordOrDeclared = bIsFirstChild
				&& (ParentType == Verse::Vst::NodeType::Macro || ParentType == Verse::Vst::NodeType::Definition || ParentType == Verse::Vst::NodeType::TypeSpec
					|| ParentType == Verse::Vst::NodeType::Mutation || ParentType == Verse::Vst::NodeType::PrePostCall);
			if (bIsExpression && !bIsInString && !bIsKeywordOrDeclared && Parent != nullptr)
			{
				Nodes.Add(&Node);
			}

			for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
			{
				Collect(*Child);
			}
		};
		Collect(**Root);

		for (const Verse::Vst::Node* Node : Nodes)
		{
			FSnippetSplicer Splicer(Source);
			FString Result;
			if (!Splicer.ReplaceNode(*Node, TEXTVIEW("Zz")) || !Splicer.Apply(Result))
			{
				continue;
			}

			++ReplacedNum;

			// The tag a node has tells how it is written beside its siblings, a name after a dot say, and a name written
			// in its place is written the same way.
			const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
			const Verse::Vst::TNodeRef<Verse::Vst::Node> Replacement = Name.CloneNode();
			Replacement->SetTag(Node->GetTag<uint8>());
			if (Reparsed.IsSet() && GetShape(**Reparsed) == GetShape(**Root, Node, &*Replacement))
			{
				continue;
			}

			++WrongNum;
			bool bAlreadyReported = false;
			Reported.Add(Result, &bAlreadyReported);
			if (!bAlreadyReported && Reported.Num() <= 40)
			{
				AddError(FString::Printf(TEXT("A node of kind %d replaced by a name: what is written %s.\nThe text:\n%s\nWritten:\n%s"),
					static_cast<int32>(Node->GetElementType()), Reparsed.IsSet() ? TEXT("does not spell the tree with the name in the node's place") : TEXT("does not parse"), *Visible(Text), *Visible(Result)));
			}
		}
	}

	AddInfo(FString::Printf(TEXT("%d nodes replaced, %d wrong."), ReplacedNum, WrongNum));
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4EveryBodyTest, "EveryBodyAsEveryOtherWithItsSeparators")
bool FVerseCodeModelRegenerateAdversarial4EveryBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<TArray<FString>> Bodies = {
		{ TEXT("G(X)"), TEXT("B") },
		{ TEXT("G(X, Y)"), TEXT("B") },
		{ TEXT("G(\n    X\n)"), TEXT("B") },
		{ TEXT("G(\n    X,\n    Y\n)"), TEXT("B") },
		{ TEXT("A := (X, Y)"), TEXT("B") },
		{ TEXT("A := (X)"), TEXT("B") },
		{ TEXT("A := X"), TEXT("B") },
		{ TEXT("A := (X, Y, 1)"), TEXT("B") },
		{ TEXT("A := array{X}"), TEXT("B") },
		{ TEXT("A := array{X, Y}"), TEXT("B") },
		{ TEXT("A := array:\n    X"), TEXT("B") },
		{ TEXT("A := array:\n    X\n    Y"), TEXT("B") },
		{ TEXT("if (X > 0, Y > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X) }"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X), G(Y) }"), TEXT("B") },
		{ TEXT("if (X > 0) { G(X); G(Y) }"), TEXT("B") },
		{ TEXT("G(X)"), TEXT("G(Y)"), TEXT("B") },
		{ TEXT("G(X)"), TEXT("G(Y)"), TEXT("G(1)"), TEXT("B") },
		{ TEXT("G(Y)"), TEXT("G(X)"), TEXT("B") },
		{ TEXT("G(1)"), TEXT("G(X)"), TEXT("G(Y)"), TEXT("B") },
		{ TEXT("G(X)"), TEXT("H(1)"), TEXT("G(Y)"), TEXT("B") },
		{ TEXT("B") },
		{ TEXT("G(X)"), TEXT("G(Y)"), TEXT("G(1)"), TEXT("G(2)"), TEXT("B") },
		{ TEXT("G(X)"), TEXT("G(2)"), TEXT("B") },
		{ TEXT("A := c{P := X}"), TEXT("B") },
		{ TEXT("A := c{P := X, Q := Y}"), TEXT("B") },
		{ TEXT("for (I := 0..X, J := 0..Y):\n    G(I)"), TEXT("B") },
		{ TEXT("for (I := 0..X):\n    G(I)"), TEXT("B") },
		{ TEXT("G(X, (Y, 1))"), TEXT("B") },
		{ TEXT("G((X, Y), 1)"), TEXT("B") },
		{ TEXT("G((X, Y))"), TEXT("B") },
		{ TEXT("A := map{X => Y}"), TEXT("B") },
		{ TEXT("A := map{X => Y, Y => X}"), TEXT("B") },
		{ TEXT("block:\n    G(X)"), TEXT("B") },
		{ TEXT("block:\n    G(X)\n    G(Y)"), TEXT("B") },
		{ TEXT("A := X.F(Y)"), TEXT("B") },
		{ TEXT("A := X.F(Y, 1)"), TEXT("B") },
		{ TEXT("A := X.F()"), TEXT("B") },
		{ TEXT("G(X,\n    Y)"), TEXT("B") },
		{ TEXT("G(?N := X)"), TEXT("B") },
		{ TEXT("G(X, ?N := Y)"), TEXT("B") },
		{ TEXT("var A:int = 0"), TEXT("set A = X"), TEXT("B") },
		{ TEXT("var A:int = 0"), TEXT("set A = X"), TEXT("set A = Y"), TEXT("B") },
		{ TEXT("A := X[Y][1]"), TEXT("B") },
		{ TEXT("A := X[Y]"), TEXT("B") },
		{ TEXT("A := option{X}"), TEXT("B") },
		{ TEXT("A := logic{X > 0}"), TEXT("B") },
		{ TEXT("A := logic{X > 0, Y > 0}"), TEXT("B") },
		{ TEXT("return (X, Y)") },
		{ TEXT("return X") },
		{ TEXT("G(X)"), TEXT("return X") },
		{ TEXT("A := X?"), TEXT("B") },
		{ TEXT("A := X^"), TEXT("B") },
		{ TEXT("A := X = Y"), TEXT("B") },
		{ TEXT("A := (X = Y)"), TEXT("B") },
		{ TEXT("A := (X + 1) * (Y - 1)"), TEXT("B") },
		{ TEXT("A := X + 1 * Y - 1"), TEXT("B") },
		{ TEXT("A := (X + 1 * Y) - 1"), TEXT("B") },
		{ TEXT("A := -(X + 1)"), TEXT("B") },
		{ TEXT("A := not (X > 0)"), TEXT("B") },
		{ TEXT("A := (X..Y)"), TEXT("B") },
	};

	CheckEveryBodyAsEveryOther(*this, Bodies);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4SeparatorsTest, "SeparatorsBetweenParentheses")
bool FVerseCodeModelRegenerateAdversarial4SeparatorsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<TArray<FString>> Bodies = {
		{ TEXT("G(X)"), TEXT("B") },
		{ TEXT("G(X, Y)"), TEXT("B") },
	// Not here: a call given a block, `G(X; Y)`. The printer writes its semicolon as a comma, so a statement that has to
	// be printed is wrong in either writer.
		{ TEXT("A := (X, Y)"), TEXT("B") },
		{ TEXT("A := (X; Y)"), TEXT("B") },
		{ TEXT("if (X > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0, Y > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("if (X > 0; Y > 0):\n    G(X)"), TEXT("B") },
		{ TEXT("G((X, Y))"), TEXT("B") },
		{ TEXT("G((X; Y))"), TEXT("B") },
	};

	CheckEveryBodyAsEveryOther(*this, Bodies);

	// Through the model, where what is written is compiled: a tuple made a block.
	TArray<FCase> Cases;
	Cases.Add({ TEXT("a tuple is made a block of two expressions"),
		TEXT("av_subject<public> := class:\n    Pick<public>(X:int, Y:int):int =\n        T := (X, Y)\n        T(0)\n"),
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Pick"), TEXT("T := (X; Y)\nT")); },
		{ { TEXT("(X, Y)"), TEXT("(X; Y)") }, { TEXT("T(0)"), TEXT("T") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4MemberListsTest, "EveryMemberListEdit")
bool FVerseCodeModelRegenerateAdversarial4MemberListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	// `K` is the number of the gap the separator is written in.
	const TArray<FString> Separators = {
		TEXT("\n    "),
		TEXT("; "),
		TEXT(";\n    "),
		TEXT("\n\n    "),
		TEXT("\n    # cK\n    "),
		TEXT(" <# cK #>\n    "),
		TEXT("\n    <# cK #> "),
		TEXT(" # cK\n    "),
		TEXT("; <# cK #> "),
		TEXT("\n    <#> cK\n        more\n    "),
		TEXT(" <# cK\n    more #>\n    "),
	};

	struct FClassLayout
	{
		const TCHAR* Open;

		const TCHAR* Close;

		const TCHAR* Indent;
	};

	const TArray<FClassLayout> Layouts = {
		{ TEXT("c := class:\n    "), TEXT("\n"), TEXT("    ") },
		{ TEXT("c := class {\n    "), TEXT("\n}\n"), TEXT("    ") },
		{ TEXT("c := class { "), TEXT(" }\n"), TEXT("    ") },
		{ TEXT("c := class:\n    "), TEXT(""), TEXT("    ") },
		{ TEXT("m := module:\n\tc := class:\n\t\t"), TEXT("\n\tD:int = 0\n"), TEXT("\t\t") },
	};

	const TArray<FString> MemberNames = { TEXT("P0"), TEXT("P1"), TEXT("P2"), TEXT("P3") };

	FMemberListStats Stats;
	for (const FClassLayout& Layout : Layouts)
	{
		for (int32 First = 0; First < Separators.Num(); ++First)
		{
			for (int32 Second = 0; Second < Separators.Num(); ++Second)
			{
				for (int32 Third = 0; Third < Separators.Num(); ++Third)
				{
					const int32 SeparatorIndices[] = { First, Second, Third };

					FString Text = Layout.Open;
					TArray<FString> Comments;
					TArray<TArray<int32>> CommentNeighbours;
					for (int32 Index = 0; Index < MemberNames.Num(); ++Index)
					{
						Text += FString::Printf(TEXT("%s:int = %d"), *MemberNames[Index], Index);
						if (Index < 3)
						{
							const FString Separator = Separators[SeparatorIndices[Index]].Replace(TEXT("K"), *FString::FromInt(Index)).Replace(TEXT("    "), Layout.Indent);
							Text += Separator;
							if (Separator.Contains(TEXT("#")))
							{
								Comments.Add(FString::Printf(TEXT("c%d"), Index));
								CommentNeighbours.Add({ Index, Index + 1 });
							}
						}
					}

					Text += Layout.Close;
					CheckEveryMemberListEdit(*this, Text, MemberNames, Comments, CommentNeighbours, Stats);
				}
			}
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4LongMembersTest, "MembersOfSeveralLines")
bool FVerseCodeModelRegenerateAdversarial4LongMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	// `N` is the member's name. The comment `inN`, where there is one, is inside the member.
	const TArray<FString> Members = {
		TEXT("N:t = Make(\n        1\n    )"),
		TEXT("N:t = Make(\n        1)"),
		TEXT("N:tuple(int, int) = (1,\n        2\n    )"),
		TEXT("N:t = t{\n        A := 1\n    }"),
		TEXT("N:[]int = array{\n        1\n    }"),
		TEXT("N:[]int = array:\n        1"),
		TEXT("N:t = t:\n        A := 1"),
		TEXT("N():int =\n        G()\n        # inN"),
		TEXT("N():int =\n        G()\n\n        <# inN #>"),
		TEXT("N():int =\n        G()\n        <#> inN\n            more"),
		TEXT("N():int =\n        # inN\n        G()"),
		TEXT("N():int = # inN\n        G()"),
		TEXT("N():int = {\n        G()\n    }"),
		TEXT("N():int = {\n        G()\n        # inN\n    }"),
		TEXT("N():int =\n        if (G()):\n            1\n        else:\n            2"),
		TEXT("N:int = 1 +\n        2"),
		TEXT("N:string = \"a{\n    }b\""),
		TEXT("N(\n        X:int\n    ):int = X"),
		TEXT("N(X:int,\n        Y:int):int = X"),
		TEXT("@attr\n    N:int = 1"),
		TEXT("@attr{A := 1}\n    @other\n    N<public>:int = 1"),
		TEXT("var N<public>:int = 1"),
		TEXT("N<public>(X:int)<transacts><decides>:int = X"),
		TEXT("N := class:\n        Q:int = 1"),
		TEXT("N := class {\n    }"),
		TEXT("N := class<final>(base) {\n        Q:int = 1\n    }"),
		TEXT("N := enum{A, B}"),
		TEXT("N := enum:\n        A\n        B"),
		TEXT("N:type{_():int} = F"),
		TEXT("N:int = external{}"),
		TEXT("N:[]int = array{1,\n        2}"),
		TEXT("N:int = if (G()) then 1 else\n        2"),
		TEXT("N:int = block:\n        1"),
		TEXT("N:int = G(1)(\n        2)"),
		TEXT("N:int = G[\n        2\n    ]"),
		TEXT("N:int = Q.G(\n        2\n    ).R"),
		TEXT("N:?int = option{\n        2\n    }"),
		TEXT("N:[int]int = map{\n        1 => 2\n    }"),
		TEXT("N:int = (\n        2\n    )"),
		TEXT("N:int = -(\n        2\n    )"),
		TEXT("N:logic = not (\n        G()\n    )"),
		TEXT("N:string = \"{\n        G()\n    }\""),
		TEXT("N:int = G(\n        2\n    )?"),
		TEXT("N:int = G(\n        2\n    )^"),
		TEXT("N:[]int = G(\n        2\n    )[0]"),
	};

	FMemberListStats Stats;
	for (const FString& Member : Members)
	{
		for (int32 Position = 0; Position < 3; ++Position)
		{
			for (const bool bBraces : { false, true })
			{
				FString Text = bBraces ? TEXT("c := class {\n") : TEXT("c := class:\n");
				TArray<FString> MemberNames;
				TArray<FString> Comments;
				TArray<TArray<int32>> CommentNeighbours;
				for (int32 Index = 0; Index < 3; ++Index)
				{
					const FString Name = FString::Printf(TEXT("P%d"), Index);
					MemberNames.Add(Name);
					if (Index == Position)
					{
						Text += TEXT("    ") + Member.Replace(TEXT("N"), *Name, ESearchCase::CaseSensitive) + TEXT("\n");
						if (Member.Contains(TEXT("inN"), ESearchCase::CaseSensitive))
						{
							Comments.Add(TEXT("in") + Name);
							CommentNeighbours.Add({ Index });
						}
					}
					else
					{
						Text += FString::Printf(TEXT("    %s:int = %d\n"), *Name, Index);
					}
				}

				if (bBraces)
				{
					Text += TEXT("}\n");
				}

				const int32 FixtureNumBefore = Stats.FixtureNum;
				CheckEveryMemberListEdit(*this, Text, MemberNames, Comments, CommentNeighbours, Stats);
				if (Stats.FixtureNum == FixtureNumBefore && Position == 0 && !bBraces)
				{
					UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: skipped, does not parse as three members: %ls", *OnOneLine(Text));
				}
			}
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4BodyCommentsTest, "CommentsThatEndABody")
bool FVerseCodeModelRegenerateAdversarial4BodyCommentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const auto AddField = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindClass(Scope, TEXT("av_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is added after a function whose body ends with a comment"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    Get<public>():int =\n        First\n        # The end of Get.\n"),
		AddField,
		{ { TEXT("        # The end of Get.\n"), TEXT("        # The end of Get.\n    Added<public>:int = 5\n") } } });

	Cases.Add({ TEXT("a function whose body ends with a comment is removed"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1\n    Get<public>():int =\n        First\n        # The end of Get.\n    Last<public>:int = 2\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveFunction(TEXT("Get")).bOk; },
		{ { TEXT("    Get<public>():int =\n        First\n        # The end of Get.\n"), TEXT("") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4SharedLineTest, "FunctionsFollowedOnTheirLine")
bool FVerseCodeModelRegenerateAdversarial4SharedLineTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FScopedRegenerateBySplicing Splicing(true);

	// What is written is the writer's to lay out: it is to compile and to declare what the model holds.
	struct FSharedLineCase
	{
		const TCHAR* Name;

		FString Fixture;

		TFunction<bool(const FVerseCodeModelTestScope& Scope)> Edit;

		TArray<FString> ExpectedMembers;
	};

	const TArray<FSharedLineCase> Cases = {
		{ TEXT("a function followed by a field on its line, in a class written on one line, is given two statements"),
			TEXT("av_subject<public> := class { Get<public>():int = 1; Last<public>:int = 2 }\n"),
			[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Get"), TEXT("A := 1\nA")); },
			{ TEXT("Get"), TEXT("Last") } },
		{ TEXT("a function followed by a field on its line, in a class written on lines, is given two statements"),
			TEXT("av_subject<public> := class:\n    Get<public>():int = 1; Last<public>:int = 2\n    Other<public>:int = 3\n"),
			[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Get"), TEXT("A := 1\nA")); },
			{ TEXT("Get"), TEXT("Last"), TEXT("Other") } },
		{ TEXT("a function followed by the closing brace of its class is given two statements"),
			TEXT("av_subject<public> := class { Get<public>():int = 1 }\n"),
			[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Get"), TEXT("A := 1\nA")); },
			{ TEXT("Get") } },
		{ TEXT("a function followed by a field on its line is given an if with a block"),
			TEXT("av_subject<public> := class:\n    Get<public>(X:int):int = X; Last<public>:int = 2\n"),
			[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Get"), TEXT("if (X > 0):\n    return 1\n0")); },
			{ TEXT("Get"), TEXT("Last") } },
		{ TEXT("a function followed by a field on its line is given a parameter"),
			TEXT("av_subject<public> := class:\n    Get<public>(X:int):int = X; Last<public>:int = 2\n"),
			[](const FVerseCodeModelTestScope& Scope)
			{
				const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Get"));
				return Function.IsValid() && Function->AddParameter(TEXT("Y:int"));
			},
			{ TEXT("Get"), TEXT("Last") } },
		{ TEXT("a function preceded by a field on its line is given two statements"),
			TEXT("av_subject<public> := class:\n    First<public>:int = 1; Get<public>():int = 1\n    Other<public>:int = 3\n"),
			[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Get"), TEXT("A := 1\nA")); },
			{ TEXT("First"), TEXT("Get"), TEXT("Other") } },
	};

	for (const FSharedLineCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope(Case.Fixture, EVerseCodeModelTestRoot::User);
		const UE::Core::FVersePath SubjectPath = PathOf(TEXT("av_subject"));
		if (!TestTrue(*FString::Printf(TEXT("'%s': the fixture compiles:\n%s"), Case.Name, *Visible(Case.Fixture)), Scope.IsValid())
			|| !TestTrue(*FString::Printf(TEXT("'%s': the edit is made"), Case.Name), Case.Edit(Scope)))
		{
			continue;
		}

		Scope.GetCodeModel().FindClass(SubjectPath);

		FString Regenerated;
		if (!TestTrue(*FString::Printf(TEXT("'%s': regenerated"), Case.Name), Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, Regenerated)))
		{
			continue;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Regenerated);
		const Verse::Vst::Node* Body = Reparsed.IsSet() ? FindClassBody(**Reparsed) : nullptr;
		const TArray<FString> Members = Body != nullptr ? GetDeclaredNames(*Body) : TArray<FString>();
		if (Members != Case.ExpectedMembers)
		{
			AddError(FString::Printf(TEXT("'%s': what is written %s.\nThe text:\n%s\nWritten:\n%s"), Case.Name,
				Reparsed.IsSet() ? *FString::Printf(TEXT("declares %s in the class"), *FString::Join(Members, TEXT(" "))) : TEXT("does not parse"),
				*Visible(Case.Fixture), *Visible(Regenerated)));

			const FScopedRegenerateBySplicing WholeFile(false);
			FString Printed;
			if (Scope.GetCodeModel().Source().RegenerateClassSourceText(SubjectPath, Printed))
			{
				UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: '%ls': the whole-file writer writes: %ls", Case.Name, *Printed.Replace(TEXT("\n"), TEXT("\\n")));
			}
			continue;
		}

		TestTrue(*FString::Printf(TEXT("'%s': what was written compiles:\n%s"), Case.Name, *Visible(Regenerated)), Scope.RecompileWithTexts(Regenerated));
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4UsingsTest, "UsingsBesideComments")
bool FVerseCodeModelRegenerateAdversarial4UsingsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	struct FUsingCase
	{
		const TCHAR* Name;

		FString Text;

		FTextChange Change;
	};

	const FString Added = TEXT("using { /Verse.org/Random }\n");
	const TArray<FUsingCase> Cases = {
		{ TEXT("under a using followed by an indented comment"),
			TEXT("using { /Verse.org/Simulation } <#> why\n    it is used\nc := class {}\n"),
			{ TEXT("    it is used\n"), TEXT("    it is used\n") + Added } },
		{ TEXT("under a using followed by a block comment on two lines"),
			TEXT("using { /Verse.org/Simulation } <# why\n    it is used #>\nc := class {}\n"),
			{ TEXT("    it is used #>\n"), TEXT("    it is used #>\n") + Added } },
		{ TEXT("under a using written with a colon"),
			TEXT("using:\n    /Verse.org/Simulation\nc := class {}\n"),
			{ TEXT("    /Verse.org/Simulation\n"), TEXT("    /Verse.org/Simulation\n") + Added } },
		{ TEXT("under a using written with a colon and followed by a comment line of its block"),
			TEXT("using:\n    /Verse.org/Simulation\n    # and no other\nc := class {}\n"),
			{ TEXT("    # and no other\n"), TEXT("    # and no other\n") + Added } },
		{ TEXT("under a using written on three lines"),
			TEXT("using {\n    /Verse.org/Simulation\n}\nc := class {}\n"),
			{ TEXT("}\nc := class"), TEXT("}\n") + Added + TEXT("c := class") } },
	};

	for (const FUsingCase& Case : Cases)
	{
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Case.Text);
		if (!Root.IsSet())
		{
			UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: skipped, does not parse: %ls", Case.Name);
			continue;
		}

		FString Expected;
		if (!ApplyChanges(*this, Case.Text, { Case.Change }, Expected))
		{
			continue;
		}

		const FSourceText Source{ FString(Case.Text) };
		FSnippetSplicer Splicer(Source);
		const FString ModulePath = TEXT("/Verse.org/Random");
		TSet<const Verse::Vst::Node*> Reparsed;
		FString Result;
		if (!Splicer.AppendUsings(**Root, MakeArrayView(&ModulePath, 1)) || !Splicer.VerifyEditedText(**Root, Reparsed) || !Splicer.Apply(Result))
		{
			AddError(FString::Printf(TEXT("'%s': refused, the file would be printed whole (%s).\n%s"), Case.Name, *Splicer.GetFailureReason(), *Visible(Case.Text)));
			continue;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> ResultRoot = Private::ParseVerseText(Result);
		if (!ResultRoot.IsSet() || (*ResultRoot)->GetChildCount() != (*Root)->GetChildCount() + 1)
		{
			AddError(FString::Printf(TEXT("'%s': what is written %s.\nThe text:\n%s\nWritten:\n%s"), Case.Name,
				ResultRoot.IsSet() ? TEXT("does not declare what the text declared and one using more") : TEXT("does not parse"), *Visible(Case.Text), *Visible(Result)));
			continue;
		}

		TestSameText(*this, FString::Printf(TEXT("'%s'"), Case.Name), Expected, Result);
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4BracketsTest, "EveryMemberListEditBesideItsBrackets")
bool FVerseCodeModelRegenerateAdversarial4BracketsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Separators = {
		TEXT("\n    "),
		TEXT("; "),
		TEXT(";\n    "),
		TEXT("\n\n    "),
		TEXT("\n    # cK\n    "),
		TEXT(" <# cK #>\n    "),
		TEXT(" # cK\n    "),
		TEXT("\n    <#> cK\n        more\n    "),
	};

	const TArray<FString> Opens = {
		TEXT("c := class:\n    "),
		TEXT("c := class {\n    "),
		TEXT("c := class { <# co #> "),
		TEXT("c := class: # co\n    "),
		TEXT("c := class { # co\n    "),
		TEXT("c := class:\n    # co\n    "),
		TEXT("c := class {\n    <# co #>\n    "),
		TEXT("c := class<# co #>:\n    "),
		TEXT("c := class:\n\n    "),
	};

	const TArray<FString> Closes = {
		TEXT("\n"),
		TEXT("\n}\n"),
		TEXT(" }\n"),
		TEXT(" <# cz #> }\n"),
		TEXT("\n    # cz\n}\n"),
		TEXT(" # cz\n}\n"),
		TEXT("; }\n"),
		TEXT(";\n}\n"),
		TEXT("\n    <#> cz\n        more\n}\n"),
		TEXT("\n    # cz\n"),
		TEXT(" # cz\n"),
		TEXT(";\n"),
		TEXT(" <# cz\n    more #>\n"),
		TEXT("\n    <#> cz\n        more\n"),
		TEXT("\n\nD:int = 0\n"),
		TEXT("\n\n}\n"),
	};

	const TArray<FString> MemberNames = { TEXT("P0"), TEXT("P1"), TEXT("P2") };

	FMemberListStats Stats;
	for (const FString& Open : Opens)
	{
		for (const FString& Close : Closes)
		{
			for (int32 First = 0; First < Separators.Num(); ++First)
			{
				for (int32 Second = 0; Second < Separators.Num(); ++Second)
				{
					const int32 SeparatorIndices[] = { First, Second };

					FString Text = Open;
					TArray<FString> Comments;
					TArray<TArray<int32>> CommentNeighbours;
					if (Open.Contains(TEXT("co")))
					{
						Comments.Add(TEXT("co"));
						CommentNeighbours.Add({ 0 });
					}

					for (int32 Index = 0; Index < MemberNames.Num(); ++Index)
					{
						Text += FString::Printf(TEXT("%s:int = %d"), *MemberNames[Index], Index);
						if (Index < 2)
						{
							const FString Separator = Separators[SeparatorIndices[Index]].Replace(TEXT("K"), *FString::FromInt(Index), ESearchCase::CaseSensitive);
							Text += Separator;
							if (Separator.Contains(TEXT("#")))
							{
								Comments.Add(FString::Printf(TEXT("c%d"), Index));
								CommentNeighbours.Add({ Index, Index + 1 });
							}
						}
					}

					Text += Close;
					if (Close.Contains(TEXT("cz")))
					{
						Comments.Add(TEXT("cz"));
						CommentNeighbours.Add({ 2 });
					}

					CheckEveryMemberListEdit(*this, Text, MemberNames, Comments, CommentNeighbours, Stats);
				}
			}
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4ArraysTest, "EveryArrayEdit")
bool FVerseCodeModelRegenerateAdversarial4ArraysTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Separators = {
		TEXT(", "),
		TEXT(","),
		TEXT(",\n        "),
		TEXT("\n        "),
		TEXT(" <# cK #>, "),
		TEXT(", <# cK #> "),
		TEXT(", # cK\n        "),
		TEXT(" # cK\n        "),
		TEXT(",\n        # cK\n        "),
		TEXT("\n        # cK\n        "),
		TEXT(" <# cK #>,\n        "),
		TEXT(",\n\n        "),
		TEXT("; "),
		TEXT(";\n        "),
	};

	struct FArrayLayout
	{
		const TCHAR* Open;

		const TCHAR* Close;
	};

	const TArray<FArrayLayout> Layouts = {
		{ TEXT("array{"), TEXT("}") },
		{ TEXT("array{ "), TEXT(" }") },
		{ TEXT("array{\n        "), TEXT("\n    }") },
		{ TEXT("array{\n        "), TEXT("}") },
		{ TEXT("array:\n        "), TEXT("") },
		{ TEXT("array{ <# co #> "), TEXT(" <# cz #> }") },
		{ TEXT("array{ # co\n        "), TEXT(" # cz\n    }") },
		{ TEXT("array{\n        "), TEXT(",\n    }") },
	};

	const TArray<FString> ElementNames = { TEXT("10"), TEXT("11"), TEXT("12") };

	FMemberListStats Stats;
	for (const FArrayLayout& Layout : Layouts)
	{
		for (int32 First = 0; First < Separators.Num(); ++First)
		{
			for (int32 Second = 0; Second < Separators.Num(); ++Second)
			{
				const int32 SeparatorIndices[] = { First, Second };

				FString Text = FString(TEXT("c := class:\n    A:[]int = ")) + Layout.Open;
				TArray<FString> Comments;
				TArray<TArray<int32>> CommentNeighbours;
				if (FString(Layout.Open).Contains(TEXT("co")))
				{
					Comments.Add(TEXT("co"));
					CommentNeighbours.Add({ 0 });
				}

				for (int32 Index = 0; Index < ElementNames.Num(); ++Index)
				{
					Text += ElementNames[Index];
					if (Index < 2)
					{
						const FString Separator = Separators[SeparatorIndices[Index]].Replace(TEXT("K"), *FString::FromInt(Index), ESearchCase::CaseSensitive);
						Text += Separator;
						if (Separator.Contains(TEXT("#")))
						{
							Comments.Add(FString::Printf(TEXT("c%d"), Index));
							CommentNeighbours.Add({ Index, Index + 1 });
						}
					}
				}

				Text += Layout.Close;
				if (FString(Layout.Close).Contains(TEXT("cz")))
				{
					Comments.Add(TEXT("cz"));
					CommentNeighbours.Add({ 2 });
				}

				Text += TEXT("\n    B:int = 0\n");
				CheckEveryMemberListEdit(*this, Text, ElementNames, Comments, CommentNeighbours, Stats, TEXT("array"));
			}
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4ClosersTest, "LastItemsBesideWhatClosesTheirList")
bool FVerseCodeModelRegenerateAdversarial4ClosersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const auto AddField = [](const FVerseCodeModelTestScope& Scope)
	{
		return FindClass(Scope, TEXT("av_subject"))->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid();
	};

	const auto RemoveField = [](const TCHAR* FieldName)
	{
		return [FieldName](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(FieldName).bOk; };
	};

	const auto RemoveElement = [](int32 Index)
	{
		return [Index](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelArrayValue> Array = FindValue<FVerseCodeModelArrayValue>(Scope, TEXT("av_subject"), TEXT("Subject"));
			return Array.IsValid() && Array->RemoveElementAt(Index);
		};
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a field is added to a class written on one line, whose last member is followed by a semicolon"),
		TEXT("av_subject<public> := class { First<public>:int = 1; Second<public>:int = 2; }\n"),
		AddField,
		{ { TEXT("Second<public>:int = 2; }"), TEXT("Second<public>:int = 2; Added<public>:int = 5; }") } } });

	Cases.Add({ TEXT("a field is added to a class whose last member is followed by a semicolon and the closing brace"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1;\n    Second<public>:int = 2; }\n"),
		AddField,
		{ { TEXT("    Second<public>:int = 2; }"), TEXT("    Second<public>:int = 2;\n    Added<public>:int = 5; }") } } });

	Cases.Add({ TEXT("a field is added to a class whose members are on lines and whose last is followed by a semicolon and the closing brace"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1\n    Second<public>:int = 2; }\n"),
		AddField,
		{ { TEXT("    Second<public>:int = 2; }"), TEXT("    Second<public>:int = 2\n    Added<public>:int = 5; }") } } });

	Cases.Add({ TEXT("the last member of a class whose members are on lines, followed by a semicolon and the closing brace, is removed"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1\n    Second<public>:int = 2; }\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("\n    Second<public>:int = 2; }"), TEXT("; }") } } });

	Cases.Add({ TEXT("the last member, followed by a semicolon and the closing brace, is removed"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1;\n    Second<public>:int = 2; }\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT(";\n    Second<public>:int = 2; }"), TEXT("; }") } } });

	Cases.Add({ TEXT("the last member, followed by the closing brace and under a comment line, is removed"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1\n    # About the second.\n    Second<public>:int = 2 }\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("\n    # About the second.\n    Second<public>:int = 2 }"), TEXT(" }") } } });

	Cases.Add({ TEXT("the last member, followed by the closing brace and under a member with a comment after it, is removed"),
		TEXT("av_subject<public> := class {\n    First<public>:int = 1 # The first.\n    Second<public>:int = 2 }\n"),
		RemoveField(TEXT("Second")),
		{ { TEXT("    Second<public>:int = 2 }"), TEXT("}") } } });

	Cases.Add({ TEXT("every member of a class is removed, whose opening brace is followed by a comment"),
		TEXT("av_subject<public> := class { # The subject.\n    First<public>:int = 1\n    Second<public>:int = 2 }\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("First")) && FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Second")); },
		{ { TEXT("    First<public>:int = 1\n    Second<public>:int = 2 }"), TEXT("}") } } });

	Cases.Add({ TEXT("every member is removed from a class whose members share a line that ends with a semicolon"),
		TEXT("av_subject<public> := class:\n    First<public>:int = 1; Second<public>:int = 2;\n\nav_other<public> := class {}\n"),
		[](const FVerseCodeModelTestScope& Scope) { return FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("First")) && FindClass(Scope, TEXT("av_subject"))->RemoveField(TEXT("Second")); },
		{ { TEXT("class:\n    First<public>:int = 1; Second<public>:int = 2;\n"), TEXT("class {}\n") } } });

	Cases.Add({ TEXT("the last element, followed by the closing brace and under an element with a comment after it, is removed"),
		TEXT("av_subject<public> := class:\n    Subject<public>:[]int = array{\n        10 # ten\n        11 # eleven\n        12}\n"),
		RemoveElement(2),
		{ { TEXT(" # eleven\n        12}"), TEXT(" # eleven\n    }") } } });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4EmptyBodiesTest, "EmptyBodiesFilled")
bool FVerseCodeModelRegenerateAdversarial4EmptyBodiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Texts = {
		TEXT("c := class {}\n"),
		TEXT("c := class { }\n"),
		TEXT("c := class {\n}\n"),
		TEXT("c := class {\n\n}\n"),
		TEXT("c := class { # co\n}\n"),
		TEXT("c := class {\n    # co\n}\n"),
		TEXT("c := class { <# co #> }\n"),
		TEXT("c := class {} # co\n"),
		TEXT("c := class {} <# co #>\n"),
		TEXT("c := class<final>{}\n"),
		TEXT("c := class <final> {}\n"),
		TEXT("c := class(b) {}\n"),
		TEXT("c := class(b):\n    # co\n"),
		TEXT("c := class:\n    # co\n"),
		TEXT("c := class:\n    <# co #>\n"),
		TEXT("c := class {\n    <#> co\n        more\n}\n"),
		TEXT("c := class {\n    <# co\n    more #>\n}\n"),
		TEXT("c := class<# co #>{}\n"),
		TEXT("c := class{<# co #>}\n"),
		TEXT("c := class {}"),
		TEXT("c := class {\n    # co\n}"),
		TEXT("m := module:\n    c := class {}\n    D:int = 0\n"),
		TEXT("m := module:\n\tc := class {\n\t}\n\tD:int = 0\n"),
		TEXT("c := class {}; D:int = 0\n"),
		TEXT("# co\nc := class {}\r\n"),
		TEXT("c := class {\r\n}\r\n"),
	};

	FMemberListStats Stats;
	for (const FString& Text : Texts)
	{
		TArray<FString> Comments;
		TArray<TArray<int32>> CommentNeighbours;
		if (Text.Contains(TEXT("co"), ESearchCase::CaseSensitive))
		{
			Comments.Add(TEXT("co"));
			CommentNeighbours.AddDefaulted();
		}

		const int32 FixtureNumBefore = Stats.FixtureNum;
		CheckEveryMemberListEdit(*this, Text, TArray<FString>(), Comments, CommentNeighbours, Stats);
		if (Stats.FixtureNum == FixtureNumBefore)
		{
			UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: skipped, does not parse as a class that declares nothing: %ls", *OnOneLine(Text));
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4AttributesTest, "AttributesFollowedByAComment")
bool FVerseCodeModelRegenerateAdversarial4AttributesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Marker = TEXT("@attribscope_class\nav_marker<public> := class<computes>(attribute) {}\n\n");

	const auto RemoveMarker = [](const FVerseCodeModelTestScope& Scope)
	{
		const TSharedPtr<FVerseCodeModelClass> Class = Scope.GetCodeModel().FindClass(PathOf(TEXT("av_subject"), EVerseCodeModelTestRoot::Epic)).Pin();
		return Class.IsValid() && Class->RemoveAttribute(PathOf(TEXT("av_marker"), EVerseCodeModelTestRoot::Epic));
	};

	TArray<FCase> Cases;

	Cases.Add({ TEXT("an attribute followed by an indented comment is removed"),
		Marker + TEXT("@av_marker <#> why\n    it is marked\nav_subject<public> := class {}\n"),
		RemoveMarker,
		{ { TEXT("@av_marker <#> why\n    it is marked\n"), TEXT("") } },
		/*bCompiles*/ true, TEXT("av_subject"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("an attribute followed by a block comment on two lines is removed"),
		Marker + TEXT("@av_marker <# why\n    it is marked #>\nav_subject<public> := class {}\n"),
		RemoveMarker,
		{ { TEXT("@av_marker <# why\n    it is marked #>\n"), TEXT("<# why\n    it is marked #>\n") } },
		/*bCompiles*/ true, TEXT("av_subject"), EVerseCodeModelTestRoot::Epic });

	Cases.Add({ TEXT("an attribute with a block comment before it on its line is removed"),
		Marker + TEXT("<# marked #> @av_marker\nav_subject<public> := class {}\n"),
		RemoveMarker,
		{ { TEXT("<# marked #> @av_marker\n"), TEXT("<# marked #>\n") } },
		/*bCompiles*/ true, TEXT("av_subject"), EVerseCodeModelTestRoot::Epic });

	RunCases(*this, Cases);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4AttributeListsTest, "EveryAttributeEdit")
bool FVerseCodeModelRegenerateAdversarial4AttributeListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	constexpr int32 MaxReportedNum = 40;

	// `K` is the number of the attribute the separator is written after.
	const TArray<FString> Separators = {
		TEXT(" "),
		TEXT("\n    "),
		TEXT(" <# cK #> "),
		TEXT(" # cK\n    "),
		TEXT("\n    # cK\n    "),
		TEXT(" <# cK #>\n    "),
		TEXT("\n    <# cK #> "),
		TEXT(" <#> cK\n        more\n    "),
	};

	struct FContext
	{
		const TCHAR* Before;

		const TCHAR* After;
	};

	const TArray<FContext> Contexts = {
		{ TEXT("c := class:\n    W:int = 0\n    "), TEXT("X:int = 1\n    Y:int = 2\n") },
		{ TEXT("c := class:\n    W:int = 0; "), TEXT("X:int = 1\n    Y:int = 2\n") },
		{ TEXT("c := class {\n    "), TEXT("X:int = 1 }\n") },
		{ TEXT("c := class:\n    <# cb #> "), TEXT("var X<public>:int = 1 # ca\n") },
		{ TEXT("c := class:\n    # cb\n    "), TEXT("X():int =\n        1\n") },
	};

	const TArray<FString> AttributeNames = { TEXT("a0"), TEXT("a1"), TEXT("a2") };

	int32 EditNum = 0;
	int32 WrongNum = 0;
	int32 CommentLostNum = 0;
	int32 ReportedNum = 0;
	TMap<FString, int32> RefusedNumByReason;
	TMap<FString, int32> WrongNumByKind;
	TMap<FString, FString> WrongExampleByKind;
	const auto CountWrong = [&WrongNumByKind, &WrongExampleByKind](const FString& Problem, const FString& Text, const FString& Result)
	{
		const FString Kind = FString::Printf(TEXT("%s, %s an indented comment"), *Problem.Left(60), Text.Contains(TEXT("<#>")) ? TEXT("with") : TEXT("without"));
		if (++WrongNumByKind.FindOrAdd(Kind) == 1)
		{
			WrongExampleByKind.Add(Kind, Text.Replace(TEXT("\n"), TEXT("\\n")) + TEXT(" => ") + Result.Replace(TEXT("\n"), TEXT("\\n")));
		}
	};

	for (const FContext& Context : Contexts)
	{
		for (int32 First = 0; First < Separators.Num(); ++First)
		{
			for (int32 Second = 0; Second < Separators.Num(); ++Second)
			{
				for (int32 Third = 0; Third < Separators.Num(); ++Third)
				{
					const int32 SeparatorIndices[] = { First, Second, Third };

					FString Text = Context.Before;
					TArray<FString> Comments;
					for (int32 Index = 0; Index < AttributeNames.Num(); ++Index)
					{
						const FString Separator = Separators[SeparatorIndices[Index]].Replace(TEXT("K"), *FString::FromInt(Index), ESearchCase::CaseSensitive);
						Text += TEXT("@") + AttributeNames[Index] + Separator;
						Comments.Add(Separator.Contains(TEXT("#")) ? FString::Printf(TEXT("c%d"), Index) : FString());
					}

					Text += Context.After;

					const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
					const Verse::Vst::Node* Attributed = Root.IsSet() ? FindAttributed(**Root) : nullptr;
					const Verse::Vst::Node* Declaration = Root.IsSet() ? FindDefinition(**Root, TEXT("X")) : nullptr;
					if (Declaration == nullptr || GetAttributeNames(Attributed) != AttributeNames)
					{
						continue;
					}

					const FString Meaning = GetMeaning(**Root);
					const TArray<const Verse::Vst::Node*> Holders = GetAttributeHolders(*Attributed);
					const FSourceText Source{ FString(Text) };
					for (int32 RemovedSet = 0; RemovedSet < 8; ++RemovedSet)
					{
						for (const bool bAdds : { false, true })
						{
							if (RemovedSet == 0 && !bAdds)
							{
								continue;
							}

							FSnippetSplicer Splicer(Source);
							TArray<FString> ExpectedNames;
							bool bMade = true;
							for (int32 Index = 0; Index < 3; ++Index)
							{
								if ((RemovedSet & (1 << Index)) != 0)
								{
									bMade = bMade && Splicer.RemoveNode(*Holders[Index]);
								}
								else
								{
									ExpectedNames.Add(AttributeNames[Index]);
								}
							}

							if (bAdds)
							{
								bMade = bMade && Splicer.AppendAttribute(*Declaration, TEXTVIEW("@added"));
								ExpectedNames.Add(TEXT("added"));
							}

							++EditNum;

							FString Result;
							if (!bMade || !Splicer.Apply(Result))
							{
								++RefusedNumByReason.FindOrAdd(Splicer.GetFailureReason());
								continue;
							}

							// What is written is to mean the text with those attributes and nothing else changed.
							const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Reparsed = Private::ParseVerseText(Result);
							FString Problem;
							if (!Reparsed.IsSet())
							{
								Problem = TEXT("what is written does not parse");
							}
							else if (GetAttributeNames(FindAttributed(**Reparsed)) != ExpectedNames)
							{
								Problem = FString::Printf(TEXT("what is written does not give the declaration the attributes %s"), *FString::Join(ExpectedNames, TEXT(" ")));
							}
							else
							{
								FString Expected = Meaning;
								for (int32 Index = 0; Index < 3; ++Index)
								{
									if ((RemovedSet & (1 << Index)) != 0)
									{
										Expected = Expected.Replace(*FString::Printf(TEXT("(Clause:0(Identifier:0 '%s'))"), *AttributeNames[Index]), TEXT(""), ESearchCase::CaseSensitive);
									}
								}

								FString Written = GetMeaning(**Reparsed).Replace(TEXT("(Clause:0(Identifier:0 'added'))"), TEXT(""), ESearchCase::CaseSensitive);
								if (Written.Replace(TEXT(" <>"), TEXT("")) != Expected.Replace(TEXT(" <>"), TEXT("")))
								{
									Problem = TEXT("what is written does not mean the text but for its attributes");
								}
							}

							const FString EditName = FString::Printf(TEXT("Attributes removed (set %d of a0 a1 a2)%s"), RemovedSet, bAdds ? TEXT(", one added") : TEXT(""));
							if (!Problem.IsEmpty())
							{
								++WrongNum;
								CountWrong(Problem, Text, Result);
								if (ReportedNum++ < MaxReportedNum)
								{
									AddError(FString::Printf(TEXT("%s: %s.\nThe text:\n%s\nWritten:\n%s"), *EditName, *Problem, *Visible(Text), *Visible(Result)));
								}
								continue;
							}

							// The comment after an attribute stays unless that attribute is removed.
							for (int32 Index = 0; Index < 3; ++Index)
							{
								if (!Comments[Index].IsEmpty() && (RemovedSet & (1 << Index)) == 0 && !Result.Contains(Comments[Index], ESearchCase::CaseSensitive))
								{
									++CommentLostNum;
									CountWrong(FString::Printf(TEXT("a comment after attribute %d kept is lost (removed set %d)"), Index, RemovedSet), Text, Result);
									if (ReportedNum++ < MaxReportedNum)
									{
										AddError(FString::Printf(TEXT("%s: the comment '%s' is lost although the attribute it follows is not removed.\nThe text:\n%s\nWritten:\n%s"), *EditName, *Comments[Index], *Visible(Text), *Visible(Result)));
									}
									break;
								}
							}

							for (const TCHAR* Around : { TEXT("cb"), TEXT("ca") })
							{
								if (Text.Contains(Around, ESearchCase::CaseSensitive) && !Result.Contains(Around, ESearchCase::CaseSensitive))
								{
									++CommentLostNum;
									CountWrong(FString::Printf(TEXT("the comment %s around the attributes is lost"), Around), Text, Result);
									if (ReportedNum++ < MaxReportedNum)
									{
										AddError(FString::Printf(TEXT("%s: the comment '%s', which is beside no attribute removed, is lost.\nThe text:\n%s\nWritten:\n%s"), *EditName, Around, *Visible(Text), *Visible(Result)));
									}
									break;
								}
							}
						}
					}
				}
			}
		}
	}

	UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: %d attribute edits: %d wrong, %d that lost a comment.", EditNum, WrongNum, CommentLostNum);
	for (const TPair<FString, int32>& Refused : RefusedNumByReason)
	{
		UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: %d attribute edits refused, the file would be printed whole (%ls).", Refused.Value, *Refused.Key);
	}

	for (const TPair<FString, int32>& Wrong : WrongNumByKind)
	{
		UE_LOGF(LogVerseCodeModel, Display, "Adversarial4: %d attribute edits: %ls. The first: %ls", Wrong.Value, *Wrong.Key, *WrongExampleByKind[Wrong.Key]);
	}

	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarial4DeclarationListsTest, "EveryDeclarationListEdit")
bool FVerseCodeModelRegenerateAdversarial4DeclarationListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const TArray<FString> Separators = {
		TEXT("\n"),
		TEXT("\n\n"),
		TEXT("; "),
		TEXT(";\n"),
		TEXT("\n# cK\n"),
		TEXT(" # cK\n"),
		TEXT(" <# cK #>\n"),
		TEXT("\n<# cK #> "),
		TEXT("\n<#> cK\n    more\n"),
		TEXT(" <#> cK\n    more\n"),
		TEXT("\n\n# cK\n\n"),
	};

	const TArray<FString> Opens = { TEXT(""), TEXT("# co\n"), TEXT("# co\n\n"), TEXT("<# co #>\n"), TEXT("\n") };
	const TArray<FString> Closes = { TEXT("\n"), TEXT(""), TEXT("\n\n"), TEXT("\n# cz\n"), TEXT(";\n"), TEXT(" # cz"), TEXT("\n<#> cz\n    more\n") };
	const TArray<FString> Declarations = { TEXT("P0:int = 0"), TEXT("P1 := class:\n    Q:int = 1"), TEXT("P2 := class {}") };
	const TArray<FString> DeclarationNames = { TEXT("P0"), TEXT("P1"), TEXT("P2") };

	FMemberListStats Stats;
	for (const FString& Open : Opens)
	{
		for (const FString& Close : Closes)
		{
			for (int32 First = 0; First < Separators.Num(); ++First)
			{
				for (int32 Second = 0; Second < Separators.Num(); ++Second)
				{
					const int32 SeparatorIndices[] = { First, Second };

					FString Text = Open;
					TArray<FString> Comments;
					TArray<TArray<int32>> CommentNeighbours;
					if (Open.Contains(TEXT("co")))
					{
						Comments.Add(TEXT("co"));
						CommentNeighbours.Add({ 0 });
					}

					for (int32 Index = 0; Index < Declarations.Num(); ++Index)
					{
						Text += Declarations[Index];
						if (Index < 2)
						{
							const FString Separator = Separators[SeparatorIndices[Index]].Replace(TEXT("K"), *FString::FromInt(Index), ESearchCase::CaseSensitive);
							Text += Separator;
							if (Separator.Contains(TEXT("#")))
							{
								Comments.Add(FString::Printf(TEXT("c%d"), Index));
								CommentNeighbours.Add({ Index, Index + 1 });
							}
						}
					}

					Text += Close;
					if (Close.Contains(TEXT("cz")))
					{
						Comments.Add(TEXT("cz"));
						CommentNeighbours.Add({ 2 });
					}

					CheckEveryMemberListEdit(*this, Text, DeclarationNames, Comments, CommentNeighbours, Stats, nullptr);
				}
			}
		}
	}

	ReportMemberListStats(*this, Stats);
	return !HasAnyErrors();
}

VCM_ADVERSARIAL_TEST(FVerseCodeModelRegenerateAdversarialBodySpellingTest, "BodiesKeepTheirSpelling")
bool FVerseCodeModelRegenerateAdversarialBodySpellingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;
	using namespace UE::VerseCodeModel::Tests::RegenerateAdversarial;

	const FString Fixture =
		TEXT("av_subject<public> := class:\n")
		TEXT("    # Above Mix.\n")
		TEXT("    Mix<public>(X:int)  :  int =\n")
		TEXT("        # First.\n")
		TEXT("        A := X   +   1   # after A\n")
		TEXT("\n")
		TEXT("        B  :=  A * 2\n")
		TEXT("        <# block #> C := B - 3 # after C\n")
		TEXT("        C\n")
		TEXT("    One<public>(X:int)  :  int  =  X  *  2\n")
		TEXT("    Braces<public>(X:int):int = {\n")
		TEXT("        D := X+1;   # separated\n")
		TEXT("        D   *   3\n")
		TEXT("    }\n")
		TEXT("    Order<public>(X:int)<decides><transacts>:int =\n")
		TEXT("        X  >  1\n")
		TEXT("        X\n")
		TEXT("    Pick<public>(X:int):int =\n")
		TEXT("        if  (X  >  0) :   # positive\n")
		TEXT("            return   1\n")
		TEXT("        X + 2\n")
		TEXT("    Count<public>:int = 1\n");

	TArray<FCase> Cases;

	Cases.Add({ TEXT("a statement is replaced in a body with comments, a blank line and spaces of its own"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return ReplaceBodyStatement(Scope, TEXT("Mix"), 1, TEXT("B := A * 5")); },
		{ { TEXT("B  :=  A * 2"), TEXT("B  :=  A * 5") } } });

	Cases.Add({ TEXT("the value of a definition is replaced: the definition keeps its own spelling"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Mix"));
			const TSharedPtr<FVerseCodeModelDefinitionExpr> Definition = FindBodyStatement<FVerseCodeModelDefinitionExpr>(Scope, TEXT("Mix"), 1);
			return Definition.IsValid() && Definition->SetValue(Function->ParseExpr(TEXT("A - 9")));
		},
		{ { TEXT("B  :=  A * 2"), TEXT("B  :=  A - 9") } } });

	Cases.Add({ TEXT("the statement of a body of one line is replaced"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return ReplaceBodyStatement(Scope, TEXT("One"), 0, TEXT("X + 7")); },
		{ { TEXT("X  *  2"), TEXT("X + 7") } } });

	Cases.Add({ TEXT("a statement is replaced in a body in braces"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return ReplaceBodyStatement(Scope, TEXT("Braces"), 1, TEXT("D * 4")); },
		{ { TEXT("D   *   3"), TEXT("D   *   4") } } });

	Cases.Add({ TEXT("a statement is replaced under specifiers in an order of their own"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return ReplaceBodyStatement(Scope, TEXT("Order"), 0, TEXT("X > 2")); },
		{ { TEXT("X  >  1"), TEXT("X  >  2") } } });

	Cases.Add({ TEXT("the condition of an if is replaced: the if keeps its own spelling"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Pick"));
			const TSharedPtr<FVerseCodeModelIfExpr> If = FindBodyStatement<FVerseCodeModelIfExpr>(Scope, TEXT("Pick"), 0);
			const TSharedPtr<FVerseCodeModelBlockExpr> Conditions = If.IsValid() ? If->GetMutableConditions().Pin() : nullptr;
			const TSharedPtr<FVerseCodeModelExpr> Condition = Conditions.IsValid() ? Function->ParseExpr(TEXT("X >= 5")) : nullptr;
			return Condition.IsValid() && Conditions->ReplaceStatement(0, Condition.ToSharedRef()).IsValid();
		},
		{ { TEXT("X  >  0"), TEXT("X >= 5") } } });

	Cases.Add({ TEXT("a statement is replaced inside an if: the if and what is around it keep their spelling"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Pick"));
			const TSharedPtr<FVerseCodeModelIfExpr> If = FindBodyStatement<FVerseCodeModelIfExpr>(Scope, TEXT("Pick"), 0);
			const TSharedPtr<FVerseCodeModelBlockExpr> Then = If.IsValid() ? CastNode<FVerseCodeModelBlockExpr>(If->GetMutableThen().Pin()) : nullptr;
			const TSharedPtr<FVerseCodeModelExpr> Statement = Then.IsValid() ? Function->ParseExpr(TEXT("return 3")) : nullptr;
			return Statement.IsValid() && Then->ReplaceStatement(0, Statement.ToSharedRef()).IsValid();
		},
		{ { TEXT("return   1"), TEXT("return   3") } } });

	Cases.Add({ TEXT("two statements are replaced one after the other"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return ReplaceBodyStatement(Scope, TEXT("Mix"), 1, TEXT("B := A * 5")) && ReplaceBodyStatement(Scope, TEXT("Mix"), 3, TEXT("C + B"));
		},
		{ { TEXT("B  :=  A * 2"), TEXT("B  :=  A * 5") }, { TEXT("# after C\n        C\n"), TEXT("# after C\n        C + B\n") } } });

	Cases.Add({ TEXT("a statement moves down by one: each keeps its spelling, and the separator and comment written after it"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Braces"));
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
			return Body.IsValid() && Body->ReplaceStatement(1, Function->ParseExpr(TEXT("X * 3")).ToSharedRef()).IsValid() && Body->MoveStatement(0, 1);
		},
		{ { TEXT("        D := X+1;   # separated\n        D   *   3\n"), TEXT("        X   *   3\n        D := X+1;   # separated\n") } }, /*bCompiles*/ false });

	Cases.Add({ TEXT("a statement is added: the others keep their spelling"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			const TSharedPtr<FVerseCodeModelFunction> Function = FindFunction(Scope, TEXT("Order"));
			const TSharedPtr<FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetMutableBody().Pin() : nullptr;
			return Body.IsValid() && Body->InsertStatement(1, Function->ParseExpr(TEXT("X < 9")).ToSharedRef());
		},
		{ { TEXT("        X  >  1\n        X\n"), TEXT("        X  >  1\n        X < 9\n        X\n") } } });

	Cases.Add({ TEXT("a body is given as text: the declaration keeps its own spelling, and a statement that stays the comment and the blank line after it"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return SetBody(Scope, TEXT("Mix"), TEXT("A := X\nA")); },
		{ { TEXT("        # First.\n        A := X   +   1   # after A\n\n        B  :=  A * 2\n        <# block #> C := B - 3 # after C\n        C\n"), TEXT("        A := X   # after A\n\n        A\n") } } });

	Cases.Add({ TEXT("a body given as text is then edited as a tree"), Fixture,
		[](const FVerseCodeModelTestScope& Scope)
		{
			return SetBody(Scope, TEXT("Mix"), TEXT("A := X   -   4\nA")) && ReplaceBodyStatement(Scope, TEXT("Mix"), 1, TEXT("A + 1"));
		},
		{ { TEXT("        # First.\n        A := X   +   1   # after A\n\n        B  :=  A * 2\n        <# block #> C := B - 3 # after C\n        C\n"), TEXT("        A := X   -   4   # after A\n        A + 1\n") } } });

	Cases.Add({ TEXT("a function made in memory is written as it is printed"), Fixture,
		[](const FVerseCodeModelTestScope& Scope) { return AddFunction(Scope, TEXT("av_subject")); },
		{ { TEXT("    Count<public>:int = 1\n"), TEXT("    Count<public>:int = 1\n    Thrice<public>(X:int):int =\n        Local := X + X\n        Local + X\n") } } });

	RunCases(*this, Cases);

	// Saving a class whose bodies were only read writes its text as it is, and an edited function is written by what it differs by.
	{
		const FScopedRegenerateBySplicing Splicing(true);
		const FVerseCodeModelTestScope Scope(Fixture);
		const int32 PrintedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
		const TSharedPtr<FVerseCodeModelClass> Class = Scope.IsValid() ? FindClass(Scope, TEXT("av_subject")) : nullptr;
		if (TestTrue(TEXT("The class is read"), Class.IsValid()))
		{
			for (const TCHAR* Name : { TEXT("Mix"), TEXT("One"), TEXT("Braces"), TEXT("Order"), TEXT("Pick") })
			{
				const TSharedPtr<const FVerseCodeModelFunction> Function = Class->GetMutableFunction(Name).Pin();
				const TSharedPtr<const FVerseCodeModelBlockExpr> Body = Function.IsValid() ? Function->GetBody().Pin() : nullptr;
				TestTrue(*FString::Printf(TEXT("The body of '%s' is read"), Name), Body.IsValid() && !Body->ToVerseText().IsEmpty());
			}

			FString Unchanged;
			TestTrue(TEXT("The class regenerates unchanged"), Scope.GetCodeModel().Source().RegenerateClassSourceText(PathOf(TEXT("av_subject")), Unchanged));
			TestEqual(TEXT("Reading the class and its bodies, and saving it unchanged, writes the text as it is"), Unchanged, Fixture);

			TestTrue(TEXT("A statement is replaced"), ReplaceBodyStatement(Scope, TEXT("Mix"), 1, TEXT("B := A * 5")));
			TestTrue(TEXT("and another of the same function"), ReplaceBodyStatement(Scope, TEXT("Mix"), 3, TEXT("C + B")));
			FString Edited;
			TestTrue(TEXT("The class regenerates edited"), Scope.GetCodeModel().Source().RegenerateClassSourceText(PathOf(TEXT("av_subject")), Edited));
			TestEqual(TEXT("Neither save printed a function whole"), FWriter::GetRegenerateStats().FunctionPrintedNum, PrintedNumBefore);
		}
	}

	// A node made in memory has no source to spell as.
	const TSharedPtr<FVerseCodeModelExpr> Made = FVerseCodeModelExpr::ParseExprText(TEXT("X   +   7"));
	TestTrue(TEXT("An expression made in memory is read"), Made.IsValid());
	if (Made.IsValid())
	{
		TestEqual(TEXT("An expression made in memory writes what the printer spells"), Made->ToVerseText(), FString(TEXT("X + 7")));
	}

	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
