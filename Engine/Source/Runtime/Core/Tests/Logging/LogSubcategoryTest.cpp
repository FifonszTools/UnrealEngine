// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Logging/LogSubcategory.h"

#if WITH_TESTS && !NO_LOGGING
#include "Concepts/DerivedFrom.h"
#include "CoreGlobals.h"
#include "Logging/LogSuppressionInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreMisc.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/StringOutputDevice.h"
#include "Tests/TestHarnessAdapter.h"
#include "Tests/WarnFilterScope.h"
#include "UObject/NameTypes.h"

namespace UE::Logging::SubcategoryTests
{

DECLARE_LOG_CATEGORY_EXTERN(LogSubcategoryTest, Log, All);
DEFINE_LOG_CATEGORY(LogSubcategoryTest);
DECLARE_LOG_SUBCATEGORY_EXTERN(LogSubcategoryTest, Child, Warning, All);
DEFINE_LOG_SUBCATEGORY(LogSubcategoryTest, Child);
// The parent compiles in everything, so the child keeps its own verbosities.
static_assert(UE::CDerivedFrom<decltype(LogSubcategoryTestChild),
	FLogCategory<ELogVerbosity::Warning, ELogVerbosity::All>>);

// The parent compiles in up to Log, so the child's VeryVerbose default and All cap both become Log.
DECLARE_LOG_CATEGORY_EXTERN(LogSubcategoryTestCapped, Log, Log);
DEFINE_LOG_CATEGORY(LogSubcategoryTestCapped);
DECLARE_LOG_SUBCATEGORY_EXTERN(LogSubcategoryTestCapped, Child, VeryVerbose, All);
DEFINE_LOG_SUBCATEGORY(LogSubcategoryTestCapped, Child);
static_assert(UE::CDerivedFrom<decltype(LogSubcategoryTestCappedChild),
	FLogCategory<ELogVerbosity::Log, ELogVerbosity::Log>>);

// Compiles at namespace scope. StaticSubcategories covers a function body.
DEFINE_LOG_CATEGORY_STATIC(LogSubcategoryTestStatic, Log, All);
DEFINE_LOG_SUBCATEGORY_STATIC(LogSubcategoryTestStatic, A, Warning, All);

// A keyword in another case matches, and a name of the same length that differs only in its last letter does not.
// The TCHAR form is the one the runtime name check uses.
static_assert(UE::Logging::Private::IsLogCommandKeyword(ANSITEXTVIEW("LIST")));
static_assert(UE::Logging::Private::IsLogCommandKeyword(TEXTVIEW("LiSt")));
static_assert(!UE::Logging::Private::IsLogCommandKeyword(ANSITEXTVIEW("Lisp")));

// These fail to compile, so they are not tests:
// a macro-declared category named like a Log command keyword,
// a subcategory with an empty subcategory name or a qualified parent,
// and a subcategory whose parent is a subcategory or a category constructed by hand.

void ExecLog(const TCHAR* Command)
{
	FStringOutputDevice Output;
	FSelfRegisteringExec::StaticExec(nullptr, Command, Output);
}

// The low level test runner initializes log suppression only with --log or --debug,
// and until then Log commands do not reach the categories that registered.
void InitLogSuppression()
{
	UE_CALL_ONCE([]()
		{
			FLogSuppressionInterface::Get().ProcessConfigAndCommandLine();
		});
}

#if !UE_BUILD_SHIPPING
// Kept first in the file, so that in a declaration-order run without --log, InitLogSuppression below is the first initialization.
// Only that run covers the deferred warning path.
TEST_CASE_NAMED(FLogSubcategoryNameWarningTest, "Core::Logging::Subcategories::NameWarnings", "[Core]")
{
	// When InitLogSuppression below is the first initialization,
	// the warnings for the names constructed before it are logged there.
	// Otherwise, each is logged when its category is constructed. Either way each name warns once.
	const FExpectedLogScope Banned(LogHAL, ELogVerbosity::Warning,
		TEXT("Log category 'LogSubcategoryTest.Bad' has a dotted name"));
	const FExpectedLogScope BannedAnyWarning(LogHAL, ELogVerbosity::Warning,
		TEXT("Log category 'LogSubcategoryTest.Bad'"));
	const FExpectedLogScope Keyword(LogHAL, ELogVerbosity::Warning, TEXT("Log category 'lIsT' has a name that"));
	const FExpectedLogScope NearKeyword(LogHAL, ELogVerbosity::Warning, TEXT("Log category 'Logs'"),
		FExpectedLogCount::Never());
	const FExpectedLogScope Dotted(LogHAL, ELogVerbosity::Warning, TEXT("Log category 'LogSubcategoryTest.InTest'"),
		FExpectedLogCount::Never());
	{
		const FLogCategory<ELogVerbosity::Log, ELogVerbosity::All> BannedCategory(TEXT("LogSubcategoryTest.Bad"));
		const FLogCategory<ELogVerbosity::Log, ELogVerbosity::All> KeywordCategory(TEXT("lIsT"));
		const FLogCategory<ELogVerbosity::Log, ELogVerbosity::All> NearKeywordCategory(TEXT("Logs"));
		DEFINE_LOG_SUBCATEGORY_STATIC(LogSubcategoryTest, InTest, Log, All);
		InitLogSuppression();
	}

	CHECK_MESSAGE(*Banned.Describe(), Banned.HasExpectedCount());
	CHECK_MESSAGE(*BannedAnyWarning.Describe(), BannedAnyWarning.HasExpectedCount());
	CHECK_MESSAGE(*Keyword.Describe(), Keyword.HasExpectedCount());
	CHECK_MESSAGE(*NearKeyword.Describe(), NearKeyword.HasExpectedCount());
	CHECK_MESSAGE(*Dotted.Describe(), Dotted.HasExpectedCount());
}
#endif // !UE_BUILD_SHIPPING

TEST_CASE_NAMED(FLogSubcategoryRegistrationTest, "Core::Logging::Subcategories::Registration", "[Core]")
{
	InitLogSuppression();

	// Registered under the dotted name, which an exact-name Log command reaches without changing the parent.
	const FLogSuppressionInterface& Suppression = FLogSuppressionInterface::Get();
	CHECK(Suppression.FindCategory(FName(TEXT("LogSubcategoryTest.Child"))) == &LogSubcategoryTestChild);

	const ELogVerbosity::Type ParentVerbosity = LogSubcategoryTest.GetVerbosity();
	const ELogVerbosity::Type ChildVerbosity = LogSubcategoryTestChild.GetVerbosity();
	ExecLog(TEXT("Log LogSubcategoryTest.Child Verbose"));
	CHECK(LogSubcategoryTestChild.GetVerbosity() == ELogVerbosity::Verbose);
	CHECK(LogSubcategoryTest.GetVerbosity() == ParentVerbosity);

	ExecLog(TEXT("Log LogSubcategoryTest.Child default"));

	// The reverse holds too: a command on the parent leaves the child alone.
	ExecLog(TEXT("Log LogSubcategoryTest Verbose"));
	CHECK(LogSubcategoryTest.GetVerbosity() == ELogVerbosity::Verbose);
	CHECK(LogSubcategoryTestChild.GetVerbosity() == ChildVerbosity);

	ExecLog(TEXT("Log LogSubcategoryTest default"));
}

// ProcessConfigAndCommandLine reads -LogCmds only outside Shipping.
#if !UE_BUILD_SHIPPING
TEST_CASE_NAMED(FLogSubcategoryBootTest, "Core::Logging::Subcategories::BootSetting", "[Core]")
{
	// Stored at boot, before the subcategory below registers, under its exact dotted name.
	// Only a later Global boot setting removes it, so it otherwise stays for the rest of the process.
	// This also resets each registered category that has a boot setting, or every category when one sets Global.
	const ELogVerbosity::Type ParentVerbosity = LogSubcategoryTest.GetVerbosity();
	const FString SavedCommandLine(FCommandLine::Get());
	FCommandLine::Append(TEXT(" -LogCmds=\"LogSubcategoryTest.Boot Verbose\""));
	FLogSuppressionInterface::Get().ProcessConfigAndCommandLine();

	// Not an exact restore: Set also overwrites the GetForLogging copy, which has no setter of its own.
	// Only startup logging and analytics read that copy, so the test leaves nothing that matters.
	FCommandLine::Set(*SavedCommandLine);

	DEFINE_LOG_SUBCATEGORY_STATIC(LogSubcategoryTest, Boot, Warning, All);
	CHECK(LogSubcategoryTestBoot.GetVerbosity() == ELogVerbosity::Verbose);
	CHECK(LogSubcategoryTest.GetVerbosity() == ParentVerbosity);
}
#endif // !UE_BUILD_SHIPPING

TEST_CASE_NAMED(FLogSubcategoryStaticTest, "Core::Logging::Subcategories::StaticSubcategories", "[Core]")
{
	// In a function body, of a parent defined in the same body and of a file-scope static parent.
	DEFINE_LOG_CATEGORY_STATIC(LogSubcategoryTestFn, Log, All);
	DEFINE_LOG_SUBCATEGORY_STATIC(LogSubcategoryTestFn, Child, Warning, All);
	DEFINE_LOG_SUBCATEGORY_STATIC(LogSubcategoryTestStatic, InFn, Warning, All);
}

} // UE::Logging::SubcategoryTests

#endif // WITH_TESTS && !NO_LOGGING
