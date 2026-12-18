// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelMember.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelClassAccessTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

/**
 * A class that states its level and nothing about its constructor, one that states both, one that states
 * neither, and an interface, which has no constructor to qualify.
 */
const TCHAR* ClassAccessSnippet = TEXT(R"(
	open_subject<public> := class<concrete>:
	    Value<public>:int = 1

	guarded_subject<internal> := class<concrete><internal>:
	    Value<public>:int = 2

	unwritten_subject := class<concrete>:
	    Value<public>:int = 3

	contract_subject<public> := interface:
	    Label<public>:string = "unnamed"
)");

} // namespace VerseCodeModelClassAccessTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAccessReadTest, "System.VerseCodeModel.ClassAccess.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAccessReadTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelClassAccessTestsPrivate;

	const FTestScope Scope(ClassAccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Open = Scope.FindSubjectClass(*this, TEXT("open_subject"));
	const TSharedPtr<FVerseCodeModelClass> Guarded = Scope.FindSubjectClass(*this, TEXT("guarded_subject"));
	const TSharedPtr<FVerseCodeModelClass> Unwritten = Scope.FindSubjectClass(*this, TEXT("unwritten_subject"));
	if (!Open.IsValid() || !Guarded.IsValid() || !Unwritten.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A <public> class reads as public"), Open->GetAccess().GetLevel() == EVerseCodeModelAccess::Public && Open->GetAccess().IsExplicit());
	TestTrue(TEXT("A bare class macro states no constructor access, so the class's level applies"),
		!Open->GetConstructorAccess().IsExplicit() && Open->GetConstructorAccess().GetLevel() == EVerseCodeModelAccess::Public);

	TestTrue(TEXT("An <internal> class reads as internal"), Guarded->GetAccess().GetLevel() == EVerseCodeModelAccess::Internal && Guarded->GetAccess().IsExplicit());
	TestTrue(TEXT("class<internal> reads as a stated internal constructor"),
		Guarded->GetConstructorAccess().IsExplicit() && Guarded->GetConstructorAccess().GetLevel() == EVerseCodeModelAccess::Internal);

	TestTrue(TEXT("An unqualified class takes the module's level without stating it"),
		Unwritten->GetAccess().GetLevel() == EVerseCodeModelAccess::Internal && !Unwritten->GetAccess().IsExplicit());
	TestFalse(TEXT("Nothing is modified to begin with"), Open->IsModified() || Guarded->IsModified() || Unwritten->IsModified());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAccessSetTest, "System.VerseCodeModel.ClassAccess.Set", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAccessSetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelClassAccessTestsPrivate;

	const FTestScope Scope(ClassAccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Open = Scope.FindSubjectClass(*this, TEXT("open_subject"));
	const TSharedPtr<FVerseCodeModelClass> Unwritten = Scope.FindSubjectClass(*this, TEXT("unwritten_subject"));
	if (!Open.IsValid() || !Unwritten.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("Setting the same level is accepted"), Open->SetAccess(EVerseCodeModelAccess::Public).bOk);
	TestFalse(TEXT("Setting the same level changes nothing"), Open->IsModified());

	TestTrue(TEXT("Setting another level is accepted"), Open->SetAccess(EVerseCodeModelAccess::Internal).bOk);
	TestTrue(TEXT("The class is now modified"), Open->IsModified());
	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("open_subject"), Source))
	{
		TestTrue(TEXT("The stated level is rewritten"), StripWhitespace(Source).Contains(TEXT("open_subject<internal>:=class")));
	}

	TestTrue(TEXT("Setting it back is accepted"), Open->SetAccess(EVerseCodeModelAccess::Public).bOk);
	TestFalse(TEXT("And leaves nothing to save"), Open->IsModified());

	TestTrue(TEXT("A class stating nothing takes a level"), Unwritten->SetAccess(EVerseCodeModelAccess::Public).bOk);
	if (Scope.RegenerateSource(*this, TEXT("unwritten_subject"), Source))
	{
		TestTrue(TEXT("The level is added to the declaration"), StripWhitespace(Source).Contains(TEXT("unwritten_subject<public>:=class")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassConstructorAccessSetTest, "System.VerseCodeModel.ClassAccess.SetConstructor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassConstructorAccessSetTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelClassAccessTestsPrivate;

	const FTestScope Scope(ClassAccessSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Open = Scope.FindSubjectClass(*this, TEXT("open_subject"));
	const TSharedPtr<FVerseCodeModelClass> Guarded = Scope.FindSubjectClass(*this, TEXT("guarded_subject"));
	const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("contract_subject"));
	if (!Open.IsValid() || !Guarded.IsValid() || !Contract.IsValid())
	{
		return false;
	}

	FString Source;
	TestTrue(TEXT("A macro stating nothing takes a constructor level"), Open->SetConstructorAccess(EVerseCodeModelAccess::Internal).bOk);
	TestTrue(TEXT("The class is now modified"), Open->IsModified());
	if (Scope.RegenerateSource(*this, TEXT("open_subject"), Source))
	{
		TestTrue(TEXT("The level is added to the macro"), StripWhitespace(Source).Contains(TEXT("class<concrete><internal>")));
	}
	TestTrue(TEXT("Clearing it again is accepted"), Open->ClearConstructorAccess().bOk);
	TestFalse(TEXT("And leaves nothing to save"), Open->IsModified());

	TestTrue(TEXT("A stated constructor level is rewritten"), Guarded->SetConstructorAccess(EVerseCodeModelAccess::Protected).bOk);
	if (Scope.RegenerateSource(*this, TEXT("guarded_subject"), Source))
	{
		TestTrue(TEXT("The macro spells the new level"), StripWhitespace(Source).Contains(TEXT("class<concrete><protected>")));
	}

	TestTrue(TEXT("A stated constructor level is cleared"), Guarded->ClearConstructorAccess().bOk);
	TestTrue(TEXT("The level a macro stating none has applies again: public, whatever the class's"), !Guarded->GetConstructorAccess().IsExplicit() && Guarded->GetConstructorAccess().GetLevel() == EVerseCodeModelAccess::Public);
	if (Scope.RegenerateSource(*this, TEXT("guarded_subject"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The macro loses its qualifier"), Stripped.Contains(TEXT("class<concrete>:")) && !Stripped.Contains(TEXT("class<concrete><internal>")));
	}

	TestTrue(TEXT("Setting the source level back is accepted"), Guarded->SetConstructorAccess(EVerseCodeModelAccess::Internal).bOk);
	TestFalse(TEXT("And leaves nothing to save"), Guarded->IsModified());

	TestFalse(TEXT("An interface has no constructor level to edit"), Contract->IsConstructorAccessEditable());
	TestFalse(TEXT("An interface refuses a constructor level"), Contract->SetConstructorAccess(EVerseCodeModelAccess::Public).bOk);
	TestTrue(TEXT("A scoped constructor level is taken with them"), Open->SetConstructorAccess(FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath>{ FVerseCodeModelModulePath::Make(TEXT("/vcm_tests")).GetValue() })).bOk);
	if (Scope.RegenerateSource(*this, TEXT("open_subject"), Source))
	{
		TestTrue(TEXT("The macro spells the modules"), StripWhitespace(Source).Contains(TEXT("class<concrete><scoped{/vcm_tests}>")));
	}
	TestTrue(TEXT("Still editable"), Open->IsConstructorAccessEditable());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
