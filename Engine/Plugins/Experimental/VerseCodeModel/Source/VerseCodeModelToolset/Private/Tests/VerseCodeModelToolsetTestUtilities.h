// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Defines WITH_AUTOMATION_TESTS, so it has to come before the guard rather than inside it.
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Char.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

// What the toolset's test files share. The first test file keeps helpers of its own, in another namespace, so that a
// unity build merging it with these sees no redefinition.
namespace UE::VerseCodeModel::Toolset::TestUtilities
{

/**
 * The errors the tools raise during Call, one per line; empty when none. RaiseScriptError reports nothing outside a
 * script frame, which a call through Python or an agent always runs in and a direct C++ call does not.
 */
inline FString CaptureRaisedErrors(TFunction<void()>&& Call)
{
	FScopedScriptExceptionCapture Capture;
	FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
	return Capture.GetCapturedMessage();
}

/** A refusal inside CaptureRaisedErrors is also logged as a LogScript warning naming the capture scope, which the test checks the text of instead. */
inline void IgnoreCapturedScriptErrors(FAutomationTestBase& Test)
{
	Test.AddExpectedMessagePlain(TEXT("ScriptExceptionCaptureScope"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
}

inline FString RemoveWhitespace(const FString& Text)
{
	FString Result;
	Result.Reserve(Text.Len());
	for (const TCHAR Char : Text)
	{
		if (!FChar::IsWhitespace(Char))
		{
			Result.AppendChar(Char);
		}
	}
	return Result;
}

/**
 * A snippet compiled into a code model of its own, which every tool works on, recording its edits through the scope's
 * transactions, until this goes. A test over the editor's model needs none.
 */
class FToolsetTestScope
{
public:
	/**
	 * @param InRoot			Epic for what only Epic code may do, such as subclassing `attribute`.
	 * @param NativeVersePaths	Native definitions the snippet reaches without spelling their path: see FVerseCodeModelTestScope.
	 */
	explicit FToolsetTestScope(
		const FString& SnippetText,
		UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot InRoot = UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User,
		const TArray<FString>& NativeVersePaths = TArray<FString>())
		: Scope(SnippetText, TArray<FString>(), InRoot, EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets, NativeVersePaths)
		, Root(InRoot)
	{
		if (Scope.IsValid())
		{
			ToolsTarget = MakeUnique<FScopedVerseCodeModelToolsTarget>(
				FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get()));
		}
	}

	UE_NONCOPYABLE(FToolsetTestScope);

	/** Fails the test when the snippet did not compile. */
	bool ReportCompiled(FAutomationTestBase& Test) const
	{
		return Scope.ReportCompiled(Test);
	}

	/** The Verse path of a definition of the snippet, as the tools take it: "a_class" or "a_class/AField". */
	FString Path(const FString& RelativePath) const
	{
		return UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(RelativePath, Root).ToString();
	}

	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope& GetScope() const
	{
		return Scope;
	}

	FVerseCodeModel& GetMutableCodeModel() const
	{
		return Scope.GetMutableCodeModel();
	}

	/** What a save of ClassName would write, then whether that text compiles, as a build of the save does. */
	bool RegenerateAndRecompile(FAutomationTestBase& Test, const FString& ClassName, FString& OutSourceText) const
	{
		if (!Scope.RegenerateSource(Test, ClassName, OutSourceText))
		{
			return false;
		}
		if (!Scope.RecompileWithTexts(OutSourceText))
		{
			Test.AddError(FString::Printf(TEXT("The regenerated source of %s does not compile:\n%s"), *ClassName, *OutSourceText));
			return false;
		}
		return true;
	}

private:
	UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope;

	UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot Root;

	TUniquePtr<FScopedVerseCodeModelToolsTarget> ToolsTarget;
};

} // namespace UE::VerseCodeModel::Toolset::TestUtilities

#endif // WITH_AUTOMATION_TESTS
