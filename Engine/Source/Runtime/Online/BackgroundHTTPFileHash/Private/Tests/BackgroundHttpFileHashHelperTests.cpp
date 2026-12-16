// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BackgroundHttpFileHashHelper.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBackgroundHttpFileHashCollisionRemovalTest, "System.Online.BackgroundHttp.FileHash.CollisionSurvivesRemoval", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FBackgroundHttpFileHashCollisionRemovalTest::RunTest(const FString& Parameters)
{
	// "/a|50794" and "/a|99850" share a CityHash32, so the second ID takes the next collision count
	const FString URL = TEXT("https://cdn-one.example.com/a");
	const FString OtherHostURL = TEXT("https://cdn-two.example.com/a");
	const FString FirstID = TEXT("50794");
	const FString SecondID = TEXT("99850");

	FBackgroundHttpFileHashHelper Helper;
	const FString FirstFilename = Helper.FindOrAddTempFilenameMappingForURL(URL, FirstID);
	const FString SecondFilename = Helper.FindOrAddTempFilenameMappingForURL(URL, SecondID);
	if (!TestEqual(TEXT("The request IDs still collide"), FirstFilename.LeftChop(1), SecondFilename.LeftChop(1)))
	{
		return false;
	}
	TestNotEqual(TEXT("Colliding request IDs get separate temp files"), FirstFilename, SecondFilename);

	Helper.RemoveURLMapping(URL, FirstID);

	FString Found;
	TestTrue(TEXT("Second ID is still mapped after the first is removed"), Helper.FindTempFilenameMappingForURL(URL, SecondID, Found));
	TestEqual(TEXT("Second ID keeps its temp file after the first is removed"), Found, SecondFilename);
	TestEqual(TEXT("FindOrAdd returns the second ID's existing temp file"), Helper.FindOrAddTempFilenameMappingForURL(OtherHostURL, SecondID), SecondFilename);

	FBackgroundHttpFileHashHelper Reloaded;
	TestTrue(TEXT("Saved mappings parse"), Reloaded.InitFromString(Helper.ToString()));
	Found.Reset();
	TestTrue(TEXT("Second ID is mapped after reload"), Reloaded.FindTempFilenameMappingForURL(URL, SecondID, Found));
	TestEqual(TEXT("Second ID keeps its temp file after reload"), Found, SecondFilename);
	TestEqual(TEXT("FindOrAdd after reload returns the second ID's temp file"), Reloaded.FindOrAddTempFilenameMappingForURL(URL, SecondID), SecondFilename);
	TestEqual(TEXT("First ID gets the freed temp file after reload"), Reloaded.FindOrAddTempFilenameMappingForURL(URL, FirstID), FirstFilename);

	Reloaded.RemoveURLMapping(URL, FirstID);
	Reloaded.RemoveURLMapping(URL, SecondID);
	TestFalse(TEXT("Removing by ID past a removed mapping removes the right one"), Reloaded.FindTempFilenameMappingForURL(URL, SecondID, Found));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FBackgroundHttpFileHashCaseTest, "System.Online.BackgroundHttp.FileHash.IdentityIsCaseSensitive", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FBackgroundHttpFileHashCaseTest::RunTest(const FString& Parameters)
{
	const FString UpperURL = TEXT("https://cdn.example.com/File");
	const FString LowerURL = TEXT("https://cdn.example.com/file");

	for (const FString& RequestID : { FString(), FString(TEXT("IAD;1;0-99")) })
	{
		FBackgroundHttpFileHashHelper Helper;
		const FString UpperFilename = Helper.FindOrAddTempFilenameMappingForURL(UpperURL, RequestID);
		const FString LowerFilename = Helper.FindOrAddTempFilenameMappingForURL(LowerURL, RequestID);
		TestNotEqual(FString::Printf(TEXT("Paths that differ in case get separate temp files (ID '%s')"), *RequestID), UpperFilename, LowerFilename);

		Helper.RemoveURLMapping(UpperURL, RequestID);
		FString Found;
		TestTrue(FString::Printf(TEXT("Removing one case leaves the other mapped (ID '%s')"), *RequestID), Helper.FindTempFilenameMappingForURL(LowerURL, RequestID, Found));
		TestEqual(FString::Printf(TEXT("The other case keeps its temp file (ID '%s')"), *RequestID), Found, LowerFilename);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
