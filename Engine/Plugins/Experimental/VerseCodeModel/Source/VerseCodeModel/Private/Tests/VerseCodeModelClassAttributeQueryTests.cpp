// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

/** The classes carrying an attribute are listed from the program without being loaded, and from the model once it holds them. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassAttributeQueryTest, "System.VerseCodeModel.ClassAttribute.Query", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassAttributeQueryTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// Under the Epic root: uLang lets only code under an Epic prefix subclass `attribute`.
	const TCHAR* Snippet = TEXT(R"(
		@attribscope_class
		aq_marker<public> := class<computes>(attribute) {}

		@aq_marker
		aq_marked<public> := class {}

		aq_plain<public> := class {}
	)");

	const FVerseCodeModelTestScope Scope(Snippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath MarkerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("aq_marker"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath MarkedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("aq_marked"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath PlainPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("aq_plain"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("aq_generated"), EVerseCodeModelTestRoot::Epic);

	const auto Gather = [&CodeModel](const UE::Core::FVersePath& AttributeClassVersePath)
	{
		TArray<UE::Core::FVersePath> VersePaths;
		CodeModel.Query().GatherClassVersePathsWithAttribute(AttributeClassVersePath, VersePaths);
		return VersePaths;
	};

	TArray<UE::Core::FVersePath> VersePaths = Gather(MarkerPath);
	TestTrue(TEXT("The program's class with the attribute is listed before anything opens it"), VersePaths.Num() == 1 && VersePaths[0] == MarkedPath);
	TestTrue(TEXT("A class that is no attribute lists nothing"), Gather(PlainPath).IsEmpty());

	const TSharedPtr<FVerseCodeModelClass> Marked = Scope.FindSubjectClass(*this, TEXT("aq_marked"));
	const TSharedPtr<FVerseCodeModelClass> Plain = Scope.FindSubjectClass(*this, TEXT("aq_plain"));
	if (!Marked.IsValid() || !Plain.IsValid())
	{
		return false;
	}

	VersePaths = Gather(MarkerPath);
	TestTrue(TEXT("Listed once when the model holds the class too"), VersePaths.Num() == 1 && VersePaths[0] == MarkedPath);

	TestTrue(TEXT("Attribute added"), Plain->AddAttribute(MarkerPath).bOk);
	TestTrue(TEXT("Attribute removed"), Marked->RemoveAttribute(MarkerPath).bOk);
	VersePaths = Gather(MarkerPath);
	TestTrue(TEXT("The model's edits answer, not the program"), VersePaths.Num() == 1 && VersePaths[0] == PlainPath);

	// A generated class takes an attribute no program declares, as a generator's tag may be.
	const UE::Core::FVersePath UndeclaredPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("aq_undeclared"), EVerseCodeModelTestRoot::Epic);
	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.AddGeneratedClass(GeneratedPath).Pin();
	if (TestNotNull(TEXT("Generated"), Generated.Get()) && TestTrue(TEXT("Tagged"), Generated->AddAttribute(UndeclaredPath).bOk))
	{
		VersePaths = Gather(UndeclaredPath);
		TestTrue(TEXT("A generated class is listed by its tag"), VersePaths.Num() == 1 && VersePaths[0] == GeneratedPath);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
