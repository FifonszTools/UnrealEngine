// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "VerseClassChoices.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous: a unity build merges the test files, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelClassChoicesTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

// The names are chosen so that each ordering rule changes the list: by name alone, vcm_choice_alpha and
// vcm_choice_base would come first, and they are the class of another module and the base class.
const TCHAR* ChoicesSnippet = TEXT(R"(
	vcm_choice_base<public> := class<concrete>:
	    Value<public>:int = 0

	vcm_choice_zeta<public> := class<concrete>(vcm_choice_base) {}

	vcm_choice_near<public> := module:
	    vcm_choice_picker<public> := class<concrete>:
	        Slot<public>:int = 0

	    vcm_choice_omega<public> := class<concrete>(vcm_choice_base) {}

	    vcm_choice_mid<public> := class<concrete>(vcm_choice_base) {}

	vcm_choice_far<public> := module:
	    vcm_choice_alpha<public> := class<concrete>(vcm_choice_base) {}
)");

/** The list as one string, a module-local choice marked `*`, so that a mismatch reports order, spelling and locality together. */
FString JoinChoices(const TArray<FVerseClassChoice>& Choices)
{
	TArray<FString> Texts;
	Texts.Reserve(Choices.Num());
	for (const FVerseClassChoice& Choice : Choices)
	{
		Texts.Add(Choice.SpellingText + (Choice.bIsModuleLocal ? TEXT("*") : TEXT("")));
	}
	return FString::Join(Texts, TEXT(", "));
}

} // namespace VerseCodeModelClassChoicesTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassChoicesListTest, "System.VerseCodeModel.ClassChoices.List", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassChoicesListTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelClassChoicesTestsPrivate;

	const FTestScope Scope(ChoicesSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const UE::Core::FVersePath Base = FTestScope::MakeTestVersePath(TEXT("vcm_choice_base"));
	const UE::Core::FVersePath Picker = FTestScope::MakeTestVersePath(TEXT("vcm_choice_near/vcm_choice_picker"));

	const TArray<FVerseClassChoice> Choices = FVerseClassChoices::List(CodeModel, Base, Picker);
	TestEqual(TEXT("The scope's module first, each group by name, the base class last"),
		JoinChoices(Choices),
		FString(TEXT("vcm_choice_mid*, vcm_choice_omega*, vcm_choice_far.vcm_choice_alpha, vcm_choice_zeta, vcm_choice_base")));
	TestTrue(TEXT("A choice carries its class's path"),
		Choices.Num() == 5 && Choices[2].VersePath == FTestScope::MakeTestVersePath(TEXT("vcm_choice_far/vcm_choice_alpha")));

	FVerseClassChoiceOptions WithoutBase;
	WithoutBase.bIncludeBaseClass = false;
	TestEqual(TEXT("The base class is left out when it is not asked for"),
		JoinChoices(FVerseClassChoices::List(CodeModel, Base, Picker, WithoutBase)),
		FString(TEXT("vcm_choice_mid*, vcm_choice_omega*, vcm_choice_far.vcm_choice_alpha, vcm_choice_zeta")));

	FVerseClassChoiceOptions FarIsLocal;
	FarIsLocal.LocalModuleVersePath = FTestScope::MakeTestVersePath(TEXT("vcm_choice_far"));
	TestEqual(TEXT("A named local module goes first; the spelling stays the scope's"),
		JoinChoices(FVerseClassChoices::List(CodeModel, Base, Picker, FarIsLocal)),
		FString(TEXT("vcm_choice_far.vcm_choice_alpha*, vcm_choice_mid, vcm_choice_omega, vcm_choice_zeta, vcm_choice_base")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
