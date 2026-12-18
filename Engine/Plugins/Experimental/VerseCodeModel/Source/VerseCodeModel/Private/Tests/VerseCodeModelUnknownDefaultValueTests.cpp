// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"

namespace UE::VerseCodeModel::Tests
{

/**
 * An archetype with `Count` left to an unknown default and `Text` written. Made by hand: a test scope compiles its classes from source,
 * where every default is in the program, so no build of one reads a default as unknown.
 */
static TSharedRef<FVerseCodeModelArchetypeValue> MakeArchetypeWithUnknownCountDefault()
{
	const TSharedRef<FVerseCodeModelValue> UnknownCountDefault = FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
		FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(static_cast<int64>(0))),
		FVerseCodeModelType::Int());
	const TSharedRef<FVerseCodeModelValue> WrittenText = FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("written")));

	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> Members;
	Members.Emplace(FName(TEXT("Count")), UnknownCountDefault);
	Members.Emplace(FName(TEXT("Text")), WrittenText);

	return FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
		MakeVersePath(TEXT("/UnrealEngine.com/vcm_tests/uv_note")), MoveTemp(Members), /*bInCanInstantiate*/ false);
}

} // namespace UE::VerseCodeModel::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUnknownDefaultValueReadTest, "System.VerseCodeModel.Value.UnknownDefault.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUnknownDefaultValueReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const TSharedRef<FVerseCodeModelArchetypeValue> Archetype = MakeArchetypeWithUnknownCountDefault();

	const TSharedPtr<const FVerseCodeModelValue> Count = Archetype->GetElementValueByName(TEXT("Count")).Pin();
	if (!TestTrue(TEXT("Count has an unknown default"), Count.IsValid() && Count->IsA<FVerseCodeModelUnknownDefaultValue>()))
	{
		return false;
	}

	TestEqual(TEXT("Declared as the member is"), Count->GetDeclaredType().ToDisplayText(), FVerseCodeModelType::Int().ToDisplayText());
	TestFalse(TEXT("A member left to its default is not an edit"), Archetype->IsModified());
	TestFalse(TEXT("It has no Verse text"), Count->ToVerseText().IsSet());

	const TSharedRef<FVerseCodeModelValue> OtherUnknownDefault = FVerseCodeModelValue::Make<FVerseCodeModelUnknownDefaultValue>(
		FVerseCodeModelDefaultValue(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(static_cast<int64>(0))),
		FVerseCodeModelType::Int());
	const TSharedRef<FVerseCodeModelValue> Zero = FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(static_cast<int64>(0));
	TestTrue(TEXT("One unknown default equals another"), Count->Equals(*OtherUnknownDefault));
	TestFalse(TEXT("An unknown default does not equal the type's"), Count->Equals(*Zero) || Zero->Equals(*Count));

	const TSharedRef<FVerseCodeModelValue> Copy = FVerseCodeModelDefaultValue(Archetype).MakeInstance();
	const TSharedPtr<const FVerseCodeModelArchetypeValue> CopiedArchetype = CastNode<FVerseCodeModelArchetypeValue>(TSharedPtr<const FVerseCodeModelValue>(Copy));
	const TSharedPtr<const FVerseCodeModelValue> CopiedCount = CopiedArchetype.IsValid() ? CopiedArchetype->GetElementValueByName(TEXT("Count")).Pin() : nullptr;
	TestTrue(TEXT("A copy keeps the default unknown"), CopiedCount.IsValid() && CopiedCount->IsA<FVerseCodeModelUnknownDefaultValue>());
	TestTrue(TEXT("And equals what it was copied from"), Copy->Equals(*Archetype));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUnknownDefaultValueAddInitializerTest, "System.VerseCodeModel.Value.UnknownDefault.AddMemberInitializer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUnknownDefaultValueAddInitializerTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const TSharedRef<FVerseCodeModelArchetypeValue> Archetype = MakeArchetypeWithUnknownCountDefault();

	TestFalse(TEXT("A written member is refused"), Archetype->AddMemberInitializer(TEXT("Text")).IsValid());
	TestFalse(TEXT("A name the class does not declare is refused"), Archetype->AddMemberInitializer(TEXT("Missing")).IsValid());
	TestFalse(TEXT("Refusals edit nothing"), Archetype->IsModified());

	const TSharedPtr<FVerseCodeModelValue> Initializer = Archetype->AddMemberInitializer(TEXT("Count")).Pin();
	FVerseCodeModelIntValue* Count = CastNode<FVerseCodeModelIntValue>(Initializer.Get());
	if (!TestNotNull(TEXT("The member is given a value of its declared type"), Count))
	{
		return false;
	}

	TestTrue(TEXT("Which is the member's value now"), Archetype->GetElementValueByName(TEXT("Count")).Pin() == Initializer);
	TestEqual(TEXT("Starting at the type's default"), Count->GetValue(), static_cast<int64>(0));
	TestTrue(TEXT("And is an edit before it is set: the declaration's default may not be the type's"), Count->IsModified() && Archetype->IsModified());
	TestFalse(TEXT("A member given a value is not given another"), Archetype->AddMemberInitializer(TEXT("Count")).IsValid());

	TestTrue(TEXT("The value is set as any other"), Count->SetValue(5).bOk);
	TestEqual(TEXT("And holds what it was set to"), Count->GetValue(), static_cast<int64>(5));
	TestTrue(TEXT("Still an edit"), Archetype->IsModified());

	TestTrue(TEXT("Set back to the type's default"), Count->SetValue(0).bOk);
	TestTrue(TEXT("It is still an edit: the member is written either way"), Count->IsModified() && Archetype->IsModified());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
