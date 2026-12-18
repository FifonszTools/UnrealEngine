// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/Char.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Templates/Function.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "Write/VerseCodeModelSourceText.h"
#include "Write/VerseCodeModelWriteSplice.h"

#include "uLang/Syntax/VstNode.h"

// The splicing writer over the Verse sources of the workspace, which no fixture is written like: each file is read
// as its syntax tree addresses it, then edited through the splicer and parsed again.

namespace UE::VerseCodeModel::Tests::RegenerateRealSources
{

struct FCounts
{
	int32 FileNum = 0;

	int32 UnparsedNum = 0;

	int32 EditNum = 0;

	/** Class and module bodies left alone because something in them is not a declaration. */
	int32 SkippedContainerNum = 0;

	/** Edits the splicer would not place, by the reason it gave: each is a file the writer would print whole. */
	TMap<FString, int32> RefusedEdits;
};

static void VisitTree(const Verse::Vst::Node& Node, TFunctionRef<void(const Verse::Vst::Node&)> Visit)
{
	Visit(Node);

	if (Node.GetAux().IsValid())
	{
		VisitTree(*Node.GetAux(), Visit);
	}

	for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
	{
		VisitTree(*Child, Visit);
	}
}

static FString GetIdentifierText(const Verse::Vst::Node& Node)
{
	return Node.GetElementType() == Verse::Vst::NodeType::Identifier
		? Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText())
		: FString();
}

static bool IsPlainName(const FString& Spelling)
{
	if (Spelling.IsEmpty() || !(FChar::IsAlpha(Spelling[0]) || Spelling[0] == TEXT('_')))
	{
		return false;
	}

	for (const TCHAR Character : Spelling)
	{
		if (!(FChar::IsAlnum(Character) || Character == TEXT('_')))
		{
			return false;
		}
	}

	return true;
}

static void GatherSpellings(const Verse::Vst::Node& Root, TArray<FString>& OutSpellings)
{
	VisitTree(Root, [&OutSpellings](const Verse::Vst::Node& Node)
		{
			if (Node.GetElementType() == Verse::Vst::NodeType::Identifier)
			{
				OutSpellings.Add(Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText()));
			}
		});
}

/** A `class`, `struct`, `interface` or `module` macro with a body. */
static bool IsContainerMacro(const Verse::Vst::Node& Node)
{
	if (Node.GetElementType() != Verse::Vst::NodeType::Macro
		|| Node.GetChildCount() < 2
		|| Node.GetChildren()[Node.GetChildCount() - 1]->GetElementType() != Verse::Vst::NodeType::Clause)
	{
		return false;
	}

	const FString Keyword = GetIdentifierText(*Node.GetChildren()[0]);
	return Keyword == TEXT("class") || Keyword == TEXT("struct") || Keyword == TEXT("interface") || Keyword == TEXT("module");
}

/** The node at the place in Root that Node has in OriginalRoot, or null. */
static Verse::Vst::TNodePtr<Verse::Vst::Node> FindSamePlace(
	const Verse::Vst::Node& Node,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& OriginalRoot,
	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root)
{
	Verse::SPathToNode Path;
	return Verse::GeneratePathToNode(Node.GetSharedSelf(), OriginalRoot, Path) ? Verse::GetNodeFromPath(Root, Path) : Verse::Vst::TNodePtr<Verse::Vst::Node>();
}

struct FFileCheck
{
	FAutomationTestBase& Test;

	const FString& FilePath;

	const FSourceText& Source;

	const Verse::Vst::TNodeRef<Verse::Vst::Snippet>& Root;

	FCounts& Counts;

	/** What the last edit changed, for the report of a check made on its result. */
	mutable FString LastChange;

	void AddError(const FString& What) const
	{
		// On one line, as the log is read.
		Test.AddError(FString::Printf(TEXT("%s: %s"), *FilePath, *What.Replace(TEXT("\r"), TEXT("")).Replace(TEXT("\n"), TEXT("\\n"))));
	}

	/** The node's locus without the blanks and line breaks it may end with. */
	FSourceSpan GetTrimmedSpan(const Verse::Vst::Node& Node) const
	{
		FSourceSpan Span = Source.ToSpan(Node.Whence());
		while (Span.End > Span.Begin && FChar::IsWhitespace(Source.GetText()[Span.End - 1]))
		{
			--Span.End;
		}
		return Span;
	}

	/** Past the rest of the line Offset is on and the blank lines after it: as far as an edit at Offset may reach without touching the next thing written. */
	int32 SkipLineAndBlankLines(int32 Offset) const
	{
		int32 Line = Source.GetLineIndex(Offset);
		int32 End = Source.GetLineEnd(Line);
		while (Line + 1 < Source.GetLineNum() && Source.IsLineBlank(Line + 1))
		{
			++Line;
			End = Source.GetLineEnd(Line);
		}
		return End;
	}

	/**
	 * Makes one edit and checks what it wrote: the text parses, holds ExpectedAdded, and is the file's text everywhere
	 * outside [Lower, Upper), the span between what is written before and after the edit's place.
	 *
	 * @return The edited text's tree; unset when the edit was refused or failed a check
	 */
	uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> CheckEdit(
		const TCHAR* What,
		TFunctionRef<bool(FSnippetSplicer&)> Edit,
		int32 Lower,
		int32 Upper,
		const FString& ExpectedAdded) const
	{
		++Counts.EditNum;

		FSnippetSplicer Splicer(Source);
		FString Edited;
		if (!Edit(Splicer) || !Splicer.Apply(Edited))
		{
			++Counts.RefusedEdits.FindOrAdd(FString::Printf(TEXT("%s: %s"), What, *Splicer.GetFailureReason()));
			return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
		}

		const FString& Text = Source.GetText();

		int32 Prefix = 0;
		while (Prefix < Text.Len() && Prefix < Edited.Len() && Text[Prefix] == Edited[Prefix])
		{
			++Prefix;
		}

		int32 Suffix = 0;
		while (Suffix < Text.Len() && Suffix < Edited.Len() && Text[Text.Len() - 1 - Suffix] == Edited[Edited.Len() - 1 - Suffix])
		{
			++Suffix;
		}

		LastChange = FString::Printf(TEXT("the text between offsets %d and %d of %d changed, after '%s', where only %d to %d may"),
			FMath::Min(Prefix, Text.Len() - Suffix), FMath::Max(Prefix, Text.Len() - Suffix), Text.Len(), *Text.Mid(FMath::Max(Prefix - 100, 0), FMath::Min(Prefix, 100)), Lower, Upper);

		if (Prefix < Lower || Text.Len() - Suffix > Upper || (!ExpectedAdded.IsEmpty() && !Edited.Contains(ExpectedAdded, ESearchCase::CaseSensitive)))
		{
			AddError(FString::Printf(TEXT("%s changed more than the edit: %s."), What, *LastChange));
			return uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>();
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> EditedRoot = Private::ParseVerseText(Edited);
		if (!EditedRoot.IsSet())
		{
			AddError(FString::Printf(TEXT("%s wrote text that does not parse: %s."), What, *LastChange));
		}

		return EditedRoot;
	}

	void CheckContainer(const Verse::Vst::Node& Macro) const
	{
		const Verse::Vst::Node& Body = *Macro.GetChildren()[Macro.GetChildCount() - 1];
		const int32 MemberNum = Body.GetChildCount();

		// A body may hold what is not a declaration, a comment standing alone say; the model writes declarations only.
		for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Member : Body.GetChildren())
		{
			if (Member->GetElementType() != Verse::Vst::NodeType::Definition && Member->GetElementType() != Verse::Vst::NodeType::TypeSpec)
			{
				++Counts.SkippedContainerNum;
				return;
			}
		}

		const auto CheckMemberNum = [this, &Body](const TCHAR* What, const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>>& EditedRoot, int32 ExpectedNum)
		{
			if (!EditedRoot.IsSet())
			{
				return;
			}

			const Verse::Vst::TNodePtr<Verse::Vst::Node> EditedBody = FindSamePlace(Body, Root, *EditedRoot);
			if (!EditedBody || EditedBody->GetChildCount() != ExpectedNum)
			{
				AddError(FString::Printf(TEXT("%s left %d members where %d were expected: %s."), What, EditedBody ? EditedBody->GetChildCount() : -1, ExpectedNum, *LastChange));
			}
		};

		// What a change to the body may touch when it has no member to stand between: from the keyword on.
		const int32 MacroBegin = Source.ToSpan(Macro.Whence()).Begin;
		const int32 LastMemberEnd = MemberNum > 0 ? GetTrimmedSpan(*Body.GetChildren()[MemberNum - 1]).End : GetTrimmedSpan(Macro).End;

		static const FString AddedMember = TEXT("VcmCorpusAdded<public>:int = 5");
		CheckMemberNum(TEXT("Adding a member"),
			CheckEdit(TEXT("Adding a member"), [&Macro](FSnippetSplicer& Splicer) { return Splicer.AppendMember(Macro, AddedMember); },
				MemberNum > 0 ? LastMemberEnd : MacroBegin, SkipLineAndBlankLines(LastMemberEnd), AddedMember),
			MemberNum + 1);

		if (MemberNum == 0)
		{
			return;
		}

		for (const int32 MemberIndex : { 0, MemberNum - 1 })
		{
			const Verse::Vst::Node& Member = *Body.GetChildren()[MemberIndex];
			const int32 Lower = MemberIndex > 0 ? GetTrimmedSpan(*Body.GetChildren()[MemberIndex - 1]).End : MacroBegin;
			const int32 Upper = MemberIndex + 1 < MemberNum ? Source.ToSpan(Body.GetChildren()[MemberIndex + 1]->Whence()).Begin : SkipLineAndBlankLines(GetTrimmedSpan(Member).End);

			CheckMemberNum(TEXT("Removing a member"),
				CheckEdit(TEXT("Removing a member"), [&Member](FSnippetSplicer& Splicer) { return Splicer.RemoveNode(Member); }, Lower, Upper, FString()),
				MemberNum - 1);

			if (MemberIndex == MemberNum - 1)
			{
				CheckMemberNum(TEXT("Removing a member and adding another"),
					CheckEdit(TEXT("Removing a member and adding another"),
						[&Member, &Macro](FSnippetSplicer& Splicer) { return Splicer.RemoveNode(Member) && Splicer.AppendMember(Macro, AddedMember); }, Lower, Upper, AddedMember),
					MemberNum);
			}
		}
	}

	void Run() const
	{
		FString Mismatch;
		if (!IsSourceOfSnippet(Source, *Root, &Mismatch))
		{
			AddError(FString::Printf(TEXT("The file's text does not match its own syntax tree: %s."), *Mismatch));
			return;
		}

		++Counts.EditNum;

		// Every plain name, qualified ones included, is renamed; reparsing the result then shows where each new
		// spelling landed, which a respelling to the same text could not.
		FSnippetSplicer Splicer(Source);
		bool bAllPlaced = true;
		int32 RenamedNum = 0;
		TArray<FString> Expected;
		VisitTree(*Root, [&Splicer, &bAllPlaced, &RenamedNum, &Expected](const Verse::Vst::Node& Node)
			{
				if (Node.GetElementType() != Verse::Vst::NodeType::Identifier)
				{
					return;
				}

				const FString Spelling = Private::ToFString(Node.As<Verse::Vst::Identifier>().GetSourceText());
				if (!IsPlainName(Spelling))
				{
					Expected.Add(Spelling);
					return;
				}

				const FString Renamed = Spelling + TEXT("Q");
				bAllPlaced &= Splicer.ReplaceAtom(Node, Renamed);
				Expected.Add(Renamed);
				++RenamedNum;
			});

		FString Renamed;
		if (!bAllPlaced || !Splicer.Apply(Renamed))
		{
			AddError(FString::Printf(TEXT("renaming its %d names was refused: %s."), RenamedNum, *Splicer.GetFailureReason()));
			return;
		}

		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> RenamedRoot = Private::ParseVerseText(Renamed);
		if (!RenamedRoot.IsSet())
		{
			AddError(FString::Printf(TEXT("with its %d names renamed, the text no longer parses."), RenamedNum));
			return;
		}

		TArray<FString> Actual;
		GatherSpellings(**RenamedRoot, Actual);
		if (Actual.Num() != Expected.Num())
		{
			AddError(FString::Printf(TEXT("with its names renamed, the text parses to %d names instead of %d."), Actual.Num(), Expected.Num()));
			return;
		}

		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			if (!Actual[Index].Equals(Expected[Index], ESearchCase::CaseSensitive))
			{
				AddError(FString::Printf(TEXT("name %d reads '%s' after renaming, not '%s'."), Index, *Actual[Index], *Expected[Index]));
				return;
			}
		}

		constexpr int32 MaxContainerNum = 6;
		int32 ContainerNum = 0;
		VisitTree(*Root, [this, &ContainerNum](const Verse::Vst::Node& Node)
			{
				if (ContainerNum < MaxContainerNum && IsContainerMacro(Node))
				{
					++ContainerNum;
					CheckContainer(Node);
				}
			});
	}
};

} // namespace UE::VerseCodeModel::Tests::RegenerateRealSources

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRegenerateRealSourcesTest, "System.VerseCodeModel.Regenerate.RealSources", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRegenerateRealSourcesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace UE::VerseCodeModel::Tests;

	TArray<FString> FilePaths;
	for (const FString& Folder : { FPaths::EnginePluginsDir(), FPaths::Combine(FPaths::EngineDir(), TEXT("Restricted")), FPaths::Combine(FPaths::EngineDir(), TEXT("Source/Programs")), FPaths::ProjectDir() })
	{
		IFileManager::Get().FindFilesRecursive(FilePaths, *Folder, TEXT("*.verse"), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);
	}

	RegenerateRealSources::FCounts Counts;
	for (const FString& FilePath : FilePaths)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *FilePath))
		{
			continue;
		}

		++Counts.FileNum;

		// Sources written to fail, of which the compiler's own tests have many, have no tree to check against.
		const uLang::TOptional<Verse::Vst::TNodeRef<Verse::Vst::Snippet>> Root = Private::ParseVerseText(Text);
		if (!Root.IsSet())
		{
			++Counts.UnparsedNum;
			continue;
		}

		const FSourceText Source(MoveTemp(Text));
		const RegenerateRealSources::FFileCheck Check{ *this, FilePath, Source, *Root, Counts };
		Check.Run();
	}

	UE_LOGF(LogVerseCodeModel, Display, "RegenerateRealSources: %d files, %d of them do not parse, %d edits made on the others, %d bodies skipped for holding more than declarations.", Counts.FileNum, Counts.UnparsedNum, Counts.EditNum, Counts.SkippedContainerNum);
	for (const TPair<FString, int32>& Refused : Counts.RefusedEdits)
	{
		UE_LOGF(LogVerseCodeModel, Display, "RegenerateRealSources: refused %d times: %ls.", Refused.Value, *Refused.Key);
	}

	TestTrue(TEXT("The workspace has Verse sources to check"), Counts.FileNum - Counts.UnparsedNum > 100);
	return !HasAnyErrors();
}

#endif // WITH_AUTOMATION_TESTS
