// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelTextColumn.h"

namespace VerseCodeModelTextColumnTestsPrivate
{

// "a", then characters of two, three and four UTF-8 bytes, then "b". The four-byte one is a surrogate pair in UTF-16.
const TCHAR* MixedLine = TEXT("a\u00E9\u20AC\U0001F600b");

} // namespace VerseCodeModelTextColumnTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTextColumnUtf8ToIndexTest, "System.VerseCodeModel.TextColumn.Utf8ToStringIndex", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTextColumnUtf8ToIndexTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace VerseCodeModelTextColumnTestsPrivate;

	const FString Line = MixedLine;
	if (!TestEqual(TEXT("The line holds six UTF-16 code units"), Line.Len(), 6))
	{
		return false;
	}

	TestEqual(TEXT("Byte 0 is the first character"), Utf8ColumnToStringIndex(Line, 0), 0);
	TestEqual(TEXT("Byte 1 starts the two-byte character"), Utf8ColumnToStringIndex(Line, 1), 1);
	TestEqual(TEXT("Byte 2, inside it, names it"), Utf8ColumnToStringIndex(Line, 2), 1);
	TestEqual(TEXT("Byte 3 starts the three-byte character"), Utf8ColumnToStringIndex(Line, 3), 2);
	TestEqual(TEXT("Byte 6 starts the four-byte character"), Utf8ColumnToStringIndex(Line, 6), 3);
	TestEqual(TEXT("Byte 9, its last, names its first code unit"), Utf8ColumnToStringIndex(Line, 9), 3);
	TestEqual(TEXT("Byte 10 is the character after the surrogate pair"), Utf8ColumnToStringIndex(Line, 10), 5);
	TestEqual(TEXT("The byte past the end is the line's end"), Utf8ColumnToStringIndex(Line, 11), 6);
	TestEqual(TEXT("A column far past the end is clamped"), Utf8ColumnToStringIndex(Line, 99), 6);
	TestEqual(TEXT("A negative column is clamped"), Utf8ColumnToStringIndex(Line, -1), 0);
	TestEqual(TEXT("An empty line has only its start"), Utf8ColumnToStringIndex(FString(), 3), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTextColumnIndexToUtf8Test, "System.VerseCodeModel.TextColumn.StringIndexToUtf8", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTextColumnIndexToUtf8Test::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace VerseCodeModelTextColumnTestsPrivate;

	const FString Line = MixedLine;

	TestEqual(TEXT("Index 0 is byte 0"), StringIndexToUtf8Column(Line, 0), 0);
	TestEqual(TEXT("Index 1 is byte 1"), StringIndexToUtf8Column(Line, 1), 1);
	TestEqual(TEXT("Index 2 is byte 3"), StringIndexToUtf8Column(Line, 2), 3);
	TestEqual(TEXT("Index 3 is byte 6"), StringIndexToUtf8Column(Line, 3), 6);
	TestEqual(TEXT("Index 4, inside the surrogate pair, names the pair"), StringIndexToUtf8Column(Line, 4), 6);
	TestEqual(TEXT("Index 5 is byte 10"), StringIndexToUtf8Column(Line, 5), 10);
	TestEqual(TEXT("The end is byte 11"), StringIndexToUtf8Column(Line, 6), 11);
	TestEqual(TEXT("An index past the end is clamped"), StringIndexToUtf8Column(Line, 99), 11);

	for (int32 Index : { 0, 1, 2, 3, 5, 6 })
	{
		TestEqual(*FString::Printf(TEXT("Index %d survives the round trip"), Index), Utf8ColumnToStringIndex(Line, StringIndexToUtf8Column(Line, Index)), Index);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTextColumnLineSpansTest, "System.VerseCodeModel.TextColumn.LineSpans", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTextColumnLineSpansTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;
	using namespace VerseCodeModelTextColumnTestsPrivate;

	const TArray<FString> Lines = { TEXT("first"), FString(MixedLine), FString(), TEXT("last") };

	auto Gather = [&Lines](int32 StartLine, int32 StartColumn, int32 EndLine, int32 EndColumn)
	{
		FVerseCodeModelTextRange Range;
		Range.StartLine = StartLine;
		Range.StartColumn = StartColumn;
		Range.EndLine = EndLine;
		Range.EndColumn = EndColumn;
		TArray<FVerseCodeModelLineSpan> Spans;
		GatherLineSpans(Range, Lines, Spans);
		return Spans;
	};

	auto IsSpan = [](const TArray<FVerseCodeModelLineSpan>& Spans, int32 Index, int32 Line, int32 Begin, int32 End)
	{
		return Spans.IsValidIndex(Index) && Spans[Index].Line == Line && Spans[Index].BeginIndex == Begin && Spans[Index].EndIndex == End;
	};

	TArray<FVerseCodeModelLineSpan> Spans = Gather(1, 3, 1, 10);
	TestTrue(TEXT("Bytes 3 to 10 of the mixed line are its indices 2 to 5"), Spans.Num() == 1 && IsSpan(Spans, 0, 1, 2, 5));

	Spans = Gather(0, 2, 1, 1);
	TestTrue(TEXT("A range over two lines gives a span on each"), Spans.Num() == 2 && IsSpan(Spans, 0, 0, 2, 5) && IsSpan(Spans, 1, 1, 0, 1));

	Spans = Gather(0, 5, 1, 0);
	TestTrue(TEXT("Spans that show nothing are dropped, and the one left widens to the character before"), Spans.Num() == 1 && IsSpan(Spans, 0, 0, 4, 5));

	Spans = Gather(3, 1, 3, 1);
	TestTrue(TEXT("An empty range widens to the character it is at"), Spans.Num() == 1 && IsSpan(Spans, 0, 3, 1, 2));

	Spans = Gather(1, 11, 1, 11);
	TestTrue(TEXT("An empty range at a line's end widens to its last character"), Spans.Num() == 1 && IsSpan(Spans, 0, 1, 5, 6));

	Spans = Gather(1, 6, 1, 6);
	TestTrue(TEXT("An empty range at a surrogate pair widens to the pair"), Spans.Num() == 1 && IsSpan(Spans, 0, 1, 3, 5));

	Spans = Gather(2, 0, 2, 0);
	TestTrue(TEXT("On an empty line the span stays empty"), Spans.Num() == 1 && IsSpan(Spans, 0, 2, 0, 0));

	Spans = Gather(9, 0, 9, 3);
	TestTrue(TEXT("A range past the text is shown at the end of the last line"), Spans.Num() == 1 && IsSpan(Spans, 0, 3, 3, 4));

	Spans = Gather(3, 1, 9, 0);
	TestTrue(TEXT("A range that runs past the text ends with the last line"), Spans.Num() == 1 && IsSpan(Spans, 0, 3, 1, 4));

	Spans.Reset();
	GatherLineSpans(FVerseCodeModelTextRange(), TArray<FString>(), Spans);
	TestEqual(TEXT("No lines, no spans"), Spans.Num(), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTextColumnDiagnosticTest, "System.VerseCodeModel.TextColumn.DiagnosticAfterNonAscii", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTextColumnDiagnosticTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel;

	// A block comment of non-ASCII characters before the error on the same line: the compiler's column counts their
	// bytes, the string's index their code units.
	const FString SnippetPath = TEXT("vcm_text_column_snippet.verse");
	const FString ErrorLine = TEXT("    Value<public>:int = <# \u00E9\u20AC\U0001F600 #> \"x\"");
	const FString SnippetText = FString::Printf(TEXT("text_column_subject<public> := class:\n%s\n"), *ErrorLine);

	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_text_column_tests");
	Inputs.Snippets.Add({ SnippetPath, SnippetText });
	const TSharedPtr<IVerseCodeModelProgram> Program = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs))->Compile();
	if (!TestTrue(TEXT("The snippet fails to compile"), Program.IsValid() && !Program->Succeeded()))
	{
		return false;
	}

	const FVerseCodeModelDiagnostic* Error = Program->GetDiagnostics().FindByPredicate(
		[](const FVerseCodeModelDiagnostic& Diagnostic)
		{
			return Diagnostic.bIsError;
		});
	if (!TestNotNull(TEXT("An error is reported"), Error) || !TestEqual(TEXT("On the field's line"), Error->Range.StartLine, 1))
	{
		return false;
	}

	const int32 LiteralIndex = ErrorLine.Find(TEXT("\"x\""));
	const int32 LiteralColumn = StringIndexToUtf8Column(ErrorLine, LiteralIndex);
	TestTrue(TEXT("The literal's byte column is past its string index"), LiteralColumn > LiteralIndex);
	AddInfo(FString::Printf(TEXT("Error at byte column %d to %d: %s"), Error->Range.StartColumn, Error->Range.EndColumn, *Error->Message));

	// The compiler names the string's contents, the x between the quotes: its columns count the comment's bytes.
	TestEqual(TEXT("The error's start, converted, is the x in the string"), Utf8ColumnToStringIndex(ErrorLine, Error->Range.StartColumn), LiteralIndex + 1);
	TestEqual(TEXT("The error's end, converted, is the closing quote in the string"), Utf8ColumnToStringIndex(ErrorLine, Error->Range.EndColumn), LiteralIndex + 2);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
