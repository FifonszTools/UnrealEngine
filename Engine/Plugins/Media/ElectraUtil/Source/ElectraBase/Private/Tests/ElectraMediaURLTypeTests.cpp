// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "MediaURLType.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraMediaURLTypeTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;
}

/*
	A request or response header is only usable when it has both a name and a value.
	IsSet() must be false when either part is missing, and Empty() must clear both parts.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraMediaHTTPHeaderIsSetNeedsNameAndValueTest, "Media.Electra.Contract.MediaURLType.HeaderIsSetNeedsNameAndValue", ElectraMediaURLTypeTests::TestFlags)
bool FElectraMediaHTTPHeaderIsSetNeedsNameAndValueTest::RunTest(const FString& Parameters)
{
	using namespace Electra;

	TestFalse(TEXT("Default header is not set"), FMediaHTTPHeader().IsSet());
	TestFalse(TEXT("Header with a name but no value is not set"), FMediaHTTPHeader(FString(TEXT("Range")), FString()).IsSet());
	TestFalse(TEXT("Header with a value but no name is not set"), FMediaHTTPHeader(FString(), FString(TEXT("bytes=0-99"))).IsSet());

	const FString Name(TEXT("Range"));
	const FString Value(TEXT("bytes=0-99"));
	FMediaHTTPHeader Header(Name, Value);
	TestTrue(TEXT("Header with name and value is set"), Header.IsSet());
	TestEqual(TEXT("Name is kept in Header"), Header.Header, Name);
	TestEqual(TEXT("Value is kept in Value"), Header.Value, Value);

	Header.Empty();
	TestTrue(TEXT("Empty clears the name"), Header.Header.IsEmpty());
	TestTrue(TEXT("Empty clears the value"), Header.Value.IsEmpty());
	TestFalse(TEXT("Emptied header is not set"), Header.IsSet());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
