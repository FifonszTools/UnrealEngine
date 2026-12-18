// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Math/Color.h"
#include "Misc/Optional.h"
#include "Templates/UniquePtr.h"
#include "VerseColorPickSession.h"
#include "VerseColorPicker.h"

// Named rather than anonymous: a unity build merges the test files, so a helper named the same in two of them is a redefinition.
namespace VerseColorPickSessionTestsPrivate
{

const FLinearColor Initial(0.1f, 0.2f, 0.3f, 1.0f);
const FLinearColor First(0.9f, 0.2f, 0.3f, 1.0f);
const FLinearColor Second(0.9f, 0.8f, 0.3f, 0.5f);

/** A session whose caller writes down what it is told, in order: `shown`, `given up`, `kept`, `closed`. */
struct FRecordedSession
{
	FRecordedSession()
	{
		FVerseColorPickerArgs Args;
		Args.InitialColor = Initial;
		Args.OnPreviewed = FOnVerseColorPreviewed::CreateLambda([this](const TOptional<FLinearColor>& Color)
			{
				Told += Color.IsSet() ? TEXT("shown ") : TEXT("given up ");
				LastShown = Color;
			});
		Args.OnCommitted = FOnVerseColorCommitted::CreateLambda([this](FLinearColor Color)
			{
				Told += TEXT("kept ");
				Kept = Color;
			});
		Args.OnClosed = FSimpleDelegate::CreateLambda([this]()
			{
				Told += TEXT("closed");
			});
		Session = MakeUnique<UE::VerseCodeModelWidgets::Private::FVerseColorPickSession>(Args);
	}

	TUniquePtr<UE::VerseCodeModelWidgets::Private::FVerseColorPickSession> Session;
	FString Told;
	TOptional<FLinearColor> LastShown;
	TOptional<FLinearColor> Kept;
};

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseColorPickSessionTest, "System.VerseCodeModelWidgets.ColorPickSession", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseColorPickSessionTest::RunTest(const FString& Parameters)
{
	using namespace VerseColorPickSessionTestsPrivate;

	{
		FRecordedSession Recorded;
		Recorded.Session->HandlePicked(First);
		Recorded.Session->HandlePicked(Second);
		TestTrue(TEXT("Each colour picked is shown as it is picked"), Recorded.LastShown == TOptional<FLinearColor>(Second));
		Recorded.Session->HandleClosed();
		TestEqual(TEXT("A picker closed on another colour keeps it, once, at the close"), Recorded.Told, FString(TEXT("shown shown kept closed")));
		TestTrue(TEXT("and the colour kept is the last one picked"), Recorded.Kept == TOptional<FLinearColor>(Second));
	}

	{
		FRecordedSession Recorded;
		Recorded.Session->HandlePicked(First);
		Recorded.Session->HandleCancelled();
		Recorded.Session->HandleClosed();
		TestEqual(TEXT("A cancelled picker gives up the colour it showed and keeps none"), Recorded.Told, FString(TEXT("shown given up closed")));
	}

	{
		FRecordedSession Recorded;
		Recorded.Session->HandlePicked(First);
		Recorded.Session->HandlePicked(Initial);
		Recorded.Session->HandleClosed();
		TestEqual(TEXT("A picker closed back on the initial colour keeps none either"), Recorded.Told, FString(TEXT("shown shown given up closed")));
	}

	{
		FRecordedSession Recorded;
		Recorded.Session->HandleClosed();
		TestEqual(TEXT("A picker closed with nothing picked says only that it closed"), Recorded.Told, FString(TEXT("closed")));
	}

	{
		FRecordedSession Recorded;
		Recorded.Session->HandleCancelled();
		Recorded.Session->HandleClosed();
		TestEqual(TEXT("as does one cancelled with nothing picked"), Recorded.Told, FString(TEXT("closed")));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
