// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelAccessCheckTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * One member per access level in a class, read from inside it, from a subclass in the same module, from an unrelated
 * class in another module, and from a subclass in that other module: each level is the right answer for a different
 * subset of those four.
 */
const TCHAR* ReadSnippet = TEXT(R"(
	access_owner<public> := module:
	    owner_class<public> := class<concrete>:
	        OpenValue<public>:int = 1
	        ModuleValue<internal>:int = 2
	        OwnValue<private>:int = 3
	        SharedValue<protected>:int = 4
	        OwnerMethod<public>():void = {}

	    owner_derived<public> := class<concrete>(owner_class):
	        DerivedValue<public>:int = 5

	    hidden_class := class<concrete>:
	        Value<public>:int = 6

	access_outsider<public> := module:
	    outsider_class<public> := class<concrete>:
	        Value<public>:int = 7

	    outsider_derived<public> := class<concrete>(access_owner.owner_class):
	        OutsiderValue<public>:int = 8
)");

/** Kept apart from ReadSnippet so that a var access the compiler rejects fails only the test that needs it. */
const TCHAR* WriteSnippet = TEXT(R"(
	write_owner<public> := module:
	    write_class<public> := class<concrete>:
	        var OpenVar<public>:int = 1
	        var<private> GuardedVar<public>:int = 2
	        Constant<public>:int = 3

	write_outsider<public> := module:
	    outsider_class<public> := class<concrete>:
	        Value<public>:int = 4
)");

/** `class<internal>` restricts construction to the module and leaves reading open; see ArchetypeAccessSpecifiers.versetest. */
const TCHAR* ConstructSnippet = TEXT(R"(
	ctor_owner<public> := module:
	    open_class<public> := class<concrete>:
	        Value<public>:int = 1

	    sealed_class<public> := class<internal>:
	        Value<public>:int = 2

	    abstract_class<public> := class<abstract>:
	        Value<public>:int = 3

	    open_interface<public> := interface:
	        Label<public>:string = "unnamed"

	    open_struct<public> := struct:
	        Value:int = 4

	ctor_outsider<public> := module:
	    outsider_class<public> := class<concrete>:
	        Value<public>:int = 5
)");

enum class EAccessQuery : uint8
{
	Read,
	Write,
	Construct
};

void TestAccess(FAutomationTestBase& Test, const FTestScope& Scope, EAccessQuery Query, const TCHAR* Context, const TCHAR* Target, bool bExpected)
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath ContextPath = FTestScope::MakeTestVersePath(Context);
	const UE::Core::FVersePath TargetPath = FTestScope::MakeTestVersePath(Target);

	bool bActual = false;
	const TCHAR* QueryName = TEXT("");
	switch (Query)
	{
	case EAccessQuery::Read:
		bActual = CodeModel.Validation().CanRead(ContextPath, TargetPath).bAllowed;
		QueryName = TEXT("CanRead");
		break;
	case EAccessQuery::Write:
		bActual = CodeModel.Validation().CanWrite(ContextPath, TargetPath).bAllowed;
		QueryName = TEXT("CanWrite");
		break;
	case EAccessQuery::Construct:
		bActual = CodeModel.Validation().CanConstruct(ContextPath, TargetPath).bAllowed;
		QueryName = TEXT("CanConstruct");
		break;
	}

	Test.TestEqual(*FString::Printf(TEXT("%s('%s', '%s')"), QueryName, Context, Target), bActual, bExpected);
}

} // namespace VerseCodeModelAccessCheckTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckReadTest, "System.VerseCodeModel.AccessCheck.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckReadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(ReadSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	constexpr EAccessQuery Read = EAccessQuery::Read;

	// Inside the class, everything.
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class"), TEXT("access_owner/owner_class/OpenValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class"), TEXT("access_owner/owner_class/ModuleValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class"), TEXT("access_owner/owner_class/OwnValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class"), TEXT("access_owner/owner_class/SharedValue"), true);

	// A subclass in the same module: not private.
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_derived"), TEXT("access_owner/owner_class/ModuleValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_derived"), TEXT("access_owner/owner_class/OwnValue"), false);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_derived"), TEXT("access_owner/owner_class/SharedValue"), true);

	// An unrelated class in another module: public only.
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/OpenValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/ModuleValue"), false);
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/OwnValue"), false);
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/SharedValue"), false);

	// A subclass in another module: protected, but not internal.
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_derived"), TEXT("access_owner/owner_class/SharedValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_outsider/outsider_derived"), TEXT("access_owner/owner_class/ModuleValue"), false);

	// A class with no specifier is internal to its module.
	TestAccess(*this, Scope, Read, TEXT("access_owner"), TEXT("access_owner/hidden_class"), true);
	TestAccess(*this, Scope, Read, TEXT("access_outsider"), TEXT("access_owner/hidden_class"), false);

	// A function is its own context; a data member is checked from the class that declares it.
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class/OwnerMethod"), TEXT("access_owner/owner_class/OwnValue"), true);
	TestAccess(*this, Scope, Read, TEXT("access_owner/owner_class/OpenValue"), TEXT("access_owner/owner_class/OwnValue"), true);

	// A target the program does not have is not refused: it is allowed without a verdict, for the next build to judge.
	const FVerseCodeModelAccessCheck Missing = Scope.GetCodeModel().Validation().CanRead(
		FTestScope::MakeTestVersePath(TEXT("access_owner/owner_class")), FTestScope::MakeTestVersePath(TEXT("access_owner/owner_class/DoesNotExist")));
	TestTrue(TEXT("A missing target is allowed"), Missing.bAllowed);
	TestTrue(TEXT("A missing target is unverified"), Missing.bUnverified);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckWriteTest, "System.VerseCodeModel.AccessCheck.Write", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckWriteTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(WriteSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	constexpr EAccessQuery Write = EAccessQuery::Write;

	TestAccess(*this, Scope, Write, TEXT("write_outsider/outsider_class"), TEXT("write_owner/write_class/OpenVar"), true);

	// Readable from anywhere, assignable only from inside the class.
	TestAccess(*this, Scope, EAccessQuery::Read, TEXT("write_outsider/outsider_class"), TEXT("write_owner/write_class/GuardedVar"), true);
	TestAccess(*this, Scope, Write, TEXT("write_outsider/outsider_class"), TEXT("write_owner/write_class/GuardedVar"), false);
	TestAccess(*this, Scope, Write, TEXT("write_owner/write_class"), TEXT("write_owner/write_class/GuardedVar"), true);

	TestAccess(*this, Scope, Write, TEXT("write_owner/write_class"), TEXT("write_owner/write_class/Constant"), false);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckConstructTest, "System.VerseCodeModel.AccessCheck.Construct", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckConstructTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(ConstructSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	constexpr EAccessQuery Construct = EAccessQuery::Construct;

	TestAccess(*this, Scope, Construct, TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/open_class"), true);
	TestAccess(*this, Scope, Construct, TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/open_struct"), true);

	// Readable from anywhere, constructible only inside its module.
	TestAccess(*this, Scope, EAccessQuery::Read, TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/sealed_class"), true);
	TestAccess(*this, Scope, Construct, TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/sealed_class"), false);
	TestAccess(*this, Scope, Construct, TEXT("ctor_owner"), TEXT("ctor_owner/sealed_class"), true);

	TestAccess(*this, Scope, Construct, TEXT("ctor_owner"), TEXT("ctor_owner/abstract_class"), false);
	TestAccess(*this, Scope, Construct, TEXT("ctor_owner"), TEXT("ctor_owner/open_interface"), false);
	TestAccess(*this, Scope, Construct, TEXT("ctor_owner"), TEXT("ctor_owner/open_class/Value"), false);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckInheritTest, "System.VerseCodeModel.AccessCheck.Inherit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckInheritTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(ConstructSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	auto CanInherit = [&CodeModel](const TCHAR* Context, const TCHAR* Target)
	{
		return CodeModel.Validation().CanInherit(FTestScope::MakeTestVersePath(Context), FTestScope::MakeTestVersePath(Target)).bAllowed;
	};

	TestTrue(TEXT("An open class can be inherited from another module"), CanInherit(TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/open_class")));

	// Unlike construction, inheriting from an abstract class or an interface is the point of them.
	TestTrue(TEXT("An abstract class can be inherited"), CanInherit(TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/abstract_class")));
	TestTrue(TEXT("An interface can be inherited"), CanInherit(TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/open_interface")));

	// The compiler applies the constructor access to subclassing too.
	TestFalse(TEXT("class<internal> cannot be inherited from another module"), CanInherit(TEXT("ctor_outsider/outsider_class"), TEXT("ctor_owner/sealed_class")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckReasonsTest, "System.VerseCodeModel.AccessCheck.Reasons", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckReasonsTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(ConstructSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath Outsider = FTestScope::MakeTestVersePath(TEXT("ctor_outsider/outsider_class"));

	const FVerseCodeModelAccessCheck Allowed = CodeModel.Validation().CanConstruct(Outsider, FTestScope::MakeTestVersePath(TEXT("ctor_owner/open_class")));
	TestTrue(TEXT("Allowed"), Allowed.bAllowed);
	TestTrue(TEXT("An allowed check has no reason"), Allowed.Reason.IsEmpty());

	// The compiler's own description of who may construct it.
	const FVerseCodeModelAccessCheck Sealed = CodeModel.Validation().CanConstruct(Outsider, FTestScope::MakeTestVersePath(TEXT("ctor_owner/sealed_class")));
	TestFalse(TEXT("class<internal> refused"), Sealed.bAllowed);
	TestTrue(*FString::Printf(TEXT("Constructor reason '%s' names the owning module"), *Sealed.Reason),
		Sealed.Reason.Contains(TEXT("can be constructed from subpaths of")) && Sealed.Reason.Contains(TEXT("ctor_owner")));

	const FVerseCodeModelAccessCheck Abstract = CodeModel.Validation().CanConstruct(Outsider, FTestScope::MakeTestVersePath(TEXT("ctor_owner/abstract_class")));
	TestTrue(*FString::Printf(TEXT("Abstract reason '%s'"), *Abstract.Reason), Abstract.Reason.Contains(TEXT("abstract")));

	// A context the program does not have yet is checked from its nearest enclosing definition that it does.
	const FVerseCodeModelAccessCheck Unbuilt = CodeModel.Validation().CanRead(
		FTestScope::MakeTestVersePath(TEXT("ctor_outsider/not_built_class")), FTestScope::MakeTestVersePath(TEXT("ctor_owner/open_class")));
	TestTrue(TEXT("An unbuilt context is checked from its module"), Unbuilt.bAllowed);
	const FVerseCodeModelAccessCheck UnbuiltSealed = CodeModel.Validation().CanConstruct(
		FTestScope::MakeTestVersePath(TEXT("ctor_outsider/not_built_class")), FTestScope::MakeTestVersePath(TEXT("ctor_owner/sealed_class")));
	TestFalse(TEXT("The module's refusals hold for the unbuilt context"), UnbuiltSealed.bAllowed);

	// Only a context nothing encloses is refused outright.
	const FVerseCodeModelAccessCheck Foreign = CodeModel.Validation().CanRead(
		MakeVersePath(TEXT("/vcm_nowhere/no_class")), FTestScope::MakeTestVersePath(TEXT("ctor_owner/open_class")));
	TestFalse(TEXT("A context nothing encloses is refused"), Foreign.bAllowed);
	TestTrue(*FString::Printf(TEXT("Foreign reason '%s' asks for a build"), *Foreign.Reason), Foreign.Reason.Contains(TEXT("save and build")));

	// A target the program does not have yet is allowed without a verdict, for the next build to judge.
	const FVerseCodeModelAccessCheck Unverified = CodeModel.Validation().CanConstruct(Outsider, FTestScope::MakeTestVersePath(TEXT("ctor_owner/not_built_class")));
	TestTrue(TEXT("An unbuilt target is allowed"), Unverified.bAllowed);
	TestTrue(TEXT("An unbuilt target is unverified"), Unverified.bUnverified);
	TestTrue(*FString::Printf(TEXT("Unverified reason '%s' defers to the build"), *Unverified.Reason), Unverified.Reason.Contains(TEXT("next build")));
	TestFalse(TEXT("A verdict is never unverified"), Allowed.bUnverified || Sealed.bUnverified || Foreign.bUnverified);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckFailedBuildTest, "System.VerseCodeModel.AccessCheck.RefusedAfterFailedBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckFailedBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAccessCheckTestsPrivate;

	const FTestScope Scope(ReadSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	TestAccess(*this, Scope, EAccessQuery::Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/OpenValue"), true);

	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}
	TestAccess(*this, Scope, EAccessQuery::Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/OpenValue"), false);

	if (!TestTrue(TEXT("The fixed snippet compiled"), Scope.Recompile()))
	{
		return false;
	}
	TestAccess(*this, Scope, EAccessQuery::Read, TEXT("access_outsider/outsider_class"), TEXT("access_owner/owner_class/OpenValue"), true);

	return true;
}

namespace UE::VerseCodeModel::Tests::OverrideCheck
{
	/** A base with a member at each level, an implementor in its module, and one in another module. */
	static const TCHAR* Snippet = TEXT(
		"oc_home := module:\n"
		"    oc_base<public> := class:\n"
		"        Open<public>:int = 1\n"
		"        Guarded<protected>:int = 2\n"
		"        Hidden<private>:int = 3\n"
		"        Local<internal>:int = 4\n"
		"    oc_near<public> := class(oc_base):\n"
		"        Own<public>:int = 5\n"
		"oc_away := module:\n"
		"    oc_far<public> := class(oc_home.oc_base):\n"
		"        Own<public>:int = 6\n");

	/** The same snippet with one override declared in Implementor, as `Member<override>:int = 9`. */
	static FString WithOverride(const TCHAR* Implementor, const TCHAR* Member)
	{
		FString Text = Snippet;
		const FString Own = FCString::Strcmp(Implementor, TEXT("oc_near")) == 0 ? TEXT("        Own<public>:int = 5\n") : TEXT("        Own<public>:int = 6\n");
		const FString Indent = FCString::Strcmp(Implementor, TEXT("oc_near")) == 0 ? TEXT("        ") : TEXT("        ");
		return Text.Replace(*Own, *(Own + Indent + FString::Printf(TEXT("%s<override>:int = 9\n"), Member)));
	}
}

// Whether a class may override a member it inherits, compared with what the compiler accepts for each level.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAccessCheckOverrideTest, "System.VerseCodeModel.AccessCheck.Override", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAccessCheckOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(OverrideCheck::Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	for (const TCHAR* Implementor : { TEXT("oc_near"), TEXT("oc_far") })
	{
		const UE::Core::FVersePath ImplementorPath = FVerseCodeModelTestScope::MakeTestVersePath(FCString::Strcmp(Implementor, TEXT("oc_near")) == 0 ? TEXT("oc_home/oc_near") : TEXT("oc_away/oc_far"));
		for (const TCHAR* Member : { TEXT("Open"), TEXT("Guarded"), TEXT("Hidden"), TEXT("Local") })
		{
			const bool bCompiles = FVerseCodeModelTestScope(OverrideCheck::WithOverride(Implementor, Member)).IsValid();
			const FVerseCodeModelAccessCheck Check = CodeModel.Validation().CanOverride(ImplementorPath, FVerseCodeModelTestScope::MakeTestVersePath(FString::Printf(TEXT("oc_home/oc_base/%s"), Member)));
			TestEqual(*FString::Printf(TEXT("%s overriding %s: as the compiler (%s)"), Implementor, Member, *Check.Reason), Check.bAllowed, bCompiles);
			TestTrue(*FString::Printf(TEXT("%s overriding %s: a refusal says why"), Implementor, Member), Check.bAllowed || !Check.Reason.IsEmpty());
		}
	}

	// What the program cannot answer: a member it does not have is allowed without a verdict, and a context it does not
	// have is answered from the definition enclosing it.
	const FVerseCodeModelAccessCheck Missing = CodeModel.Validation().CanOverride(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_near")), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_base/Missing")));
	TestTrue(TEXT("A member the program does not have: allowed, unverified"), Missing.bAllowed && Missing.bUnverified);
	TestFalse(TEXT("A context the program does not have, in the base's module: refused the private member"),
		CodeModel.Validation().CanOverride(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_missing")), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_base/Hidden"))).bAllowed);
	TestTrue(TEXT("And allowed the public one"),
		CodeModel.Validation().CanOverride(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_missing")), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_base/Open"))).bAllowed);
	// Asked in the model's terms: a renamed implementor is asked about at its new path.
	const UE::Core::FVersePath Renamed = CodeModel.RenameClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_away/oc_far")), TEXT("oc_farther"));
	if (TestTrue(TEXT("The far implementor is renamed"), Renamed.IsValid()))
	{
		TestFalse(TEXT("At its new path, still refused the private member"), CodeModel.Validation().CanOverride(Renamed, FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_base/Hidden"))).bAllowed);
		TestTrue(TEXT("At its new path, still allowed the protected member"), CodeModel.Validation().CanOverride(Renamed, FVerseCodeModelTestScope::MakeTestVersePath(TEXT("oc_home/oc_base/Guarded"))).bAllowed);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
