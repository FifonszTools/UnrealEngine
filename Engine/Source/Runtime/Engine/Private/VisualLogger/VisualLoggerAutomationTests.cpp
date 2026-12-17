// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VisualLogger/VisualLoggerAutomationTests.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/AutomationTest.h"
#include "Misc/Guid.h"
#include "Misc/OutputDeviceNull.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ObjectTraceDefines.h"
#include "VisualLogger/VisualLogger.h"
#include "VisualLogger/VisualLoggerBinaryFileDevice.h"
#include "VisualLogger/VisualLoggerCategoryFilter.h"
#include "VisualLogger/VisualLoggerKismetLibrary.h"
#include "VisualLogger/VisualLoggerRecordingLibrary.h"
#include "VisualLogger/VisualLoggerSettings.h"
#include "VisualLogger/VisualLoggerTraceDevice.h"
#include "VisualLogger/VisualLoggerUserSettings.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VisualLoggerAutomationTests)

namespace
{
	UWorld* GetSimpleEngineAutomationTestWorld(const EAutomationTestFlags TestFlags)
	{
		// Accessing the game world is only valid for game-only
		if (!(TestFlags & EAutomationTestFlags::EditorContext) && !(TestFlags & EAutomationTestFlags::ClientContext))
		{
			return nullptr;
		}
		if (GEngine->GetWorldContexts().Num() == 0)
		{
			return nullptr;
		}
		if (GEngine->GetWorldContexts()[0].WorldType != EWorldType::Game && GEngine->GetWorldContexts()[0].WorldType != EWorldType::Editor)
		{
			return nullptr;
		}

		return GEngine->GetWorldContexts()[0].World();
	}
}

UVisualLoggerAutomationTests::UVisualLoggerAutomationTests(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{

}

#if UE_DEBUG_RECORDING_USING_VLOG

class FVisualLoggerTestDevice : public FVisualLogDevice
{
public:
	FVisualLoggerTestDevice();
	virtual void Cleanup(bool bReleaseMemory = false) override;
	virtual void Serialize(const UObject* InLogOwner, const FName& InOwnerName, const FName& InOwnerDisplayName, const FName& InOwnerClassName, const FVisualLogEntry& InLogEntry) override;

	class UObject* LastObject;
	FVisualLogEntry LastEntry;
};

FVisualLoggerTestDevice::FVisualLoggerTestDevice()
{
	Cleanup();
}

void FVisualLoggerTestDevice::Cleanup(bool bReleaseMemory)
{
	LastObject = nullptr;
	LastEntry.Reset();
}

void FVisualLoggerTestDevice::Serialize(const UObject* InLogOwner, const FName& InOwnerName, const FName& InOwnerDisplayName, const FName& InOwnerClassName, const FVisualLogEntry& InLogEntry)
{
	LastObject = const_cast<class UObject*>(InLogOwner);
	LastEntry = InLogEntry;
}

#define CHECK_SUCCESS(__Test__) UTEST_TRUE(FString::Printf( TEXT("%s (%s:%d)"), TEXT(#__Test__), TEXT(__FILE__), __LINE__ ), __Test__)
#define CHECK_FAIL(__Test__) UTEST_FALSE(FString::Printf( TEXT("%s (%s:%d)"), TEXT(#__Test__), TEXT(__FILE__), __LINE__ ), __Test__)
#define CHECK_NOT_NULL(Pointer) \
	if (!TestNotNull(TEXT(#Pointer), Pointer))\
	{\
		return false;\
	}

template<typename TYPE = FVisualLoggerTestDevice>
struct FTestDeviceContext
{
	FTestDeviceContext()
	{
		Device.Cleanup();
		FVisualLogger::Get().SetIsRecording(false);
		FVisualLogger::Get().Cleanup(nullptr);
		FVisualLogger::Get().AddDevice(&Device);

		EngineDisableAILoggingFlag = GEngine->bDisableAILogging;
		GEngine->bDisableAILogging = false;

	}

	~FTestDeviceContext()
	{
		FVisualLogger::Get().SetIsRecording(false);
		FVisualLogger::Get().RemoveDevice(&Device);
		FVisualLogger::Get().Cleanup(nullptr);
		Device.Cleanup();

		GEngine->bDisableAILogging = EngineDisableAILoggingFlag;
	}

	TYPE Device;
	uint32 EngineDisableAILoggingFlag : 1;
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogTest, "System.Engine.VisualLogger.Logging simple text", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
/**
*
*
* @param Parameters - Unused for this test
* @return	TRUE if the test was successful, FALSE otherwise
*/

bool FVisualLogTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FTestDeviceContext<FVisualLoggerTestDevice> Context;

	FVisualLogger::Get().SetIsRecording(false);
	CHECK_FAIL(FVisualLogger::Get().IsRecording());

	// Make sure our log is recorded by setting the active verbosity.
	// This is required if verbosity filtering when recording is enabled.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogVisual, ELogVerbosity::Log);

	UE_VLOG(World, LogVisual, Log, TEXT("Simple text line to test vlog"));
	CHECK_SUCCESS(Context.Device.LastObject == nullptr);
	CHECK_SUCCESS(Context.Device.LastEntry.TimeStamp == -1);

	FVisualLogger::Get().SetIsRecording(true);
	CHECK_SUCCESS(FVisualLogger::Get().IsRecording());

	{
		const FString TextToLog = "Simple text line to test if UE_VLOG_UELOGF works fine";
		double CurrentTimestamp = FVisualLogger::Get().GetTimeStampForObject(World);
		UE_VLOG_UELOGF(World, LogVisual, Log, "%ls", *TextToLog);
		CHECK_SUCCESS(Context.Device.LastObject != World);
		CHECK_SUCCESS(Context.Device.LastEntry.TimeStamp == -1);
		FVisualLogEntry* CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, World->TimeSeconds, ECreateIfNeeded::DontCreate);
		
		{
			CHECK_NOT_NULL(CurrentEntry);
			CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
			CHECK_SUCCESS(CurrentEntry->LogLines.Num() == 1);
			CHECK_SUCCESS(CurrentEntry->LogLines[0].Category == LogVisual.GetCategoryName());
			CHECK_SUCCESS(CurrentEntry->LogLines[0].Line == TextToLog);

			const double NewTimestamp = CurrentTimestamp + 0.1;
			FVisualLogEntry* NewEntry = FVisualLogger::Get().GetEntryToWrite(World, NewTimestamp); //generate new entry and serialize old one
			FVisualLogger::Get().FlushThreadsEntries();
			CurrentEntry = &Context.Device.LastEntry;
			CHECK_NOT_NULL(CurrentEntry);
			CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
			CHECK_SUCCESS(CurrentEntry->LogLines.Num() == 1);
			CHECK_SUCCESS(CurrentEntry->LogLines[0].Category == LogVisual.GetCategoryName());
			CHECK_SUCCESS(CurrentEntry->LogLines[0].Line == TextToLog);

			CHECK_NOT_NULL(NewEntry);
			CHECK_SUCCESS(NewEntry->TimeStamp - NewTimestamp <= UE_SMALL_NUMBER);
			CHECK_SUCCESS(NewEntry->LogLines.Num() == 0);
		}
	}

	FVisualLogger::Get().SetIsRecording(false);
	CHECK_FAIL(FVisualLogger::Get().IsRecording());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogSegmentsTest, "System.Engine.VisualLogger.Logging segment shape", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogSegmentsTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FTestDeviceContext<FVisualLoggerTestDevice> Context;

	FVisualLogger::Get().SetIsRecording(false);
	CHECK_FAIL(FVisualLogger::Get().IsRecording());

	// Make sure our log is recorded by setting the active verbosity.
	// This is required if verbosity filtering when recording is enabled.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogVisual, ELogVerbosity::Log);

	UE_VLOG_SEGMENT(World, LogVisual, Log, FVector(0, 0, 0), FVector(1, 0, 0), FColor::Red, TEXT("Simple segment log to test vlog"));
	CHECK_SUCCESS(Context.Device.LastObject == nullptr);
	CHECK_SUCCESS(Context.Device.LastEntry.TimeStamp == -1);

	FVisualLogger::Get().SetIsRecording(true);
	CHECK_SUCCESS(FVisualLogger::Get().IsRecording());
	{
		const FVector StartPoint(0, 0, 0);
		const FVector EndPoint(1, 0, 0);
		UE_VLOG_SEGMENT(World, LogVisual, Log, StartPoint, EndPoint, FColor::Red, TEXT("Simple segment log to test vlog"));
		CHECK_SUCCESS(Context.Device.LastObject == nullptr);
		CHECK_SUCCESS(Context.Device.LastEntry.TimeStamp == -1);
		FVisualLogEntry* CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, World->TimeSeconds, ECreateIfNeeded::DontCreate);

		double CurrentTimestamp = FVisualLogger::Get().GetTimeStampForObject(World);
		{
			CHECK_NOT_NULL(CurrentEntry);
			CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw.Num() == 1);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].GetType() == EVisualLoggerShapeElement::Segment);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points.Num() == 2);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points[0] == StartPoint);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points[1] == EndPoint);

			const double NewTimestamp = CurrentTimestamp + 0.1;
			FVisualLogEntry* NewEntry = FVisualLogger::Get().GetEntryToWrite(World, NewTimestamp); //generate new entry and serialize old one
			FVisualLogger::Get().FlushThreadsEntries();
			CurrentEntry = &Context.Device.LastEntry;
			CHECK_NOT_NULL(CurrentEntry);
			CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw.Num() == 1);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].GetType() == EVisualLoggerShapeElement::Segment);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points.Num() == 2);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points[0] == StartPoint);
			CHECK_SUCCESS(CurrentEntry->ElementsToDraw[0].Points[1] == EndPoint);

			CHECK_NOT_NULL(NewEntry);
			CHECK_SUCCESS(NewEntry->TimeStamp - NewTimestamp <= UE_SMALL_NUMBER);
			CHECK_SUCCESS(NewEntry->ElementsToDraw.Num() == 0);
		}
	}
	return true;
}

DEFINE_VLOG_EVENT(EventTest, All, "Simple event for vlog tests")

DEFINE_VLOG_EVENT(EventTest2, All, "Second simple event for vlog tests")

DEFINE_VLOG_EVENT(EventTest3, All, "Third simple event for vlog tests")

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogEventsTest, "System.Engine.VisualLogger.Logging events", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogEventsTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FTestDeviceContext<FVisualLoggerTestDevice> Context;
	FVisualLogger::Get().SetIsRecording(true);

	CHECK_SUCCESS(EventTest.Name == TEXT("EventTest"));
	CHECK_SUCCESS(EventTest.FriendlyDesc == TEXT("Simple event for vlog tests"));

	CHECK_SUCCESS(EventTest2.Name == TEXT("EventTest2"));
	CHECK_SUCCESS(EventTest2.FriendlyDesc == TEXT("Second simple event for vlog tests"));

	CHECK_SUCCESS(EventTest3.Name == TEXT("EventTest3"));
	CHECK_SUCCESS(EventTest3.FriendlyDesc == TEXT("Third simple event for vlog tests"));

	double CurrentTimestamp = FVisualLogger::Get().GetTimeStampForObject(World);
	FVisualLogEntry* CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, CurrentTimestamp, ECreateIfNeeded::DontCreate);
	CHECK_SUCCESS(CurrentEntry == nullptr);

	UE_VLOG_EVENTS(World, NAME_None, EventTest);
	CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, CurrentTimestamp, ECreateIfNeeded::DontCreate);
	CHECK_NOT_NULL(CurrentEntry);
	CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
	CHECK_SUCCESS(CurrentEntry->Events.Num() == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));

	UE_VLOG_EVENTS(World, NAME_None, EventTest, EventTest2);
	CHECK_NOT_NULL(CurrentEntry);
	CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
	CHECK_SUCCESS(CurrentEntry->Events.Num() == 2);
	CHECK_SUCCESS(CurrentEntry->Events[0].Counter == 2);
	CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));
	CHECK_SUCCESS(CurrentEntry->Events[1].Counter == 1);
	CHECK_SUCCESS(CurrentEntry->Events[1].Name == TEXT("EventTest2"));

	CurrentTimestamp = FVisualLogger::Get().GetTimeStampForObject(World);
	UE_VLOG_EVENTS(World, NAME_None, EventTest, EventTest2, EventTest3);

	{
		CHECK_NOT_NULL(CurrentEntry);
		CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
		CHECK_SUCCESS(CurrentEntry->Events.Num() == 3);
		CHECK_SUCCESS(CurrentEntry->Events[0].Counter == 3);
		CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));
		CHECK_SUCCESS(CurrentEntry->Events[1].Counter == 2);
		CHECK_SUCCESS(CurrentEntry->Events[1].Name == TEXT("EventTest2"));
		CHECK_SUCCESS(CurrentEntry->Events[2].Counter == 1);
		CHECK_SUCCESS(CurrentEntry->Events[2].Name == TEXT("EventTest3"));

		CHECK_SUCCESS(CurrentEntry->Events[0].UserFriendlyDesc == TEXT("Simple event for vlog tests"));
		CHECK_SUCCESS(CurrentEntry->Events[1].UserFriendlyDesc == TEXT("Second simple event for vlog tests"));
		CHECK_SUCCESS(CurrentEntry->Events[2].UserFriendlyDesc == TEXT("Third simple event for vlog tests"));

		// Create a NewEntry that has no data in it.  In this case, our entry won't coalesce with the previous data and we should end up with NewTimestamp.
		// This functionality (requesting an explicit TimeStamp) is deprecated and will be removed, since we should always be using GetTimeStampForObject()
		// as that functionality is what's used when actually logging.
		const double NewTimestamp = CurrentTimestamp + 0.1;
		FVisualLogEntry* NewEntry = FVisualLogger::Get().GetEntryToWrite(World, NewTimestamp); //generate new entry and serialize old one
		FVisualLogger::Get().FlushThreadsEntries();
		CurrentEntry = &Context.Device.LastEntry;
		CHECK_NOT_NULL(CurrentEntry);
		CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
		CHECK_SUCCESS(CurrentEntry->Events.Num() == 3);
		CHECK_SUCCESS(CurrentEntry->Events[0].Counter == 3);
		CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));
		CHECK_SUCCESS(CurrentEntry->Events[1].Counter == 2);
		CHECK_SUCCESS(CurrentEntry->Events[1].Name == TEXT("EventTest2"));
		CHECK_SUCCESS(CurrentEntry->Events[2].Counter == 1);
		CHECK_SUCCESS(CurrentEntry->Events[2].Name == TEXT("EventTest3"));

		CHECK_SUCCESS(CurrentEntry->Events[0].UserFriendlyDesc == TEXT("Simple event for vlog tests"));
		CHECK_SUCCESS(CurrentEntry->Events[1].UserFriendlyDesc == TEXT("Second simple event for vlog tests"));
		CHECK_SUCCESS(CurrentEntry->Events[2].UserFriendlyDesc == TEXT("Third simple event for vlog tests"));

		CHECK_NOT_NULL(NewEntry);
		CHECK_SUCCESS(NewEntry->TimeStamp - NewTimestamp <= UE_SMALL_NUMBER);
		CHECK_SUCCESS(NewEntry->Events.Num() == 0);
	}

	const FName EventTag1 = "ATLAS_C_0";
	const FName EventTag2 = "ATLAS_C_1";
	const FName EventTag3 = "ATLAS_C_2";

	CurrentTimestamp = World->TimeSeconds + 0.2;
	CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, CurrentTimestamp); //generate new entry and serialize old one
	UE_VLOG_EVENT_WITH_DATA(World, EventTest, EventTag1);
	CHECK_NOT_NULL(CurrentEntry);
	CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
	CHECK_SUCCESS(CurrentEntry->Events.Num() == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags.Num() == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags[EventTag1] == 1);

	CurrentTimestamp = World->TimeSeconds + 0.3;
	CurrentEntry = FVisualLogger::Get().GetEntryToWrite(World, CurrentTimestamp); //generate new entry and serialize old one
	UE_VLOG_EVENT_WITH_DATA(World, EventTest, EventTag1, EventTag2, EventTag3);
	UE_VLOG_EVENT_WITH_DATA(World, EventTest, EventTag3);
	CHECK_NOT_NULL(CurrentEntry);
	CHECK_SUCCESS(CurrentEntry->TimeStamp == CurrentTimestamp);
	CHECK_SUCCESS(CurrentEntry->Events.Num() == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].Name == TEXT("EventTest"));
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags.Num() == 3);
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags[EventTag1] == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags[EventTag2] == 1);
	CHECK_SUCCESS(CurrentEntry->Events[0].EventTags[EventTag3] == 2);


	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRedirectionsCleanupTest, "System.Engine.VisualLogger.Redirections.Cleanup", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRedirectionsCleanupTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);
	FVisualLogger::FOwnerToChildrenRedirectionMap& RedirectionMap = Logger.GetRedirectionMap(World);
	CHECK_SUCCESS(RedirectionMap.Num() == 0);

	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjA"), RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjB"), RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjC"), RF_Transient);

	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjB);
	// C -> B -> A
	CHECK_SUCCESS(RedirectionMap.Num() == 2);
	CHECK_NOT_NULL(RedirectionMap.Find(ObjA));
	CHECK_NOT_NULL(RedirectionMap.Find(ObjB));
	CHECK_SUCCESS(RedirectionMap.Find(ObjC) == nullptr);
	
	Logger.Cleanup(World);
	CHECK_SUCCESS(RedirectionMap.Num() == 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogCleanupPrunesLoggingOnlyWorldTest, "System.Engine.VisualLogger.Redirections.Cleanup prunes a world that only logged", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogCleanupPrunesLoggingOnlyWorldTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FTestDeviceContext<> Context;
	FVisualLogger& Logger = FVisualLogger::Get();
	const AActor* Actor = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestLoggingOnlyActor"), RF_Transient);

	// no redirect involves the actor, so only initializing its first recorded entry can register its world
	CHECK_NOT_NULL(Logger.GetEntryToWrite(Actor, World->TimeSeconds));
	Logger.Flush();
	CHECK_SUCCESS(Logger.GetObjectToWorldMap().Contains(Actor));

	Logger.Cleanup(World);
	CHECK_FAIL(Logger.GetObjectToWorldMap().Contains(Actor));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRedirectionsMultipleChildrenTest, "System.Engine.VisualLogger.Redirections.MultipleChildren", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRedirectionsMultipleChildrenTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);
	FVisualLogger::FOwnerToChildrenRedirectionMap& RedirectionMap = Logger.GetRedirectionMap(World);
	CHECK_SUCCESS(RedirectionMap.Num() == 0);

	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjA"), RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjB"), RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjC"), RF_Transient);
	const UObject* ObjD = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjD"), RF_Transient);

	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	// B -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_SUCCESS(ChildrenOfA->Num() == 1);
		CHECK_SUCCESS(Logger.FindRedirection(ObjB) == ObjA);
	}

	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjA);
	// B -> A
	// C -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_SUCCESS(ChildrenOfA->Num() == 2);
		CHECK_SUCCESS(Logger.FindRedirection(ObjC) == ObjA);
	}

	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjA);
	// B -> A
	// C -> A
	// D -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_SUCCESS(ChildrenOfA->Num() == 3);
		CHECK_SUCCESS(Logger.FindRedirection(ObjD) == ObjA);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRedirectionsCreationOrderTest, "System.Engine.VisualLogger.Redirections.CreationOrder", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRedirectionsCreationOrderTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);
	FVisualLogger::FOwnerToChildrenRedirectionMap& RedirectionMap = Logger.GetRedirectionMap(World);
	CHECK_SUCCESS(RedirectionMap.Num() == 0);

	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjA"), RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjB"), RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjC"), RF_Transient);
	const UObject* ObjD = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjD"), RF_Transient);

	// Validate that redirection creation order doesn't affect the final list of children
	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	// B -> A
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjB);
	// C -> B -> A
	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjC);
	// D -> C -> B -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfC = RedirectionMap.Find(ObjC);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfC);
		CHECK_SUCCESS(ChildrenOfA->Num() == 3);
		CHECK_SUCCESS(ChildrenOfB->Num() == 2);
		CHECK_SUCCESS(ChildrenOfC->Num() == 1);
		CHECK_SUCCESS(Logger.FindRedirection(ObjB) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjC) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjD) == ObjA);
	}

	Logger.Cleanup(World);

	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjC);
	// D -> C
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjB);
	// D -> C -> B
	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	// D -> C -> B -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfC = RedirectionMap.Find(ObjC);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfC);
		CHECK_SUCCESS(ChildrenOfA->Num() == 3);
		CHECK_SUCCESS(ChildrenOfB->Num() == 2);
		CHECK_SUCCESS(ChildrenOfC->Num() == 1);
		CHECK_SUCCESS(Logger.FindRedirection(ObjB) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjC) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjD) == ObjA);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRedirectionsWithinHierarchyTest, "System.Engine.VisualLogger.Redirections.WithinHierarchy", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRedirectionsWithinHierarchyTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);
	FVisualLogger::FOwnerToChildrenRedirectionMap& RedirectionMap = Logger.GetRedirectionMap(World);
	CHECK_SUCCESS(RedirectionMap.Num() == 0);

	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjA"), RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjB"), RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjC"), RF_Transient);
	const UObject* ObjD = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjD"), RF_Transient);
	const UObject* ObjE = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjE"), RF_Transient);

	REDIRECT_OBJECT_TO_VLOG(ObjE, ObjD);
	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjB);
	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjA);
	// E -> D -> B -> A
	//           C -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfD = RedirectionMap.Find(ObjD);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfD);
		CHECK_SUCCESS(ChildrenOfA->Num() == 4);
		CHECK_SUCCESS(ChildrenOfB->Num() == 2);
		CHECK_SUCCESS(ChildrenOfD->Num() == 1);
		CHECK_SUCCESS(Logger.FindRedirection(ObjB) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjC) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjD) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjE) == ObjA);
	}

	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjC);
	//           B -> A
	// E -> D -> C -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfC = RedirectionMap.Find(ObjC);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfD = RedirectionMap.Find(ObjD);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfC);
		CHECK_NOT_NULL(ChildrenOfD);
		CHECK_SUCCESS(ChildrenOfA->Num() == 4);
		CHECK_SUCCESS(ChildrenOfB->Num() == 0);
		CHECK_SUCCESS(ChildrenOfC->Num() == 2);
		CHECK_SUCCESS(ChildrenOfD->Num() == 1);
		CHECK_SUCCESS(Logger.FindRedirection(ObjB) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjC) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjD) == ObjA);
		CHECK_SUCCESS(Logger.FindRedirection(ObjE) == ObjA);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRedirectionsDeepHierarchyToNewParentTest, "System.Engine.VisualLogger.Redirections.DeepHierarchyToNewParent", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRedirectionsDeepHierarchyToNewParentTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);
	FVisualLogger::FOwnerToChildrenRedirectionMap& RedirectionMap = Logger.GetRedirectionMap(World);

	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjA"), RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjB"), RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjC"), RF_Transient);
	const UObject* ObjD = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjD"), RF_Transient);
	const UObject* ObjE = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjE"), RF_Transient);
	const UObject* ObjF = NewObject<AActor>(World->GetCurrentLevel(), TEXT("VLogTestObjF"), RF_Transient);

	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjB);
	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjC);
	REDIRECT_OBJECT_TO_VLOG(ObjE, ObjD);
	// E -> D -> C -> B -> A
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfC = RedirectionMap.Find(ObjC);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfD = RedirectionMap.Find(ObjD);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfC);
		CHECK_NOT_NULL(ChildrenOfD);
		CHECK_SUCCESS(ChildrenOfA->Num() == 4);
		CHECK_SUCCESS(ChildrenOfB->Num() == 3);
		CHECK_SUCCESS(ChildrenOfC->Num() == 2);
		CHECK_SUCCESS(ChildrenOfD->Num() == 1);
	}
	
	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjF);
	// E -> D -> C -> B -> F
	{
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfA = RedirectionMap.Find(ObjA);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfB = RedirectionMap.Find(ObjB);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfC = RedirectionMap.Find(ObjC);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfD = RedirectionMap.Find(ObjD);
		TArray<TWeakObjectPtr<const UObject>>* ChildrenOfF = RedirectionMap.Find(ObjF);
		CHECK_NOT_NULL(ChildrenOfA);
		CHECK_NOT_NULL(ChildrenOfB);
		CHECK_NOT_NULL(ChildrenOfC);
		CHECK_NOT_NULL(ChildrenOfD);
		CHECK_NOT_NULL(ChildrenOfF);
		CHECK_SUCCESS(ChildrenOfA->Num() == 0);
		CHECK_SUCCESS(ChildrenOfF->Num() == 4);
		CHECK_SUCCESS(ChildrenOfB->Num() == 3);
		CHECK_SUCCESS(ChildrenOfC->Num() == 2);
		CHECK_SUCCESS(ChildrenOfD->Num() == 1);
	}

	return true;
}

#if UE_DEBUG_RENDERING_ENABLED

// Covers the API contract of FVisualLogger::SetImmediateRenderObjectFilter / ShouldImmediateRenderForOwner:
// filter-off draws everything, filter-on scopes to the REDIRECT_OBJECT_TO_VLOG trees containing the pushed set, and re-push replaces the prior set.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogImmediateRenderObjectFilterTest, "System.Engine.VisualLogger.ImmediateRender.ObjectFilter", EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogImmediateRenderObjectFilterTest::RunTest(const FString& Parameters)
{
	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FVisualLogger& Logger = FVisualLogger::Get();
	Logger.Cleanup(World);

	// The assertion macros return out of the test on failure; unwind the process-global filter and redirect map on every exit path.
	ON_SCOPE_EXIT
	{
		FVisualLogger::SetImmediateRenderObjectFilter({}, /*bEnabled*/ false);
		Logger.Cleanup(World);
	};

	// Auto-named: ObjA ends this test marked garbage, and a fixed name would collide with the leftover object on a same-session re-run.
	const UObject* ObjA = NewObject<AActor>(World->GetCurrentLevel(), NAME_None, RF_Transient);
	const UObject* ObjB = NewObject<AActor>(World->GetCurrentLevel(), NAME_None, RF_Transient);
	const UObject* ObjC = NewObject<AActor>(World->GetCurrentLevel(), NAME_None, RF_Transient);

	// Filter disabled: every owner (and nullptr) draws.
	FVisualLogger::SetImmediateRenderObjectFilter({}, /*bEnabled*/ false);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(nullptr));

	// Filter enabled on A only. B and C are unrelated; nullptr is dropped.
	const TNotNull<const UObject*> Selection[] = { ObjA };
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(Selection), /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(ObjC));
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(nullptr));

	// Redirect chain C -> B -> A: selecting A publisher-expands downward so B and C both pass.
	REDIRECT_OBJECT_TO_VLOG(ObjB, ObjA);
	REDIRECT_OBJECT_TO_VLOG(ObjC, ObjB);
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(Selection), /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjC));

	// Same chain, selecting the leaf C. One timeline holds A's, B's and C's entries, so all three have to be covered.
	// B in particular is covered without being selected and without being C's terminal owner: it merely shares that owner.
	const TNotNull<const UObject*> LeafSelection[] = { ObjC };
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(LeafSelection), /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjC));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));

	// A sibling redirecting straight to A shares the same timeline, so selecting the leaf C covers it as well.
	const UObject* ObjD = NewObject<AActor>(World->GetCurrentLevel(), NAME_None, RF_Transient);
	REDIRECT_OBJECT_TO_VLOG(ObjD, ObjA);
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(LeafSelection), /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjD));

	// An object in no chain at all is still excluded, so the expansion has not degenerated into drawing everything.
	const UObject* ObjE = NewObject<AActor>(World->GetCurrentLevel(), NAME_None, RF_Transient);
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(LeafSelection), /*bEnabled*/ true);
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(ObjE));

	// Empty allow-set with bEnabled=true collapses to disabled per the setter contract.
	FVisualLogger::SetImmediateRenderObjectFilter({}, /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));

	// Killing the terminal owner clips the tree to its live portion: C's owner walk stops at B, so selecting C covers B and C only.
	// D files under itself once A is gone, exactly what replay draws; MarkAsGarbage is not undone, so this destructive case stays last.
	const_cast<UObject*>(ObjA)->MarkAsGarbage();
	FVisualLogger::SetImmediateRenderObjectFilter(MakeArrayView(LeafSelection), /*bEnabled*/ true);
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjC));
	CHECK_SUCCESS(FVisualLogger::ShouldImmediateRenderForOwner(ObjB));
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(ObjA));
	CHECK_FAIL(FVisualLogger::ShouldImmediateRenderForOwner(ObjD));

	return true;
}

// Verifies programmatic display-state mutators seed missing rows from the live filter registry instead of struct defaults.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogDisplayStateSeedingTest
	, "System.Engine.VisualLogger.ImmediateRender.DisplayStateSeeding"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogDisplayStateSeedingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VisualLogger;

	UVisualLoggerUserSettings* UserSettings = GetMutableDefault<UVisualLoggerUserSettings>();

	const TMap<FName, FVisualLoggerCategoryDisplayState> SavedDisplayStates = UserSettings->DisplayCategoryStates;
	TArray<TPair<FName, uint32>> SavedRegistry;
	FVisualLogger::SnapshotCategoryFilters(SavedRegistry);

	ON_SCOPE_EXIT
	{
		UserSettings->DisplayCategoryStates = SavedDisplayStates;
		FVisualLogger::ResetAllCategoryFiltersToDefault();
		for (const TPair<FName, uint32>& Row : SavedRegistry)
		{
			FVisualLogger::ApplyFilterToCategory(Row.Key, Row.Value, static_cast<uint16>(EFilterField::All));
		}
		UserSettings->SaveConfig();
	};

	const FString RunToken = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const auto MakeCategory = [&RunToken](const TCHAR* Suffix) -> FName
	{
		return FName(*FString::Printf(TEXT("LogVLogDisplaySeedTest_%s_%s"), *RunToken, Suffix));
	};

	const auto ExecuteConsoleCommand = [](const TCHAR* CommandName, const TCHAR* Arg) -> bool
	{
		IConsoleObject* ConsoleObj = IConsoleManager::Get().FindConsoleObject(CommandName);
		IConsoleCommand* ConsoleCmd = ConsoleObj ? ConsoleObj->AsCommand() : nullptr;
		if (!ConsoleCmd)
		{
			return false;
		}
		FOutputDeviceNull NullOut;
		return ConsoleCmd->Execute({ FString(Arg) }, nullptr, NullOut);
	};

	// SetCategoryRenderingVerbosity on a category with no display entry keeps bShouldRender false across ApplySettings.
	{
		const FName Category = MakeCategory(TEXT("Verbosity"));
		uint32 PackedWord = 0;
		CHECK_FAIL(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		CHECK_SUCCESS(UserSettings->FindCategoryDisplayState(Category) == nullptr);

		UserSettings->SetCategoryRenderingVerbosity(Category, ELogVerbosity::Warning, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRender);
		CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(State->bRenderLabel);

		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState LiveState(PackedWord);
		CHECK_FAIL(LiveState.ShouldRender());
		CHECK_SUCCESS(LiveState.GetRenderingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(LiveState.ShouldRenderLabel());

		UserSettings->ApplySettings();
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_FAIL(PostApplyState.ShouldRender());
		CHECK_SUCCESS(PostApplyState.GetRenderingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(PostApplyState.ShouldRenderLabel());
	}

	// SetCategoryShouldRenderLabel on a category with no display entry keeps bShouldRender false and verbosity at All.
	{
		const FName Category = MakeCategory(TEXT("Label"));
		UserSettings->SetCategoryShouldRenderLabel(Category, true, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRender);
		CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::All);
		CHECK_SUCCESS(State->bRenderLabel);

		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState LiveState(PackedWord);
		CHECK_FAIL(LiveState.ShouldRender());
		CHECK_SUCCESS(LiveState.GetRenderingMaxVerbosity() == ELogVerbosity::All);
		CHECK_SUCCESS(LiveState.ShouldRenderLabel());

		UserSettings->ApplySettings();
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		CHECK_FAIL(FCategoryFilterPackedState(PackedWord).ShouldRender());
	}

	// SetCategoryShouldRender on an unregistered category seeds RenderingMaxVerbosity from DefaultWord (All), not Display.
	{
		const FName Category = MakeCategory(TEXT("RenderFresh"));
		UserSettings->SetCategoryShouldRender(Category, true, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
		CHECK_NOT_NULL(State);
		CHECK_SUCCESS(State->bShouldRender);
		CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::All);
		CHECK_FAIL(State->bRenderLabel);

		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState LiveState(PackedWord);
		CHECK_SUCCESS(LiveState.ShouldRender());
		CHECK_SUCCESS(LiveState.GetRenderingMaxVerbosity() == ELogVerbosity::All);
		CHECK_FAIL(LiveState.ShouldRenderLabel());
	}

	// SetCategoryShouldRender on a registered category preserves its live verbosity and label bit.
	{
		const FName Category = MakeCategory(TEXT("RenderSeeded"));
		FVisualLogger::SetCategoryRenderingVerbosity(Category, ELogVerbosity::Error);
		FVisualLogger::SetCategoryRenderLabel(Category, true);
		CHECK_SUCCESS(UserSettings->FindCategoryDisplayState(Category) == nullptr);

		UserSettings->SetCategoryShouldRender(Category, true, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
		CHECK_NOT_NULL(State);
		CHECK_SUCCESS(State->bShouldRender);
		CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Error);
		CHECK_SUCCESS(State->bRenderLabel);

		UserSettings->ApplySettings();
		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_SUCCESS(PostApplyState.ShouldRender());
		CHECK_SUCCESS(PostApplyState.GetRenderingMaxVerbosity() == ELogVerbosity::Error);
		CHECK_SUCCESS(PostApplyState.ShouldRenderLabel());
	}

	// Existing display entry preserves its untouched fields even when the live registry diverges.
	{
		const FName Category = MakeCategory(TEXT("Existing"));
		UserSettings->SetCategoryShouldRender(Category, true, /*bSaveConfig=*/false);
		UserSettings->SetCategoryShouldRenderLabel(Category, true, /*bSaveConfig=*/false);
		FVisualLogger::SetCategoryRenderLabel(Category, false);
		UserSettings->SetCategoryRenderingVerbosity(Category, ELogVerbosity::Verbose, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
		CHECK_NOT_NULL(State);
		CHECK_SUCCESS(State->bShouldRender);
		CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Verbose);
		CHECK_SUCCESS(State->bRenderLabel);
	}

	// Bulk console commands seed missing rows from live registry state while preserving existing rows.
	{
		const FName Category = MakeCategory(TEXT("Bulk"));
		const FName ExistingBulk = MakeCategory(TEXT("BulkExisting"));
		FCategoryFilterRegistry::Get().ResolveOrRegisterFilter(Category, ELogVerbosity::Log);
		CHECK_SUCCESS(UserSettings->FindCategoryDisplayState(Category) == nullptr);

		UserSettings->SetCategoryShouldRender(ExistingBulk, true, /*bSaveConfig=*/false);
		UserSettings->SetCategoryShouldRenderLabel(ExistingBulk, true, /*bSaveConfig=*/false);
		FVisualLogger::SetCategoryRenderLabel(ExistingBulk, false);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRenderVerbosity"), TEXT("Warning")));
		{
			const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
			CHECK_NOT_NULL(State);
			CHECK_FAIL(State->bShouldRender);
			CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Warning);
			CHECK_FAIL(State->bRenderLabel);

			const FVisualLoggerCategoryDisplayState* ExistingState = UserSettings->FindCategoryDisplayState(ExistingBulk);
			CHECK_NOT_NULL(ExistingState);
			CHECK_SUCCESS(ExistingState->bShouldRender);
			CHECK_SUCCESS(ExistingState->GetRenderingMaxVerbosity() == ELogVerbosity::Warning);
			CHECK_SUCCESS(ExistingState->bRenderLabel);

			UserSettings->ApplySettings();
			uint32 PackedWord = 0;
			CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
			CHECK_FAIL(FCategoryFilterPackedState(PackedWord).ShouldRender());
		}

		UserSettings->DisplayCategoryStates.Remove(Category);
		FVisualLogger::SetCategoryShouldRender(Category, false);
		FVisualLogger::SetCategoryRenderingVerbosity(Category, ELogVerbosity::Log);
		FVisualLogger::SetCategoryRenderLabel(Category, false);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRenderLabels"), TEXT("1")));
		{
			const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
			CHECK_NOT_NULL(State);
			CHECK_FAIL(State->bShouldRender);
			CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Log);
			CHECK_SUCCESS(State->bRenderLabel);

			UserSettings->ApplySettings();
			uint32 PackedWord = 0;
			CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
			CHECK_FAIL(FCategoryFilterPackedState(PackedWord).ShouldRender());
		}

		UserSettings->DisplayCategoryStates.Remove(Category);
		FVisualLogger::SetCategoryShouldRender(Category, false);
		FVisualLogger::SetCategoryRenderingVerbosity(Category, ELogVerbosity::Error);
		FVisualLogger::SetCategoryRenderLabel(Category, true);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRender"), TEXT("1")));
		{
			const FVisualLoggerCategoryDisplayState* State = UserSettings->FindCategoryDisplayState(Category);
			CHECK_NOT_NULL(State);
			CHECK_SUCCESS(State->bShouldRender);
			CHECK_SUCCESS(State->GetRenderingMaxVerbosity() == ELogVerbosity::Error);
			CHECK_SUCCESS(State->bRenderLabel);
		}
	}

	return true;
}

#endif // UE_DEBUG_RENDERING_ENABLED

#if UE_DEBUG_RECORDING_ENABLED

// Verifies programmatic recording-state mutators seed missing user-override rows from live filter state instead of struct defaults.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogRecordingStateSeedingTest
	, "System.Engine.VisualLogger.Recording.RecordingStateSeeding"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogRecordingStateSeedingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VisualLogger;

	UVisualLoggerUserSettings* UserSettings = GetMutableDefault<UVisualLoggerUserSettings>();
	UVisualLoggerSettings* ProjectSettings = GetMutableDefault<UVisualLoggerSettings>();

	const TMap<FName, FVisualLoggerCategoryRecordingState> SavedRecordingStates = UserSettings->RecordingCategoryStates;
	const TMap<FName, FVisualLoggerCategoryRecordingState> SavedProjectDefaults = ProjectSettings->DefaultRecordingStates;
	TArray<TPair<FName, uint32>> SavedRegistry;
	FVisualLogger::SnapshotCategoryFilters(SavedRegistry);

	ON_SCOPE_EXIT
	{
		UserSettings->RecordingCategoryStates = SavedRecordingStates;
		ProjectSettings->DefaultRecordingStates = SavedProjectDefaults;
		FVisualLogger::ResetAllCategoryFiltersToDefault();
		for (const TPair<FName, uint32>& Row : SavedRegistry)
		{
			FVisualLogger::ApplyFilterToCategory(Row.Key, Row.Value, static_cast<uint16>(EFilterField::All));
		}
		UserSettings->SaveConfig();
	};

	const FString RunToken = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const auto MakeCategory = [&RunToken](const TCHAR* Suffix) -> FName
	{
		return FName(*FString::Printf(TEXT("LogVLogRecordSeedTest_%s_%s"), *RunToken, Suffix));
	};

	const auto ExecuteConsoleCommand = [](const TCHAR* CommandName, const TCHAR* Arg) -> bool
	{
		IConsoleObject* ConsoleObj = IConsoleManager::Get().FindConsoleObject(CommandName);
		IConsoleCommand* ConsoleCmd = ConsoleObj ? ConsoleObj->AsCommand() : nullptr;
		if (!ConsoleCmd)
		{
			return false;
		}
		FOutputDeviceNull NullOut;
		return ConsoleCmd->Execute({ FString(Arg) }, nullptr, NullOut);
	};

	// SetCategoryRecordingVerbosity on a category with a project default keeps bShouldRecord and bRecordLabel false across ApplySettings.
	{
		const FName Category = MakeCategory(TEXT("Verbosity"));
		FVisualLoggerCategoryRecordingState ProjectDefault;
		ProjectDefault.bShouldRecord = false;
		ProjectDefault.SetRecordingMaxVerbosity(ELogVerbosity::Display);
		ProjectDefault.bRecordLabel = false;
		ProjectSettings->DefaultRecordingStates.Add(Category, ProjectDefault);
		UserSettings->ApplySettings();
		CHECK_SUCCESS(UserSettings->FindCategoryRecordingState(Category) == nullptr);

		UserSettings->SetCategoryRecordingVerbosity(Category, ELogVerbosity::Warning, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRecord);
		CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(State->bRecordLabel);

		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState LiveState(PackedWord);
		CHECK_FAIL(LiveState.ShouldRecord());
		CHECK_SUCCESS(LiveState.GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(LiveState.ShouldRecordLabel());

		UserSettings->ApplySettings();
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_FAIL(PostApplyState.ShouldRecord());
		CHECK_SUCCESS(PostApplyState.GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(PostApplyState.ShouldRecordLabel());
	}

	// Unregistered project default (before ApplySettings) seeds both the new user row and the live registry.
	{
		const FName Category = MakeCategory(TEXT("UnregisteredProjectDefault"));
		FVisualLoggerCategoryRecordingState ProjectDefault;
		ProjectDefault.bShouldRecord = false;
		ProjectDefault.SetRecordingMaxVerbosity(ELogVerbosity::Display);
		ProjectDefault.bRecordLabel = false;
		ProjectSettings->DefaultRecordingStates.Add(Category, ProjectDefault);

		uint32 PackedWord = 0;
		CHECK_FAIL(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		CHECK_SUCCESS(UserSettings->FindCategoryRecordingState(Category) == nullptr);

		UserSettings->SetCategoryRecordingVerbosity(Category, ELogVerbosity::Warning, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRecord);
		CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(State->bRecordLabel);

		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState LiveState(PackedWord);
		CHECK_FAIL(LiveState.ShouldRecord());
		CHECK_SUCCESS(LiveState.GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(LiveState.ShouldRecordLabel());

		UserSettings->ApplySettings();
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_FAIL(PostApplyState.ShouldRecord());
		CHECK_SUCCESS(PostApplyState.GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(PostApplyState.ShouldRecordLabel());
	}

	// SetCategoryShouldRecordLabel on a category with a project default keeps bShouldRecord false and preserves project verbosity.
	{
		const FName Category = MakeCategory(TEXT("Label"));
		FVisualLoggerCategoryRecordingState ProjectDefault;
		ProjectDefault.bShouldRecord = false;
		ProjectDefault.SetRecordingMaxVerbosity(ELogVerbosity::Error);
		ProjectDefault.bRecordLabel = true;
		ProjectSettings->DefaultRecordingStates.Add(Category, ProjectDefault);
		UserSettings->ApplySettings();
		CHECK_SUCCESS(UserSettings->FindCategoryRecordingState(Category) == nullptr);

		UserSettings->SetCategoryShouldRecordLabel(Category, false, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRecord);
		CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Error);
		CHECK_FAIL(State->bRecordLabel);

		UserSettings->ApplySettings();
		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_FAIL(PostApplyState.ShouldRecord());
		CHECK_SUCCESS(PostApplyState.GetRecordingMaxVerbosity() == ELogVerbosity::Error);
		CHECK_FAIL(PostApplyState.ShouldRecordLabel());
	}

	// SetCategoryShouldRecord on a registered category preserves its seeded verbosity and live label bit.
	{
		const FName Category = MakeCategory(TEXT("RecordSeeded"));
		FCategoryFilterRegistry::Get().ResolveOrRegisterFilter(Category, ELogVerbosity::Warning);
		FVisualLogger::SetCategoryRecordLabel(Category, false);
		CHECK_SUCCESS(UserSettings->FindCategoryRecordingState(Category) == nullptr);

		UserSettings->SetCategoryShouldRecord(Category, false, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRecord);
		CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(State->bRecordLabel);

		UserSettings->ApplySettings();
		uint32 PackedWord = 0;
		CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
		const FCategoryFilterPackedState PostApplyState(PackedWord);
		CHECK_FAIL(PostApplyState.ShouldRecord());
		CHECK_SUCCESS(PostApplyState.GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
		CHECK_FAIL(PostApplyState.ShouldRecordLabel());
	}

	// Existing recording entry preserves its untouched fields even when the live registry diverges.
	{
		const FName Category = MakeCategory(TEXT("Existing"));
		UserSettings->SetCategoryShouldRecord(Category, false, /*bSaveConfig=*/false);
		UserSettings->SetCategoryShouldRecordLabel(Category, false, /*bSaveConfig=*/false);
		FVisualLogger::SetCategoryRecordLabel(Category, true);
		UserSettings->SetCategoryRecordingVerbosity(Category, ELogVerbosity::Verbose, /*bSaveConfig=*/false);

		const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
		CHECK_NOT_NULL(State);
		CHECK_FAIL(State->bShouldRecord);
		CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Verbose);
		CHECK_FAIL(State->bRecordLabel);
	}

	// Bulk console commands seed missing recording rows from live registry state while preserving existing rows.
	{
		const FName Category = MakeCategory(TEXT("Bulk"));
		const FName ExistingBulk = MakeCategory(TEXT("BulkExisting"));

		FVisualLoggerCategoryRecordingState ProjectDefault;
		ProjectDefault.bShouldRecord = false;
		ProjectDefault.SetRecordingMaxVerbosity(ELogVerbosity::Log);
		ProjectDefault.bRecordLabel = false;
		ProjectSettings->DefaultRecordingStates.Add(Category, ProjectDefault);
		UserSettings->ApplySettings();
		CHECK_SUCCESS(UserSettings->FindCategoryRecordingState(Category) == nullptr);

		UserSettings->SetCategoryShouldRecord(ExistingBulk, false, /*bSaveConfig=*/false);
		UserSettings->SetCategoryShouldRecordLabel(ExistingBulk, false, /*bSaveConfig=*/false);
		FVisualLogger::SetCategoryRecordLabel(ExistingBulk, true);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRecordVerbosity"), TEXT("Warning")));
		{
			const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
			CHECK_NOT_NULL(State);
			CHECK_FAIL(State->bShouldRecord);
			CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
			CHECK_FAIL(State->bRecordLabel);

			const FVisualLoggerCategoryRecordingState* ExistingState = UserSettings->FindCategoryRecordingState(ExistingBulk);
			CHECK_NOT_NULL(ExistingState);
			CHECK_FAIL(ExistingState->bShouldRecord);
			CHECK_SUCCESS(ExistingState->GetRecordingMaxVerbosity() == ELogVerbosity::Warning);
			CHECK_FAIL(ExistingState->bRecordLabel);

			UserSettings->ApplySettings();
			uint32 PackedWord = 0;
			CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
			CHECK_FAIL(FCategoryFilterPackedState(PackedWord).ShouldRecord());
		}

		UserSettings->RecordingCategoryStates.Remove(Category);
		FVisualLogger::SetCategoryShouldRecord(Category, false);
		FVisualLogger::SetCategoryRecordingVerbosity(Category, ELogVerbosity::Log);
		FVisualLogger::SetCategoryRecordLabel(Category, false);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRecordLabels"), TEXT("1")));
		{
			const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
			CHECK_NOT_NULL(State);
			CHECK_FAIL(State->bShouldRecord);
			CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Log);
			CHECK_SUCCESS(State->bRecordLabel);

			UserSettings->ApplySettings();
			uint32 PackedWord = 0;
			CHECK_SUCCESS(FVisualLogger::ReadCategoryFilterPackedState(Category, PackedWord));
			CHECK_FAIL(FCategoryFilterPackedState(PackedWord).ShouldRecord());
		}

		UserSettings->RecordingCategoryStates.Remove(Category);
		FVisualLogger::SetCategoryShouldRecord(Category, false);
		FVisualLogger::SetCategoryRecordingVerbosity(Category, ELogVerbosity::Error);
		FVisualLogger::SetCategoryRecordLabel(Category, false);

		CHECK_SUCCESS(ExecuteConsoleCommand(TEXT("vislog.filter.setAllRecord"), TEXT("1")));
		{
			const FVisualLoggerCategoryRecordingState* State = UserSettings->FindCategoryRecordingState(Category);
			CHECK_NOT_NULL(State);
			CHECK_SUCCESS(State->bShouldRecord);
			CHECK_SUCCESS(State->GetRecordingMaxVerbosity() == ELogVerbosity::Error);
			CHECK_FAIL(State->bRecordLabel);
		}
	}

	return true;
}

#endif // UE_DEBUG_RECORDING_ENABLED

namespace UE::VisualLogger::Tests
{
	// The message Func raised through RaiseScriptError, empty when it raised nothing.
	FString CaptureRaise(TFunctionRef<void()> Func)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext([&Func]() { Func(); });
		return Capture.GetCapturedMessage();
	}

	// Entries of a .bvlog file; empty when it cannot be opened.
	TArray<FVisualLogDevice::FVisualLogEntryItem> ReadLogFile(const FString& Path)
	{
		TArray<FVisualLogDevice::FVisualLogEntryItem> Items;
		if (TUniquePtr<FArchive> Reader{ IFileManager::Get().CreateFileReader(*Path) })
		{
			FVisualLoggerHelpers::Serialize(*Reader, Items);
		}
		return Items;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogScriptRecordingStateTest, "System.Engine.VisualLogger.Scripting.Recording state follows EnableRecording"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogScriptRecordingStateTest::RunTest(const FString& Parameters)
{
	FTestDeviceContext<FVisualLoggerTestDevice> Context;

	UVisualLoggerKismetLibrary::EnableRecording(true);
	FVisualLoggerRecordingState State = UVisualLoggerRecordingLibrary::GetRecordingState();
	CHECK_SUCCESS(State.bIsRecording);
	CHECK_SUCCESS(State.bIsRecordingSupported);
	CHECK_FAIL(State.bIsRecordingToFile);
	CHECK_FAIL(State.bIsLoggingDisabled);
	CHECK_SUCCESS(State.bUseUniqueLogNames == FVisualLogger::Get().IsUsingUniqueNames());

	UVisualLoggerKismetLibrary::EnableRecording(false);
	State = UVisualLoggerRecordingLibrary::GetRecordingState();
	CHECK_FAIL(State.bIsRecording);

	GEngine->bDisableAILogging = true;
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsLoggingDisabled);
	GEngine->bDisableAILogging = false;

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogScriptFileRecordingTest
	, "System.Engine.VisualLogger.Scripting.File recording keeps the entries of the stopping tick"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogScriptFileRecordingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VisualLogger::Tests;

	UWorld* World = GetSimpleEngineAutomationTestWorld(GetTestFlags());
	CHECK_NOT_NULL(World);

	FTestDeviceContext<FVisualLoggerTestDevice> Context;
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogVisual, ELogVerbosity::Log);

	UVisualLoggerRecordingLibrary::StartRecordingToFile();
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecording);
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToFile);

	UE_VLOG(World, LogVisual, Log, TEXT("Written in the tick that stops the file"));
	const FVisualLoggerFileRecordingResult Result = UVisualLoggerRecordingLibrary::StopRecordingToFile();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Result.FilePath, /*RequireExists*/ false);
	};
	CHECK_SUCCESS(Result.bFileWritten);
	CHECK_SUCCESS(FPaths::FileExists(Result.FilePath));
#if PLATFORM_DESKTOP
	// FPaths::IsRelative recognises only drive and slash roots, which some other platforms' full paths do not start with
	CHECK_SUCCESS(FPaths::IsRelative(Result.FilePath) == false);
#endif // PLATFORM_DESKTOP
	CHECK_SUCCESS(ReadLogFile(Result.FilePath).Num() == 1);
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().LastSavedFilePath == Result.FilePath);
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecording);
	CHECK_FAIL(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToFile);

	// nothing recorded: the device deletes the file and reports so, and the earlier file is no longer the last saved one
	UVisualLoggerRecordingLibrary::StartRecordingToFile();
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().LastSavedFilePath.IsEmpty());
	const FVisualLoggerFileRecordingResult EmptyResult = UVisualLoggerRecordingLibrary::StopRecordingToFile();
	CHECK_FAIL(EmptyResult.bFileWritten);
	CHECK_SUCCESS(EmptyResult.FilePath.IsEmpty());
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().LastSavedFilePath.IsEmpty());

	return true;
}

// without WITH_EDITOR, RaiseScriptError logs or does nothing instead of throwing a script exception, so there is nothing to capture
#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogScriptRecordingRaisesTest, "System.Engine.VisualLogger.Scripting.Recording control raises on misuse"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogScriptRecordingRaisesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VisualLogger::Tests;

	FTestDeviceContext<FVisualLoggerTestDevice> Context;

	CHECK_SUCCESS(CaptureRaise([]() { UVisualLoggerRecordingLibrary::StopRecordingToFile(); }).Contains(TEXT("no file recording")));
	CHECK_SUCCESS(CaptureRaise([]() { UVisualLoggerRecordingLibrary::FlushRecording(); }).Contains(TEXT("not recording")));

	GEngine->bDisableAILogging = true;
	CHECK_SUCCESS(CaptureRaise([]() { UVisualLoggerRecordingLibrary::StartRecordingToFile(); }).Contains(TEXT("disabled")));
	GEngine->bDisableAILogging = false;
	CHECK_FAIL(FVisualLogger::Get().IsRecordingToFile());

	UVisualLoggerRecordingLibrary::StartRecordingToFile();
	CHECK_SUCCESS(CaptureRaise([]() { UVisualLoggerRecordingLibrary::StartRecordingToFile(); }).Contains(TEXT("already running")));
	CHECK_SUCCESS(CaptureRaise([]() { UVisualLoggerRecordingLibrary::FlushRecording(); }).IsEmpty());
	UVisualLoggerRecordingLibrary::StopRecordingToFile();

	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogScriptTraceFlagTest, "System.Engine.VisualLogger.Scripting.Trace recording flag round trips"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogScriptTraceFlagTest::RunTest(const FString& Parameters)
{
	FTestDeviceContext<FVisualLoggerTestDevice> Context;
	const bool bWasRecordingToTrace = FVisualLogger::Get().IsRecordingToTrace();
	ON_SCOPE_EXIT
	{
		FVisualLogger::Get().SetIsRecordingToTrace(bWasRecordingToTrace);
	};

	UVisualLoggerRecordingLibrary::SetRecordingToTrace(true);
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToTrace);
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecording);
	UVisualLoggerRecordingLibrary::SetRecordingToTrace(false);
	CHECK_FAIL(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToTrace);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogScriptTraceSurvivesFileStopTest
	, "System.Engine.VisualLogger.Scripting.Trace recording survives a file recording stop"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogScriptTraceSurvivesFileStopTest::RunTest(const FString& Parameters)
{
	FTestDeviceContext<FVisualLoggerTestDevice> Context;
	const bool bWasRecordingToTrace = FVisualLogger::Get().IsRecordingToTrace();
	ON_SCOPE_EXIT
	{
		FVisualLogger::Get().SetIsRecordingToTrace(bWasRecordingToTrace);
	};

	UVisualLoggerRecordingLibrary::SetRecordingToTrace(true);
	UVisualLoggerRecordingLibrary::StartRecordingToFile();
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToFile);
	const FVisualLoggerFileRecordingResult Result = UVisualLoggerRecordingLibrary::StopRecordingToFile();
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Result.FilePath, /*RequireExists*/ false);
	};
	CHECK_SUCCESS(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToTrace);
#if OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED
	CHECK_SUCCESS(FVisualLoggerTraceDevice::IsTraceChannelEnabled());
#endif // OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED
	CHECK_FAIL(UVisualLoggerRecordingLibrary::GetRecordingState().bIsRecordingToFile);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVisualLogTraceSurvivesEngineFileStopTest
	, "System.Engine.VisualLogger.Trace recording survives the engine's file recording stops"
	, EAutomationTestFlags::ClientContext | EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVisualLogTraceSurvivesEngineFileStopTest::RunTest(const FString& Parameters)
{
	FTestDeviceContext<FVisualLoggerTestDevice> Context;
	FVisualLogger& Logger = FVisualLogger::Get();
	const bool bWasRecordingToTrace = Logger.IsRecordingToTrace();
	ON_SCOPE_EXIT
	{
		Logger.SetIsRecordingToTrace(bWasRecordingToTrace);
	};
	const auto DeleteLastSavedFile = []()
	{
		const FString LastSavedFilePath = FVisualLoggerBinaryFileDevice::Get().GetLastSavedFilePath();
		if (!LastSavedFilePath.IsEmpty())
		{
			IFileManager::Get().Delete(*LastSavedFilePath, /*RequireExists*/ false);
		}
	};

	Logger.SetIsRecordingToTrace(true);
	Logger.SetIsRecordingToFile(true);
	Logger.SetIsRecordingToFile(false);
	DeleteLastSavedFile();
	CHECK_SUCCESS(Logger.IsRecordingToTrace());
#if OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED
	CHECK_SUCCESS(FVisualLoggerTraceDevice::IsTraceChannelEnabled());
#endif // OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED

	// SetIsRecording(false) stops a running file recording through SetIsRecordingToFile(false)
	Logger.SetIsRecordingToFile(true);
	Logger.SetIsRecording(false);
	DeleteLastSavedFile();
	CHECK_FAIL(Logger.IsRecordingToFile());
	CHECK_SUCCESS(Logger.IsRecordingToTrace());
#if OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED
	CHECK_SUCCESS(FVisualLoggerTraceDevice::IsTraceChannelEnabled());
#endif // OBJECT_TRACE_ENABLED && UE_TRACE_MINIMAL_ENABLED

	return true;
}

#undef CHECK_SUCCESS
#undef CHECK_FAIL

#endif // UE_DEBUG_RECORDING_USING_VLOG
