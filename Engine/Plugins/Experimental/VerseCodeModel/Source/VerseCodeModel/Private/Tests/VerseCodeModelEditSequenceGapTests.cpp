// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditSequence.h"
#include "VerseCodeModel.h"

// Series of edits the model does not get right yet, each the shortest one that shows it. A test here reports a "Known
// gap" warning while the model fails its series, and checks the series as any other edit sequence once it no longer
// does. The longer series of VerseCodeModelEditSequenceTests.cpp are written around these.

// -----------------------------------------------------------------------------------------------------
// An archetype shows, for a member it does not write, the default its class declared when the archetype
// was read. Editing that default, or the field's type, leaves the archetypes other open classes hold as
// they were, where a build of the save reads the new default.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelEditSequenceGapArchetypeDefaultTest, "System.VerseCodeModel.EditSequence.KnownGap.DefaultOfArchetypeMember", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelEditSequenceGapArchetypeDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using FSequence = FVerseCodeModelEditSequence;

	FSequence::RunKnownGap(*this, TEXT("an archetype another class holds keeps the default, and the type, a member had before its field was edited"), TEXT(R"(
		eg_default_part<public> := class:
		    Width<public>:int = 1
		    Label<public>:string = "a"

		eg_default_holder<public> := class:
		    Part<public>:eg_default_part = eg_default_part{}
	)"), {}, [](FSequence& S)
	{
		const TSharedPtr<FVerseCodeModelIntValue> Width = S.Value<FVerseCodeModelIntValue>(TEXT("eg_default_part"), TEXT("Width"));
		const TSharedPtr<FVerseCodeModelField> Label = S.Field(TEXT("eg_default_part"), TEXT("Label"));

		S.Step(TEXT("A field's default is set"), [&] { return Width->SetValue(5).bOk; });
		S.Step(TEXT("Another field is retyped"), [&] { return Label->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(2))); });
	});

	return true;
}

#endif // WITH_AUTOMATION_TESTS
