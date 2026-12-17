// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestScript/AssertOverrideQueries.h"

#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// 1 - initial version
// 2 - each line of an entry starts with the head of an assert, and the new line has what the old line has after it; an
//     `order` entry is of an assert_semantic_error whose codes are numbers; two entries of one line are found ignoring the
//     case of the script
static constexpr uint32 GAssertOverridesQueryVersion = 2;

// 1 - initial version
// 2 - the script of an entry is matched ignoring case
static constexpr uint32 GScriptAssertOverridesQueryVersion = 2;

// 1 - initial version
static constexpr uint32 GTestScriptTextQueryVersion = 1;

static void RegisterAssertOverrideQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&AssertOverridesQuery, "AssertOverridesQuery")
		.AddVersion(GAssertOverridesQueryVersion);

	Session.RegisterQuery(&ScriptAssertOverridesQuery, "ScriptAssertOverridesQuery")
		.AddVersion(GScriptAssertOverridesQueryVersion);

	Session.RegisterQuery(&TestScriptTextQuery, "TestScriptTextQuery")
		.AddVersion(GTestScriptTextQueryVersion);
}
static const FQueryRegistrar GAssertOverrideQueriesRegistrar(&RegisterAssertOverrideQueries);

const char* ToString(EAssertOverrideReason Reason)
{
	switch (Reason)
	{
	case EAssertOverrideReason::None: return "";
	case EAssertOverrideReason::Phase: return "phase";
	case EAssertOverrideReason::Decided: return "decided";
	case EAssertOverrideReason::Order: return "order";
	default:
		checkNoEntry();
		return "";
	}
}

TArray<uLang::CUTF8StringView> SplitLines(FMemoryView Text)
{
	const char* Data = static_cast<const char*>(Text.GetData());
	const int64 Num = static_cast<int64>(Text.GetSize());
	int64 Begin = 0;
	if (Num >= 3 && static_cast<uint8>(Data[0]) == 0xef && static_cast<uint8>(Data[1]) == 0xbb && static_cast<uint8>(Data[2]) == 0xbf)
	{
		Begin = 3;
	}

	TArray<uLang::CUTF8StringView> Lines;
	for (int64 Index = Begin; Index <= Num; ++Index)
	{
		if (Index < Num && Data[Index] != '\n')
		{
			continue;
		}
		int64 End = Index;
		if (Index < Num && End > Begin && Data[End - 1] == '\r')
		{
			--End;
		}
		// What follows the last line ending is a line only if it has text
		if (Index < Num || End > Begin)
		{
			Lines.Add(uLang::CUTF8StringView(Data + Begin, static_cast<size_t>(End - Begin)));
		}
		Begin = Index + 1;
	}
	return Lines;
}

bool IsOldLineAt(const TArray<uLang::CUTF8StringView>& Lines, const FAssertOverride& Entry)
{
	return Lines.IsValidIndex(Entry.Line - 1) && Lines[Entry.Line - 1] == Entry.OldLine.ToStringView();
}

static uLang::CUTF8StringView Trim(uLang::CUTF8StringView Text)
{
	while (Text.IsFilled() && (Text.Data()[0] == ' ' || Text.Data()[0] == '\t'))
	{
		Text = Text.SubViewTrimBegin(1);
	}
	while (Text.IsFilled() && (Text.Data()[Text.ByteLen() - 1] == ' ' || Text.Data()[Text.ByteLen() - 1] == '\t'))
	{
		Text = Text.SubViewTrimEnd(1);
	}
	return Text;
}

// "phase", "decided", "order", else None
static EAssertOverrideReason ToAssertOverrideReason(const uLang::CUTF8StringView& Word)
{
	for (const EAssertOverrideReason Reason : {EAssertOverrideReason::Phase, EAssertOverrideReason::Decided, EAssertOverrideReason::Order})
	{
		if (Word == ToString(Reason))
		{
			return Reason;
		}
	}
	return EAssertOverrideReason::None;
}

// The head of an assert at the start of a line
struct FAssertHead
{
	// "assert_semantic_error" or "assert_valid"
	uLang::CUTF8StringView Macro;

	// The macro's name with its specifiers: what is before the clause in parentheses
	uLang::CUTF8StringView Name;

	// What the clause in parentheses lists, each trimmed. None with no clause.
	bool bHasClause = false;
	TArray<uLang::CUTF8StringView> Arguments;

	// What the line has after the head
	uLang::CUTF8StringView Rest;
};

// False for a line that does not start with the head of an assert_semantic_error or an assert_valid
static bool ReadAssertHead(const uLang::CUTF8StringView& Line, FAssertHead& OutHead)
{
	const auto IsNameCharacter = [](uLang::UTF8Char Character)
	{
		return (Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') || (Character >= '0' && Character <= '9') || Character == '_';
	};

	int32 End = 0;
	while (End < Line.ByteLen() && IsNameCharacter(Line.Data()[End]))
	{
		++End;
	}
	OutHead.Macro = Line.SubViewBegin(End);
	if (OutHead.Macro != "assert_semantic_error" && OutHead.Macro != "assert_valid")
	{
		return false;
	}

	// `<specifier>`
	while (End < Line.ByteLen() && Line.Data()[End] == '<')
	{
		const int32 Close = Line.SubViewTrimBegin(End).Find('>');
		if (Close == uLang::IndexNone)
		{
			return false;
		}
		End += Close + 1;
	}
	OutHead.Name = Line.SubViewBegin(End);

	// The clause, which spaces can come before
	int32 Open = End;
	while (Open < Line.ByteLen() && (Line.Data()[Open] == ' ' || Line.Data()[Open] == '\t'))
	{
		++Open;
	}
	if (Open < Line.ByteLen() && Line.Data()[Open] == '(')
	{
		End = Open;
		const int32 Length = Line.SubViewTrimBegin(End + 1).Find(')');
		if (Length == uLang::IndexNone)
		{
			return false;
		}
		OutHead.bHasClause = true;
		uLang::CUTF8StringView Arguments = Line.SubView(End + 1, Length);
		for (;;)
		{
			const int32 Comma = Arguments.Find(',');
			OutHead.Arguments.Add(Trim(Comma == uLang::IndexNone ? Arguments : Arguments.SubViewBegin(Comma)));
			if (Comma == uLang::IndexNone)
			{
				break;
			}
			Arguments = Arguments.SubViewTrimBegin(Comma + 1);
		}
		End += Length + 2;
	}
	OutHead.Rest = Line.SubViewTrimBegin(End);
	return true;
}

static bool IsNumber(const uLang::CUTF8StringView& Text)
{
	for (int32 Index = 0; Index < Text.ByteLen(); ++Index)
	{
		if (Text.Data()[Index] < '0' || Text.Data()[Index] > '9')
		{
			return false;
		}
	}
	return Text.IsFilled();
}

// The two heads are of one assert_semantic_error, and the codes of the new one, each a number, are those of the old one
static bool HasSameCodes(const FAssertHead& OldHead, const FAssertHead& NewHead)
{
	if (OldHead.Macro != "assert_semantic_error" || OldHead.Name != NewHead.Name || !OldHead.bHasClause || !NewHead.bHasClause)
	{
		return false;
	}
	for (const uLang::CUTF8StringView& Code : NewHead.Arguments)
	{
		if (!IsNumber(Code))
		{
			return false;
		}
	}
	TArray<uLang::CUTF8StringView> OldCodes = OldHead.Arguments;
	TArray<uLang::CUTF8StringView> NewCodes = NewHead.Arguments;
	OldCodes.Sort();
	NewCodes.Sort();
	return OldCodes == NewCodes;
}

void AssertOverridesQuery(IQueryContext& Context, TOutputHandle<FAssertOverrides> OutHandle, uLang::CUTF8String Path)
{
	FAssertOverrides Result;
	const TArray<uLang::CUTF8StringView> Lines = SplitLines(Context.ReadFile(Path).GetBytes());

	const auto AddGlitch = [&Result, &Path](int32 LineIndex, const char* Message)
	{
		FGlitchRecord& Glitch = Result.Glitches.AddDefaulted_GetRef();
		Glitch.Id = static_cast<uint16>(VerseLegacy::EDiagnostic::ErrSemantic_Internal);
		Glitch.Message = Message;
		Glitch.SnippetPath = Path;
		Glitch.BeginRow = static_cast<uint32>(LineIndex);
		Glitch.EndRow = static_cast<uint32>(LineIndex);
	};

	for (int32 Index = 0; Index < Lines.Num(); ++Index)
	{
		const uLang::CUTF8StringView& Header = Lines[Index];
		if (Header.IsEmpty() || Header.StartsWith("#"))
		{
			continue;
		}
		if (!Header.StartsWith("@ "))
		{
			AddGlitch(Index, "Expected a comment, an empty line or the `@ <script>:<line>` of an entry.");
			continue;
		}

		const int32 HeaderIndex = Index;
		if (Index + 2 >= Lines.Num() || !Lines[Index + 1].StartsWith("- ") || !Lines[Index + 2].StartsWith("+ "))
		{
			AddGlitch(HeaderIndex, "Expected `- <old line>` and `+ <new line>` after the `@` line of an entry.");
			continue;
		}
		Index += 2;

		FAssertOverride Entry;
		Entry.OldLine = uLang::CUTF8String(Lines[HeaderIndex + 1].SubViewTrimBegin(2));
		Entry.NewLine = uLang::CUTF8String(Lines[HeaderIndex + 2].SubViewTrimBegin(2));

		// `# <reason>: <words>`, on the line before
		const uLang::CUTF8StringView Comment = HeaderIndex != 0 && Lines[HeaderIndex - 1].StartsWith("#") ? Lines[HeaderIndex - 1].SubViewTrimBegin(1) : uLang::CUTF8StringView();
		const int32 ReasonEnd = Comment.Find(':');
		Entry.Reason = ReasonEnd == uLang::IndexNone ? EAssertOverrideReason::None : ToAssertOverrideReason(Trim(Comment.SubViewBegin(ReasonEnd)));
		if (Entry.Reason == EAssertOverrideReason::None)
		{
			AddGlitch(HeaderIndex, "Expected `# phase: <words>`, `# decided: <words>` or `# order: <words>` on the line before the `@` line of an entry.");
			continue;
		}
		if (Entry.Reason != EAssertOverrideReason::Order && Trim(Comment.SubViewTrimBegin(ReasonEnd + 1)).IsEmpty())
		{
			AddGlitch(HeaderIndex - 1, "A `phase` or `decided` entry says in a few words what shows it.");
			continue;
		}

		// `@ <script>:<line>`
		const uLang::CUTF8StringView Place = Header.SubViewTrimBegin(2);
		const int32 ScriptEnd = Place.RFind(':');
		const uLang::CUTF8StringView Digits = ScriptEnd == uLang::IndexNone ? uLang::CUTF8StringView() : Place.SubViewTrimBegin(ScriptEnd + 1);
		bool bPlace = ScriptEnd != uLang::IndexNone && ScriptEnd != 0 && Digits.IsFilled() && Digits.ByteLen() <= 8 && !Place.Contains('\\');
		for (int32 DigitIndex = 0; bPlace && DigitIndex < Digits.ByteLen(); ++DigitIndex)
		{
			bPlace = Digits.Data()[DigitIndex] >= '0' && Digits.Data()[DigitIndex] <= '9';
			Entry.Line = Entry.Line * 10 + (Digits.Data()[DigitIndex] - '0');
		}
		if (!bPlace || Entry.Line == 0)
		{
			AddGlitch(HeaderIndex, "Expected `@ <script>:<line>`: the script's path under the directory of the test scripts, with `/`, and a line counted from 1.");
			continue;
		}
		Entry.Script = uLang::CUTF8String(Place.SubViewBegin(ScriptEnd));

		if (Result.Entries.ContainsByPredicate([&Entry](const FAssertOverride& Other) { return Other.Line == Entry.Line && Other.Script.ToStringView().IsEqualCaseIndependent(Entry.Script.ToStringView()); }))
		{
			AddGlitch(HeaderIndex, "The line has an entry already.");
			continue;
		}
		if (Entry.OldLine == Entry.NewLine)
		{
			AddGlitch(HeaderIndex + 2, "The new line is the old line.");
			continue;
		}

		// An entry changes the head of an assert, and nothing of its body
		FAssertHead OldHead;
		FAssertHead NewHead;
		if (!ReadAssertHead(Entry.OldLine.ToStringView(), OldHead))
		{
			AddGlitch(HeaderIndex + 1, "The old line of an entry starts with `assert_semantic_error` or `assert_valid`, and its clause in parentheses ends on the line.");
			continue;
		}
		if (!ReadAssertHead(Entry.NewLine.ToStringView(), NewHead))
		{
			AddGlitch(HeaderIndex + 2, "The new line of an entry starts with `assert_semantic_error` or `assert_valid`, and its clause in parentheses ends on the line.");
			continue;
		}
		if (OldHead.Rest != NewHead.Rest)
		{
			AddGlitch(HeaderIndex + 2, "The new line of an entry has what the old line has after the name of the assert and its clause in parentheses: an entry does not change the body.");
			continue;
		}
		if (Entry.Reason == EAssertOverrideReason::Order && (!HasSameCodes(OldHead, NewHead) || Entry.OldLine.ByteLen() != Entry.NewLine.ByteLen()))
		{
			AddGlitch(HeaderIndex + 2, "The new line of an `order` entry is the old line, an `assert_semantic_error`, with its codes, each a number, in another order, and nothing else changed.");
			continue;
		}

		Result.Entries.Add(MoveTemp(Entry));
	}

	OutHandle.Finalize(MoveTemp(Result));
}

void ScriptAssertOverridesQuery(IQueryContext& Context, TOutputHandle<FAssertOverrides> OutHandle, TQueryHandle<FAssertOverrides> Overrides, uLang::CUTF8String Script)
{
	FAssertOverrides Result;
	for (const FAssertOverride& Entry : Overrides.Get()->Entries)
	{
		if (Entry.Script.ToStringView().IsEqualCaseIndependent(Script.ToStringView()))
		{
			Result.Entries.Add(Entry);
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

void TestScriptTextQuery(IQueryContext& Context, FOutputHandleUntyped OutHandle, uLang::CUTF8String Path, TQueryHandle<FAssertOverrides> Overrides)
{
	const TQueryHandleUntyped File = Context.ReadFile(Path);
	const FMemoryView Bytes = File.GetBytes();
	const TArray<uLang::CUTF8StringView> Lines = SplitLines(Bytes);

	TArray<const FAssertOverride*> Entries;
	for (const FAssertOverride& Entry : Overrides.Get()->Entries)
	{
		if (IsOldLineAt(Lines, Entry))
		{
			Entries.Add(&Entry);
		}
	}
	if (Entries.IsEmpty())
	{
		OutHandle.FinalizeForward(File);
		return;
	}
	Entries.Sort([](const FAssertOverride& A, const FAssertOverride& B) { return A.Line < B.Line; });

	TArray64<uint8> Text;
	const uint8* From = static_cast<const uint8*>(Bytes.GetData());
	const uint8* End = From + Bytes.GetSize();
	for (const FAssertOverride* Entry : Entries)
	{
		const uint8* LineBegin = reinterpret_cast<const uint8*>(Lines[Entry->Line - 1].Data());
		Text.Append(From, static_cast<int64>(LineBegin - From));
		Text.Append(reinterpret_cast<const uint8*>(Entry->NewLine.AsCString()), static_cast<int64>(Entry->NewLine.ByteLen()));
		From = LineBegin + Entry->OldLine.ByteLen();
	}
	Text.Append(From, static_cast<int64>(End - From));
	OutHandle.FinalizeBytes(MoveTemp(Text));
}

uLang::CUTF8String DescribeAssertHeadChange(const FAssertOverride& Entry)
{
	const auto GetHead = [](const uLang::CUTF8String& Line)
	{
		FAssertHead Head;
		const uLang::CUTF8StringView View = Line.ToStringView();
		return uLang::CUTF8String(ReadAssertHead(View, Head) ? View.SubViewBegin(View.ByteLen() - Head.Rest.ByteLen()) : View);
	};
	return uLang::CUTF8String("%s -> %s", GetHead(Entry.OldLine).AsCString(), GetHead(Entry.NewLine).AsCString());
}
