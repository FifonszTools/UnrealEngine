// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Must include its own header first
#include "VerseProfilingLibrary.h"

#include "AutoRTFM.h"
#include "UObject/VerseStringProperty.h"

#include "uLang/Common/Common.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseProfilingLibrary)

DEFINE_FUNCTION(USolarisProfilingLibrary::execBeginProfileBlock)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FStructProperty>(NULL);
	FProfileLocus* LocusData = reinterpret_cast<FProfileLocus*>(Stack.MostRecentPropertyAddress);
	check(Stack.MostRecentProperty->IsA<FStructProperty>());
	P_FINISH;
	P_NATIVE_BEGIN;

	if (RESULT_PARAM)
	{
		reinterpret_cast<FSolarisProfilingData*>(RESULT_PARAM)->Locus = *LocusData;
		reinterpret_cast<FSolarisProfilingData*>(RESULT_PARAM)->WallTimeStart = FPlatformTime::Cycles64();
	}

	FVerseProfilingDelegates::RaiseBeginProfilingEvent();
	P_NATIVE_END;
}

DEFINE_FUNCTION(USolarisProfilingLibrary::execEndProfileBlock)
{
	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FStructProperty>(NULL);
	const FSolarisProfilingData* StartProfileData = reinterpret_cast<const FSolarisProfilingData*>(Stack.MostRecentPropertyAddress);
	check(Stack.MostRecentProperty->IsA<FStructProperty>());

	Stack.MostRecentProperty = nullptr;
	Stack.StepCompiledIn<FVerseStringProperty>(NULL);
	const ::Verse::FNativeString* UserTag = reinterpret_cast<const ::Verse::FNativeString*>(Stack.MostRecentPropertyAddress);
	check(Stack.MostRecentProperty->IsA<FVerseStringProperty>());
	P_FINISH;
	P_NATIVE_BEGIN;

	uint64 WallNow = FPlatformTime::Cycles64();

	check(StartProfileData != nullptr);

	const uint64 WallTime = WallNow - StartProfileData->WallTimeStart;
	FVerseProfilingDelegates::RaiseEndProfilingEvent(
		UserTag ? (const char*)**UserTag : "",
		FGenericPlatformTime::ToMilliseconds64(WallTime),
		StartProfileData->Locus);

	P_NATIVE_END;
}

