// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Api/VerseCodeModelDebug.h"
#include "Misc/StringBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelCharValueTestsPrivate
{

const TCHAR* Char8Snippet = TEXT(R"(
	char_holder<public> := class<concrete>:
	    K<public>:char = 'k'

	char_subject<public> := class:
	    Letter<public>:char = 'a'
	    Newline<public>:char = '\n'
	    Quote<public>:char = '\''
	    Zero<public>:char = 0o00
	    High<public>:char = 0oFF
	    var Mutable<public>:char = 'b'
	    Missing<public>:char
	    Word<public>:[]char = "ab"
	    Maybe<public>:?char = option{'q'}
	    Holder<public>:char_holder = char_holder{K := 'z'}
)");

TSharedPtr<FVerseCodeModelChar8Value> GetChar8(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelChar8Value>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelChar8Value> GetHolderChar8(const FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(TEXT("Holder")).Pin();
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Field.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Archetype.IsValid() ? CastNode<FVerseCodeModelChar8Value>(Archetype->GetMutableElementValueByName(TEXT("K")).Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelChar8Value> GetOptionChar8(const FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(TEXT("Maybe")).Pin();
	const TSharedPtr<FVerseCodeModelOptionValue> Option = Field.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Option.IsValid() ? CastNode<FVerseCodeModelChar8Value>(Option->GetMutableHeldValue().Pin()) : nullptr;
}

int32 GetCodeUnit(const TSharedPtr<FVerseCodeModelChar8Value>& Char8)
{
	return Char8.IsValid() ? static_cast<int32>(Char8->GetValue()) : INDEX_NONE;
}

} // namespace VerseCodeModelCharValueTestsPrivate

// -----------------------------------------------------------------------------------------------------
// A `char` reads as a code unit in every spelling, at every depth; `[]char` stays a string.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar8ReadTest, "System.VerseCodeModel.Char8.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar8ReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(Char8Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("'a'"), GetCodeUnit(GetChar8(*Class, TEXT("Letter"))), int32('a'));
	TestEqual(TEXT("'\\n'"), GetCodeUnit(GetChar8(*Class, TEXT("Newline"))), int32('\n'));
	TestEqual(TEXT("'\\''"), GetCodeUnit(GetChar8(*Class, TEXT("Quote"))), int32('\''));
	TestEqual(TEXT("0o00"), GetCodeUnit(GetChar8(*Class, TEXT("Zero"))), 0);
	TestEqual(TEXT("0oFF"), GetCodeUnit(GetChar8(*Class, TEXT("High"))), 0xFF);
	TestEqual(TEXT("A var field"), GetCodeUnit(GetChar8(*Class, TEXT("Mutable"))), int32('b'));
	TestEqual(TEXT("A field with no initializer holds the zero code unit"), GetCodeUnit(GetChar8(*Class, TEXT("Missing"))), 0);
	TestEqual(TEXT("An archetype member"), GetCodeUnit(GetHolderChar8(*Class)), int32('z'));
	TestEqual(TEXT("Inside an option"), GetCodeUnit(GetOptionChar8(*Class)), int32('q'));

	if (const TSharedPtr<FVerseCodeModelChar8Value> Letter = GetChar8(*Class, TEXT("Letter")))
	{
		TestTrue(TEXT("Declared as char"), Letter->GetDeclaredType() == FVerseCodeModelType::Char8());
		TestEqual(TEXT("Spelled as Verse does"), Letter->ToVerseText().Get(FString()), FString(TEXT("'a'")));
		TestFalse(TEXT("Not modified"), Letter->IsModified());
	}

	if (const TSharedPtr<const FVerseCodeModelField> Word = Class->GetField(TEXT("Word")).Pin())
	{
		TestTrue(TEXT("[]char is still a string"), Word->GetValue().Pin()->IsA<FVerseCodeModelStringValue>());
		TestTrue(TEXT("Declared as string"), Word->GetType() == FVerseCodeModelType::String());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Every one of the 256 code units is written in a spelling the compiler reads back as that code unit.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar8EveryCodeUnitTest, "System.VerseCodeModel.Char8.EveryCodeUnit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar8EveryCodeUnitTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	// Every field starts as 'x', so that each one is written by an edit, the zero code unit included.
	TStringBuilder<16384> Snippet;
	Snippet << TEXT("\n\tchar_all<public> := class:\n");
	for (int32 CodeUnit = 0; CodeUnit < 256; ++CodeUnit)
	{
		Snippet.Appendf(TEXT("\t    C%d<public>:char = 'x'\n"), CodeUnit);
	}

	const FVerseCodeModelTestScope Scope(Snippet.ToString());
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char_all"));
	if (!Class.IsValid())
	{
		return false;
	}

	for (int32 CodeUnit = 0; CodeUnit < 256; ++CodeUnit)
	{
		const TSharedPtr<FVerseCodeModelChar8Value> Char8 = GetChar8(*Class, *FString::Printf(TEXT("C%d"), CodeUnit));
		if (!TestNotNull(*FString::Printf(TEXT("C%d"), CodeUnit), Char8.Get()))
		{
			return false;
		}

		Char8->SetValue(static_cast<uint8>(CodeUnit));
	}

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("char_all"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("A printable character as itself: %s"), *Source), Stripped.Contains(TEXT("C97<public>:char='a'")));
	TestTrue(TEXT("A newline escaped"), Stripped.Contains(TEXT("C10<public>:char='\\n'")));
	TestTrue(TEXT("A quote escaped"), Stripped.Contains(TEXT("C39<public>:char='\\''")));
	TestTrue(TEXT("A brace escaped"), Stripped.Contains(TEXT("C123<public>:char='\\{'")));
	TestTrue(TEXT("The zero code unit as a code"), Stripped.Contains(TEXT("C0<public>:char=0o00")));
	TestTrue(TEXT("A code unit above ASCII as a code"), Stripped.Contains(TEXT("C233<public>:char=0oE9")));

	if (!TestTrue(TEXT("Every spelling compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	for (int32 CodeUnit = 0; CodeUnit < 256; ++CodeUnit)
	{
		TestEqual(*FString::Printf(TEXT("C%d reads back as itself"), CodeUnit), GetCodeUnit(GetChar8(*Class, *FString::Printf(TEXT("C%d"), CodeUnit))), CodeUnit);
	}
	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Edits all the way round, a declaration left alone stays as written, and a build of the unsaved sources
// puts the values back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar8RoundTripTest, "System.VerseCodeModel.Char8.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar8RoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(Char8Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString Unedited;
	if (Scope.RegenerateSource(*this, TEXT("char_subject"), Unedited))
	{
		TestEqual(TEXT("With no edit the source is written back as it was"), StripWhitespace(Unedited), StripWhitespace(Scope.GetCodeModel().Source().GetSourceText(Class->GetVersePath())));
	}

	const TSharedPtr<FVerseCodeModelChar8Value> Letter = GetChar8(*Class, TEXT("Letter"));
	const TSharedPtr<FVerseCodeModelChar8Value> Zero = GetChar8(*Class, TEXT("Zero"));
	const TSharedPtr<FVerseCodeModelChar8Value> Mutable = GetChar8(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelChar8Value> Missing = GetChar8(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelChar8Value> Member = GetHolderChar8(*Class);
	const TSharedPtr<FVerseCodeModelChar8Value> Held = GetOptionChar8(*Class);
	if (!Letter || !Zero || !Mutable || !Missing || !Member || !Held)
	{
		AddError(TEXT("A field of the snippet is missing or of another kind."));
		return false;
	}

	TestTrue(TEXT("Set to a value with no printable form"), Letter->SetValue(0x07).bOk);
	TestTrue(TEXT("Modified"), Letter->IsModified());
	TestEqual(TEXT("Spelled as a code"), Letter->ToVerseText().Get(FString()), FString(TEXT("0o07")));
	Zero->SetValue('Z');
	Mutable->SetValue('\t');
	Missing->SetValue('m');
	Member->SetValue('}');
	Held->SetValue(0x80);

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("char_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("'a' to a code: %s"), *Source), Stripped.Contains(TEXT("Letter<public>:char=0o07")));
	TestTrue(TEXT("A code to 'Z'"), Stripped.Contains(TEXT("Zero<public>:char='Z'")));
	TestTrue(TEXT("The var field"), Stripped.Contains(TEXT("varMutable<public>:char='\\t'")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:char='m'")));
	TestTrue(TEXT("The archetype member"), Stripped.Contains(TEXT("Holder<public>:char_holder=char_holder{K:='\\}'}")));
	TestTrue(TEXT("Inside an option"), Stripped.Contains(TEXT("Maybe<public>:?char=option{0o80}")));
	TestTrue(TEXT("The others are left as written"), Stripped.Contains(TEXT("Newline<public>:char='\\n'")) && Stripped.Contains(TEXT("High<public>:char=0oFF")) && Stripped.Contains(TEXT("Word<public>:[]char=\"ab\"")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	TestEqual(TEXT("Letter"), GetCodeUnit(GetChar8(*Class, TEXT("Letter"))), 0x07);
	TestEqual(TEXT("Zero"), GetCodeUnit(GetChar8(*Class, TEXT("Zero"))), int32('Z'));
	TestEqual(TEXT("Mutable"), GetCodeUnit(GetChar8(*Class, TEXT("Mutable"))), int32('\t'));
	TestEqual(TEXT("Missing"), GetCodeUnit(GetChar8(*Class, TEXT("Missing"))), int32('m'));
	TestEqual(TEXT("The member"), GetCodeUnit(GetHolderChar8(*Class)), int32('}'));
	TestEqual(TEXT("The option's"), GetCodeUnit(GetOptionChar8(*Class)), 0x80);

	// An edit a build of the unsaved sources discards.
	GetChar8(*Class, TEXT("High"))->SetValue('h');
	if (TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		TestEqual(TEXT("The build puts the source's value back"), GetCodeUnit(GetChar8(*Class, TEXT("High"))), 0xFF);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The type's text form, a value built from the type alone, and the value's text import.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar8TextTest, "System.VerseCodeModel.Char8.UnauthoredAndText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar8TextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(Char8Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("char_subject"));

	TestEqual(TEXT("char displays as char"), FVerseCodeModelType::Char8().ToDisplayText(), FString(TEXT("char")));
	TestTrue(TEXT("An array of char is the string type"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Char8()) == FVerseCodeModelType::String());
	TestTrue(TEXT("An array of ?char is an array"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::OptionOf(FVerseCodeModelType::Char8())).GetKind() == EVerseCodeModelTypeKind::Array);

	const auto Parses = [this, &CodeModel, &SubjectPath](const TCHAR* Text, const FVerseCodeModelType& Expected)
	{
		const TOptional<FVerseCodeModelType> Type = CodeModel.Text().ParseType(Text, SubjectPath);
		TestTrue(FString::Printf(TEXT("'%s' parses as '%s'"), Text, *Expected.ToDisplayText()), Type.IsSet() && *Type == Expected);
	};
	Parses(TEXT("char"), FVerseCodeModelType::Char8());
	Parses(TEXT("[]char"), FVerseCodeModelType::String());
	Parses(TEXT("?char"), FVerseCodeModelType::OptionOf(FVerseCodeModelType::Char8()));
	Parses(TEXT("[][]char"), FVerseCodeModelType::ArrayOf(FVerseCodeModelType::String()));

	const TSharedPtr<FVerseCodeModelChar8Value> Unauthored = CastNode<FVerseCodeModelChar8Value>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Char8()));
	TestTrue(TEXT("An unauthored char is the zero code unit"), Unauthored.IsValid() && Unauthored->GetValue() == 0);

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char_subject"));
	const TSharedPtr<FVerseCodeModelChar8Value> Letter = Class.IsValid() ? GetChar8(*Class, TEXT("Letter")) : nullptr;
	if (TestNotNull(TEXT("Letter"), Letter.Get()))
	{
		TestTrue(TEXT("'x' imports"), Letter->ImportVerseText(TEXT("'x'")).bOk);
		TestEqual(TEXT("As x"), GetCodeUnit(Letter), int32('x'));
		TestTrue(TEXT("0o41 imports"), Letter->ImportVerseText(TEXT("0o41")).bOk);
		TestEqual(TEXT("As A"), GetCodeUnit(Letter), 0x41);
		TestTrue(TEXT("An escape imports"), Letter->ImportVerseText(TEXT("'\\\\'")).bOk);
		TestEqual(TEXT("As a backslash"), GetCodeUnit(Letter), int32('\\'));
		TestFalse(TEXT("A char32 literal is no char"), Letter->CanImportVerseText(TEXT("0u00041")).bOk);
		TestFalse(TEXT("Nor is a string"), Letter->CanImportVerseText(TEXT("\"a\"")).bOk);
		TestEqual(TEXT("And exports as Verse"), Letter->ExportVerseText().Get(FString()), FString(TEXT("'\\\\'")));
	}

	const TSharedPtr<FVerseCodeModelField> Extra = Class->ImportFieldVerseText(TEXT("Extra<public>:char = 'e'")).Pin();
	if (TestNotNull(TEXT("A char field imports"), Extra.Get()))
	{
		TestTrue(TEXT("Holding e"), Extra.IsValid() && GetCodeUnit(CastNode<FVerseCodeModelChar8Value>(Extra->GetMutableValue().Pin())) == int32('e'));
	}

	// The syntax tree dump reads a char literal, which it once took for an atom's text.
	TestTrue(TEXT("The VST dump shows the char literal"), CodeModel.Debug().PrintVst(SubjectPath).Contains(TEXT("CharLiteral")));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A `char32` reads as a scalar value in both its spellings, at every depth; `[]char32` is an array of them.
// -----------------------------------------------------------------------------------------------------

namespace VerseCodeModelCharValueTestsPrivate
{

// The snippet's one non-ASCII character is put in by MakeChar32Snippet, so that this file stays ASCII.
const TCHAR* Char32SnippetTemplate = TEXT(R"(
	char32_holder<public> := class<concrete>:
	    K<public>:char32 = 0u0004B

	char32_subject<public> := class:
	    Accent<public>:char32 = '{e_acute}'
	    Smile<public>:char32 = 0u1F600
	    Highest<public>:char32 = 0u10FFFF
	    Zero<public>:char32 = 0u0
	    var Mutable<public>:char32 = 0u00062
	    Missing<public>:char32
	    Many<public>:[]char32 = array{0u1F600, 0u00041}
	    Maybe<public>:?char32 = option{0u00071}
	    Holder<public>:char32_holder = char32_holder{K := 0u0005A}
)");

FString MakeChar32Snippet()
{
	return FString(Char32SnippetTemplate).Replace(TEXT("{e_acute}"), TEXT("\u00E9"));
}

TSharedPtr<FVerseCodeModelChar32Value> GetChar32(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelChar32Value>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelArrayValue> GetArray(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(FieldName).Pin();
	return Field.IsValid() ? CastNode<FVerseCodeModelArrayValue>(Field->GetMutableValue().Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelChar32Value> GetChar32Element(const FVerseCodeModelClass& Class, const TCHAR* FieldName, int32 Index)
{
	const TSharedPtr<FVerseCodeModelArrayValue> Array = GetArray(Class, FieldName);
	return Array.IsValid() ? CastNode<FVerseCodeModelChar32Value>(Array->GetMutableElementValue(Index).Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelChar32Value> GetHolderChar32(const FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(TEXT("Holder")).Pin();
	const TSharedPtr<FVerseCodeModelArchetypeValue> Archetype = Field.IsValid() ? CastNode<FVerseCodeModelArchetypeValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Archetype.IsValid() ? CastNode<FVerseCodeModelChar32Value>(Archetype->GetMutableElementValueByName(TEXT("K")).Pin()) : nullptr;
}

TSharedPtr<FVerseCodeModelChar32Value> GetOptionChar32(const FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelField> Field = const_cast<FVerseCodeModelClass&>(Class).GetMutableField(TEXT("Maybe")).Pin();
	const TSharedPtr<FVerseCodeModelOptionValue> Option = Field.IsValid() ? CastNode<FVerseCodeModelOptionValue>(Field->GetMutableValue().Pin()) : nullptr;
	return Option.IsValid() ? CastNode<FVerseCodeModelChar32Value>(Option->GetMutableHeldValue().Pin()) : nullptr;
}

int64 GetCodePoint(const TSharedPtr<FVerseCodeModelChar32Value>& Char32)
{
	return Char32.IsValid() ? static_cast<int64>(Char32->GetValue()) : INDEX_NONE;
}

} // namespace VerseCodeModelCharValueTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar32ReadTest, "System.VerseCodeModel.Char32.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar32ReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(MakeChar32Snippet());
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char32_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("A quoted character"), GetCodePoint(GetChar32(*Class, TEXT("Accent"))), int64(0xE9));
	TestEqual(TEXT("The code-point form"), GetCodePoint(GetChar32(*Class, TEXT("Smile"))), int64(0x1F600));
	TestEqual(TEXT("The highest scalar value"), GetCodePoint(GetChar32(*Class, TEXT("Highest"))), int64(0x10FFFF));
	TestEqual(TEXT("Zero"), GetCodePoint(GetChar32(*Class, TEXT("Zero"))), int64(0));
	TestEqual(TEXT("A var field"), GetCodePoint(GetChar32(*Class, TEXT("Mutable"))), int64('b'));
	TestEqual(TEXT("A field with no initializer holds zero"), GetCodePoint(GetChar32(*Class, TEXT("Missing"))), int64(0));
	TestEqual(TEXT("An archetype member"), GetCodePoint(GetHolderChar32(*Class)), int64('Z'));
	TestEqual(TEXT("Inside an option"), GetCodePoint(GetOptionChar32(*Class)), int64('q'));

	if (const TSharedPtr<FVerseCodeModelArrayValue> Many = GetArray(*Class, TEXT("Many")); TestNotNull(TEXT("[]char32 is an array"), Many.Get()))
	{
		TestTrue(TEXT("Declared as []char32"), Many->GetDeclaredType() == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Char32()));
		TestEqual(TEXT("Of two"), Many->GetElementNum(), 2);
		TestEqual(TEXT("The first element"), GetCodePoint(GetChar32Element(*Class, TEXT("Many"), 0)), int64(0x1F600));
		TestEqual(TEXT("The second"), GetCodePoint(GetChar32Element(*Class, TEXT("Many"), 1)), int64('A'));
		TestTrue(TEXT("Whose default element is a char32"), Many->GetDefaultElement().IsA<FVerseCodeModelChar32Value>());
	}

	if (const TSharedPtr<FVerseCodeModelChar32Value> Accent = GetChar32(*Class, TEXT("Accent")))
	{
		TestTrue(TEXT("Declared as char32"), Accent->GetDeclaredType() == FVerseCodeModelType::Char32());
		TestEqual(TEXT("Spelled in the code-point form"), Accent->ToVerseText().Get(FString()), FString(TEXT("0u000E9")));
		TestFalse(TEXT("Not modified"), Accent->IsModified());
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The scalar-value range: the edges written, compiled and read back; what is not a scalar value refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar32RangeTest, "System.VerseCodeModel.Char32.Range", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar32RangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const uint32 Edges[] = { 0x0, 0x1, 0x41, 0x7F, 0x80, 0xFF, 0x100, 0xD7FF, 0xE000, 0xFFFD, 0xFFFF, 0x10000, 0x1F600, 0x10FFFF };

	TStringBuilder<4096> Snippet;
	Snippet << TEXT("\n\tchar32_range<public> := class:\n");
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Edges); ++Index)
	{
		Snippet.Appendf(TEXT("\t    C%d<public>:char32 = 0u00078\n"), Index);
	}

	const FVerseCodeModelTestScope Scope(Snippet.ToString());
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char32_range"));
	const TSharedPtr<FVerseCodeModelChar32Value> First = Class.IsValid() ? GetChar32(*Class, TEXT("C0")) : nullptr;
	if (!TestNotNull(TEXT("C0"), First.Get()))
	{
		return false;
	}

	TestFalse(TEXT("A surrogate is refused"), First->SetValue(0xD800).bOk);
	TestFalse(TEXT("The last surrogate is refused"), First->SetValue(0xDFFF).bOk);
	TestFalse(TEXT("Above the last scalar value is refused"), First->SetValue(0x110000).bOk);
	TestEqual(TEXT("And the value is left as it was"), GetCodePoint(First), int64('x'));
	TestFalse(TEXT("Not modified by a refusal"), First->IsModified());

	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Edges); ++Index)
	{
		TestTrue(*FString::Printf(TEXT("0x%X is accepted"), Edges[Index]), GetChar32(*Class, *FString::Printf(TEXT("C%d"), Index))->SetValue(Edges[Index]).bOk);
	}

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("char32_range"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("ASCII in the code-point form: %s"), *Source), Stripped.Contains(TEXT("C2<public>:char32=0u00041")));
	TestTrue(TEXT("The highest scalar value"), Stripped.Contains(TEXT("C13<public>:char32=0u10FFFF")));

	if (!TestTrue(TEXT("Every edge compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Edges); ++Index)
	{
		TestEqual(*FString::Printf(TEXT("0x%X reads back"), Edges[Index]), GetCodePoint(GetChar32(*Class, *FString::Printf(TEXT("C%d"), Index))), static_cast<int64>(Edges[Index]));
	}
	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Edits all the way round, including the elements of a []char32, and the text forms.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelChar32RoundTripTest, "System.VerseCodeModel.Char32.RoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelChar32RoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelCharValueTestsPrivate;

	const FVerseCodeModelTestScope Scope(MakeChar32Snippet());
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("char32_subject"));
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("char32_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	// The compiler's printer spells a code in its own canonical form, so a file printed whole respells `0u0` as
	// `0u00000` in a declaration nobody edited. The same value; written so here to compare the rest as text.
	FString Unedited;
	if (Scope.RegenerateSource(*this, TEXT("char32_subject"), Unedited))
	{
		TestEqual(TEXT("With no edit the source is written back as it was, up to the canonical code"), StripWhitespace(Unedited).Replace(TEXT("=0u0var"), TEXT("=0u00000var")), StripWhitespace(CodeModel.Source().GetSourceText(Class->GetVersePath())).Replace(TEXT("=0u0var"), TEXT("=0u00000var")));
	}

	const TSharedPtr<FVerseCodeModelChar32Value> Accent = GetChar32(*Class, TEXT("Accent"));
	const TSharedPtr<FVerseCodeModelChar32Value> Mutable = GetChar32(*Class, TEXT("Mutable"));
	const TSharedPtr<FVerseCodeModelChar32Value> Missing = GetChar32(*Class, TEXT("Missing"));
	const TSharedPtr<FVerseCodeModelChar32Value> Member = GetHolderChar32(*Class);
	const TSharedPtr<FVerseCodeModelChar32Value> Held = GetOptionChar32(*Class);
	const TSharedPtr<FVerseCodeModelArrayValue> Many = GetArray(*Class, TEXT("Many"));
	if (!Accent || !Mutable || !Missing || !Member || !Held || !Many)
	{
		AddError(TEXT("A field of the snippet is missing or of another kind."));
		return false;
	}

	Accent->SetValue(0x263A);
	Mutable->SetValue(0x10FFFF);
	Missing->SetValue('m');
	Member->SetValue(0xE000);
	Held->SetValue(0x7F);
	GetChar32Element(*Class, TEXT("Many"), 1)->SetValue(0x3B1);
	const TSharedPtr<FVerseCodeModelChar32Value> Added = CastNode<FVerseCodeModelChar32Value>(Many->AddElement().Pin());
	if (TestNotNull(TEXT("A char32 element is added"), Added.Get()))
	{
		TestEqual(TEXT("Starting at zero"), GetCodePoint(Added), int64(0));
		Added->SetValue(0x20AC);
	}

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("char32_subject"), Source))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Source);
	TestTrue(*FString::Printf(TEXT("A quoted character to a code: %s"), *Source), Stripped.Contains(TEXT("Accent<public>:char32=0u0263A")));
	TestTrue(TEXT("The var field"), Stripped.Contains(TEXT("varMutable<public>:char32=0u10FFFF")));
	TestTrue(TEXT("A field with no initializer is given one"), Stripped.Contains(TEXT("Missing<public>:char32=0u0006D")));
	TestTrue(TEXT("The archetype member"), Stripped.Contains(TEXT("Holder<public>:char32_holder=char32_holder{K:=0u0E000}")));
	TestTrue(TEXT("Inside an option"), Stripped.Contains(TEXT("Maybe<public>:?char32=option{0u0007F}")));
	TestTrue(TEXT("The array's elements"), Stripped.Contains(TEXT("Many<public>:[]char32=array{0u1F600,0u003B1,0u020AC}")));
	TestTrue(TEXT("The others are left as written"), Stripped.Contains(TEXT("Smile<public>:char32=0u1F600")) && Stripped.Contains(TEXT("Highest<public>:char32=0u10FFFF")));

	if (!TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		return false;
	}

	TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	TestEqual(TEXT("Accent"), GetCodePoint(GetChar32(*Class, TEXT("Accent"))), int64(0x263A));
	TestEqual(TEXT("Mutable"), GetCodePoint(GetChar32(*Class, TEXT("Mutable"))), int64(0x10FFFF));
	TestEqual(TEXT("Missing"), GetCodePoint(GetChar32(*Class, TEXT("Missing"))), int64('m'));
	TestEqual(TEXT("The member"), GetCodePoint(GetHolderChar32(*Class)), int64(0xE000));
	TestEqual(TEXT("The option's"), GetCodePoint(GetOptionChar32(*Class)), int64(0x7F));
	TestEqual(TEXT("The edited element"), GetCodePoint(GetChar32Element(*Class, TEXT("Many"), 1)), int64(0x3B1));
	TestEqual(TEXT("The added element"), GetCodePoint(GetChar32Element(*Class, TEXT("Many"), 2)), int64(0x20AC));

	// The type's text form, a value built from the type alone, and the value's text import.
	TestEqual(TEXT("char32 displays as char32"), FVerseCodeModelType::Char32().ToDisplayText(), FString(TEXT("char32")));
	const TOptional<FVerseCodeModelType> Parsed = CodeModel.Text().ParseType(TEXT("[]char32"), SubjectPath);
	TestTrue(TEXT("[]char32 parses as an array of char32"), Parsed.IsSet() && *Parsed == FVerseCodeModelType::ArrayOf(FVerseCodeModelType::Char32()) && Parsed->GetKind() == EVerseCodeModelTypeKind::Array);
	const TSharedPtr<FVerseCodeModelChar32Value> Unauthored = CastNode<FVerseCodeModelChar32Value>(CodeModel.MakeUnauthoredValue(FVerseCodeModelType::Char32()));
	TestTrue(TEXT("An unauthored char32 is zero"), Unauthored.IsValid() && Unauthored->GetValue() == 0);

	if (const TSharedPtr<FVerseCodeModelChar32Value> Smile = GetChar32(*Class, TEXT("Smile")))
	{
		TestTrue(TEXT("A quoted character imports"), Smile->ImportVerseText(TEXT("'\u00E9'")).bOk);
		TestEqual(TEXT("As its code point"), GetCodePoint(Smile), int64(0xE9));
		TestTrue(TEXT("The code-point form imports"), Smile->ImportVerseText(TEXT("0u1F642")).bOk);
		TestEqual(TEXT("As its code point"), GetCodePoint(Smile), int64(0x1F642));
		TestFalse(TEXT("An ASCII character is a char, not a char32"), Smile->CanImportVerseText(TEXT("'a'")).bOk);
		TestFalse(TEXT("Nor is a code unit"), Smile->CanImportVerseText(TEXT("0o41")).bOk);
		TestEqual(TEXT("Exported in the code-point form"), Smile->ExportVerseText().Get(FString()), FString(TEXT("0u1F642")));
	}

	// An edit a build of the unsaved sources discards.
	GetChar32(*Class, TEXT("Highest"))->SetValue(0x41);
	if (TestTrue(TEXT("The unchanged sources compile"), Scope.Recompile()))
	{
		TestEqual(TEXT("The build puts the source's value back"), GetCodePoint(GetChar32(*Class, TEXT("Highest"))), int64(0x10FFFF));
	}

	return true;
}
#endif // WITH_AUTOMATION_TESTS
