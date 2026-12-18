// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/VerseCodeModelTestDescription.h"

#if WITH_AUTOMATION_TESTS

#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelEffect.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

static const TCHAR* LexToString(EVerseCodeModelClassKind Kind)
{
	switch (Kind)
	{
	case EVerseCodeModelClassKind::Class:
		return TEXT("class");
	case EVerseCodeModelClassKind::Interface:
		return TEXT("interface");
	case EVerseCodeModelClassKind::Struct:
		return TEXT("struct");
	}

	checkf(false, TEXT("Unhandled class kind %d"), static_cast<int32>(Kind));
	return TEXT("");
}

static const TCHAR* LexToString(EVerseCodeModelMemberOrigin Origin)
{
	switch (Origin)
	{
	case EVerseCodeModelMemberOrigin::Declared:
		return TEXT("declared");
	case EVerseCodeModelMemberOrigin::Override:
		return TEXT("override");
	}

	checkf(false, TEXT("Unhandled member origin %d"), static_cast<int32>(Origin));
	return TEXT("");
}

static const TCHAR* LexToString(EVerseCodeModelFieldStorage Storage)
{
	switch (Storage)
	{
	case EVerseCodeModelFieldStorage::Value:
		return TEXT("value");
	case EVerseCodeModelFieldStorage::Var:
		return TEXT("var");
	}

	checkf(false, TEXT("Unhandled field storage %d"), static_cast<int32>(Storage));
	return TEXT("");
}

static const TCHAR* LexToString(EVerseCodeModelFieldInitializer Initializer)
{
	switch (Initializer)
	{
	case EVerseCodeModelFieldInitializer::Declared:
		return TEXT("declared");
	case EVerseCodeModelFieldInitializer::Missing:
		return TEXT("missing");
	}

	checkf(false, TEXT("Unhandled field initializer %d"), static_cast<int32>(Initializer));
	return TEXT("");
}

static const TCHAR* LexToString(EVerseCodeModelFunctionImplementation Implementation)
{
	switch (Implementation)
	{
	case EVerseCodeModelFunctionImplementation::Declared:
		return TEXT("declared");
	case EVerseCodeModelFunctionImplementation::Missing:
		return TEXT("missing");
	case EVerseCodeModelFunctionImplementation::Native:
		return TEXT("native");
	}

	checkf(false, TEXT("Unhandled function implementation %d"), static_cast<int32>(Implementation));
	return TEXT("");
}

// Whether the level is written is part of it: the save writes an explicit `<internal>`, a build reads it back as written.
static FString DescribeAccess(const FVerseCodeModelAccess& Access)
{
	return FString::Printf(TEXT("%s%s"), *Access.ToText(), Access.IsExplicit() ? TEXT("") : TEXT(" (implied)"));
}

static void DescribeValue(const FVerseCodeModelValue& Value, const FString& Indent, TArray<FString>& OutLines)
{
	const FVerseCodeModelCompositeValue* Composite = CastNode<FVerseCodeModelCompositeValue>(&Value);
	if (Composite == nullptr)
	{
		OutLines.Add(FString::Printf(TEXT("%s%s:%s = %s"), *Indent, ::LexToString(Value.GetNodeKind()), *Value.GetDeclaredType().ToDisplayText(), *Value.ToDisplayString()));
		return;
	}

	OutLines.Add(FString::Printf(TEXT("%s%s:%s"), *Indent, ::LexToString(Value.GetNodeKind()), *Value.GetDeclaredType().ToDisplayText()));
	for (int32 Index = 0; Index < Composite->GetElementNum(); ++Index)
	{
		OutLines.Add(FString::Printf(TEXT("%s  [%s]"), *Indent, *Composite->GetElementName(Index).ToString()));
		if (const TSharedPtr<const FVerseCodeModelValue> Element = Composite->GetElementValue(Index).Pin())
		{
			DescribeValue(*Element, Indent + TEXT("    "), OutLines);
		}
	}
}

/**
 * @param bWithClass	False for a member's: FVerseCodeModelMember::AddAttribute leaves the class empty until a build reads
 *						it back, a gap of its own that would hide everything else a description compares.
 */
static void DescribeAttributes(const TArray<FVerseCodeModelAttribute>& Attributes, const FString& Indent, bool bWithClass, TArray<FString>& OutLines)
{
	for (const FVerseCodeModelAttribute& Attribute : Attributes)
	{
		OutLines.Add(FString::Printf(TEXT("%s@%s class=%s argument=%s"), *Indent, *Attribute.VersePath.ToString(),
			bWithClass ? *Attribute.ClassVersePath.ToString() : TEXT("-"),
			Attribute.Argument.IsSet() ? *Attribute.Argument.GetValue() : TEXT("none")));
		if (Attribute.Value.IsValid())
		{
			DescribeValue(*Attribute.Value, Indent + TEXT("    "), OutLines);
		}
	}
}

FString DescribeClass(const FVerseCodeModelClass& Class)
{
	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("%s %s access=%s constructor=%s"), LexToString(Class.GetClassKind()), *Class.GetVersePath().ToString(),
		*DescribeAccess(Class.GetAccess()), *DescribeAccess(Class.GetConstructorAccess())));

	TArray<FString> Specifiers;
	for (const EVerseCodeModelClassSpecifier Specifier : Class.GetSpecifiers())
	{
		Specifiers.Add(::LexToString(Specifier));
	}
	Specifiers.Sort();
	Lines.Add(FString::Printf(TEXT("specifiers: %s"), *FString::Join(Specifiers, TEXT(", "))));
	Lines.Add(FString::Printf(TEXT("effects: %s"), *Class.GetEffects().ToText()));

	for (const FVerseCodeModelSupertype& Supertype : Class.GetSupertypes())
	{
		if (!Supertype.IsRemoved())
		{
			Lines.Add(FString::Printf(TEXT("supertype %s"), *Supertype.GetVersePath().ToString()));
		}
	}

	DescribeAttributes(Class.GetAttributes(), FString(), /*bWithClass*/ true, Lines);

	for (const TSharedRef<const FVerseCodeModelField>& Field : Class.GetFields())
	{
		if (Field->IsDeclarationRemoved())
		{
			continue;
		}

		// A var that states no level is set by whoever reads it, whatever level it then holds.
		const FString VarAccess = Field->GetVarAccess().IsExplicit() ? Field->GetVarAccess().ToText() : FString(TEXT("none"));
		Lines.Add(FString::Printf(TEXT("field %s %s access=%s storage=%s var-access=%s type=%s initializer=%s"), *Field->GetName().ToString(), LexToString(Field->GetOrigin()),
			*DescribeAccess(Field->GetAccess()), LexToString(Field->GetStorage()), *VarAccess, *Field->GetType().ToDisplayText(), LexToString(Field->GetInitializer())));
		DescribeAttributes(Field->GetAttributes(), TEXT("    "), /*bWithClass*/ false, Lines);
		if (const TSharedPtr<const FVerseCodeModelValue> Value = Field->GetValue().Pin())
		{
			DescribeValue(*Value, TEXT("    "), Lines);
		}
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.GetFunctions())
	{
		if (Function->IsDeclarationRemoved())
		{
			continue;
		}

		Lines.Add(FString::Printf(TEXT("function %s %s access=%s returns=%s implementation=%s specifiers=%s"), *Function->GetName().ToString(),
			LexToString(Function->GetOrigin()), *DescribeAccess(Function->GetAccess()), *Function->GetReturnTypeText(), LexToString(Function->GetImplementation()),
			*FString::Join(Function->GetCallSpecifiers(), TEXT(","))));
		for (const FVerseCodeModelFunctionParameter& Parameter : Function->GetParameters())
		{
			Lines.Add(FString::Printf(TEXT("    parameter %s:%s"), *Parameter.Name, *Parameter.Type.ToDisplayText()));
		}
		DescribeAttributes(Function->GetAttributes(), TEXT("    "), /*bWithClass*/ false, Lines);
		Lines.Add(FString::Printf(TEXT("    body %s"), *StripWhitespace(Function->GetBodyText())));
	}

	for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class.GetBlockClauses())
	{
		Lines.Add(FString::Printf(TEXT("block %s"), *StripWhitespace(BlockClause->GetBodyText())));
	}

	return FString::Join(Lines, TEXT("\n"));
}

FString JoinSortedVersePaths(TArray<UE::Core::FVersePath> VersePaths)
{
	TArray<FString> Texts;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		Texts.Add(VersePath.ToString());
	}
	Texts.Sort();

	return FString::Join(Texts, TEXT(", "));
}

FString FindDescriptionDifference(const FString& What, const FString& Expected, const FString& Actual)
{
	if (Expected == Actual)
	{
		return FString();
	}

	TArray<FString> ExpectedLines;
	TArray<FString> ActualLines;
	Expected.ParseIntoArrayLines(ExpectedLines, /*bCullEmpty*/ false);
	Actual.ParseIntoArrayLines(ActualLines, /*bCullEmpty*/ false);
	const int32 LineNum = FMath::Max(ExpectedLines.Num(), ActualLines.Num());
	for (int32 Index = 0; Index < LineNum; ++Index)
	{
		const FString ExpectedLine = ExpectedLines.IsValidIndex(Index) ? ExpectedLines[Index] : FString(TEXT("<none>"));
		const FString ActualLine = ActualLines.IsValidIndex(Index) ? ActualLines[Index] : FString(TEXT("<none>"));
		if (ExpectedLine != ActualLine)
		{
			return FString::Printf(TEXT("%s: line %d differs.\n  expected: %s\n  actual:   %s\nExpected:\n%s\nActual:\n%s"),
				*What, Index + 1, *ExpectedLine, *ActualLine, *Expected, *Actual);
		}
	}

	// The same lines, apart from how they end.
	return FString();
}

bool TestSameDescription(FAutomationTestBase& Test, const FString& What, const FString& Expected, const FString& Actual)
{
	const FString Difference = FindDescriptionDifference(What, Expected, Actual);
	if (Difference.IsEmpty())
	{
		return true;
	}

	Test.AddError(Difference);
	return false;
}

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
