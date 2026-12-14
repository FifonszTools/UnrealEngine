// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreGlobals.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/World.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityHandle.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityManagerStorage.h"
#include "Mass/ExecutionContext.h"
#include "MassSignalSubsystem.h"
#include "MassSignalTypes.h"
#include "Misc/CString.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "Templates/SharedPointer.h"
#include "Tickable.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::Mass::Signals::Tests
{

/** An entity manager with no world, a signal subsystem that is in no world and not initialized, and a command buffer the test flushes. */
struct FDeferredSignalFixture
{
	const FName SignalName = FName("MassSignalDeferredTestSignal");
	const FMassEntityHandle Entity = FMassEntityHandle(1, 1);

	TSharedRef<FMassEntityManager> EntityManager = MakeShared<FMassEntityManager>();
	TSharedPtr<FMassCommandBuffer> CommandBuffer = MakeShared<FMassCommandBuffer>();
	TStrongObjectPtr<UMassSignalSubsystem> SignalSubsystem = TStrongObjectPtr(NewObject<UMassSignalSubsystem>(GetTransientPackage()));
	FDelegateHandle SignalHandle;
	int32 NumEntitiesSignaled = 0;

	FDeferredSignalFixture()
	{
		FMassEntityManagerStorageInitParams InitializationParams;
		InitializationParams.Emplace<FMassEntityManager_InitParams_Concurrent>();
		EntityManager->Initialize(InitializationParams);
		SignalHandle = SignalSubsystem->GetSignalDelegateByName(SignalName).AddLambda([this](FName, TConstArrayView<FMassEntityHandle> Entities)
		{
			NumEntitiesSignaled += Entities.Num();
		});
	}

	~FDeferredSignalFixture()
	{
		// a test that returns early leaves its commands in the buffer, which is expected to be empty when destroyed
		EntityManager->FlushCommands(CommandBuffer);
		SignalSubsystem->GetSignalDelegateByName(SignalName).Remove(SignalHandle);
		SignalSubsystem->MarkAsGarbage();
		EntityManager->Deinitialize();
	}

	FMassExecutionContext MakeContext() const
	{
		FMassExecutionContext Context(*EntityManager);
		Context.SetDeferredCommandBuffer(CommandBuffer);
		return Context;
	}
};

/** Counts the deferred signals LogMassSignals reports as dropped while the counter exists. */
struct FDroppedSignalLogCounter : FOutputDevice
{
	int32 NumDropped = 0;

	FDroppedSignalLogCounter()
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FDroppedSignalLogCounter() override
	{
		GLog->RemoveOutputDevice(this);
	}

	/** An output device that cannot be used on multiple threads is handed its lines later, by the thread that owns the log. */
	virtual bool CanBeUsedOnMultipleThreads() const override
	{
		return true;
	}

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		if (IsInGameThread() && Category == LogMassSignals.GetCategoryName() && FCString::Strstr(Message, TEXT("dropped")) != nullptr)
		{
			++NumDropped;
		}
	}
};

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassSignalDeferredSubsystemOutsideManagerWorldTest
	, "System.Engine.Mass.MassSignals.Deferred.SubsystemOutsideManagerWorld"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassSignalDeferredSubsystemOutsideManagerWorldTest::RunTest(const FString& Parameters)
{
	FDeferredSignalFixture Fixture;
	FMassExecutionContext Context = Fixture.MakeContext();

	Fixture.SignalSubsystem->SignalEntityDeferred(Context, Fixture.SignalName, Fixture.Entity);
	UTEST_EQUAL(TEXT("A deferred signal is not expected to be raised before its command is flushed"), Fixture.NumEntitiesSignaled, 0);

	Fixture.EntityManager->FlushCommands(Fixture.CommandBuffer);
	UTEST_EQUAL(TEXT("The signal is expected to be raised by the subsystem it was deferred on"), Fixture.NumEntitiesSignaled, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassSignalDeferredDestroyedSubsystemTest, "System.Engine.Mass.MassSignals.Deferred.DestroyedSubsystem"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassSignalDeferredDestroyedSubsystemTest::RunTest(const FString& Parameters)
{
	FDeferredSignalFixture Fixture;
	FMassExecutionContext Context = Fixture.MakeContext();

	Fixture.SignalSubsystem->SignalEntityDeferred(Context, Fixture.SignalName, Fixture.Entity);
	Fixture.SignalSubsystem->DelaySignalEntityDeferred(Context, Fixture.SignalName, Fixture.Entity, /*DelayInSeconds=*/0.f);
	Fixture.SignalSubsystem->MarkAsGarbage();

	FDroppedSignalLogCounter DroppedSignals;
	Fixture.EntityManager->FlushCommands(Fixture.CommandBuffer);
	UTEST_EQUAL(TEXT("A destroyed subsystem is not expected to raise a signal deferred on it"), Fixture.NumEntitiesSignaled, 0);
	UTEST_EQUAL(TEXT("Both signals deferred on the destroyed subsystem are expected to be logged as dropped"), DroppedSignals.NumDropped, 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassSignalDeferredDelayNotInitializedSubsystemTest
	, "System.Engine.Mass.MassSignals.Deferred.Delay.NotInitializedSubsystem"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassSignalDeferredDelayNotInitializedSubsystemTest::RunTest(const FString& Parameters)
{
	FDeferredSignalFixture Fixture;
	FMassExecutionContext Context = Fixture.MakeContext();

	Fixture.SignalSubsystem->DelaySignalEntityDeferred(Context, Fixture.SignalName, Fixture.Entity, /*DelayInSeconds=*/1.f);

	// the delay is timed with the world the subsystem is initialized in
	FDroppedSignalLogCounter DroppedSignals;
	Fixture.EntityManager->FlushCommands(Fixture.CommandBuffer);
	UTEST_EQUAL(TEXT("The delayed signal deferred on a subsystem that is not initialized is expected to be logged as dropped")
		, DroppedSignals.NumDropped, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassSignalDeferredDelayInitializedSubsystemTest
	, "System.Engine.Mass.MassSignals.Deferred.Delay.InitializedSubsystem"
	, EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FMassSignalDeferredDelayInitializedSubsystemTest::RunTest(const FString& Parameters)
{
	FDeferredSignalFixture Fixture;
	FMassExecutionContext Context = Fixture.MakeContext();

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld=*/false);
	UTEST_NOT_NULL(TEXT("The test world"), World);
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(/*bInformEngineOfWorld=*/false);
	};
	UMassSignalSubsystem* WorldSignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The signal subsystem of the test world"), WorldSignalSubsystem);

	int32 NumEntitiesSignaled = 0;
	const FDelegateHandle SignalHandle = WorldSignalSubsystem->GetSignalDelegateByName(Fixture.SignalName).AddLambda(
		[&NumEntitiesSignaled](FName, TConstArrayView<FMassEntityHandle> Entities)
	{
		NumEntitiesSignaled += Entities.Num();
	});
	ON_SCOPE_EXIT
	{
		WorldSignalSubsystem->GetSignalDelegateByName(Fixture.SignalName).Remove(SignalHandle);
	};

	WorldSignalSubsystem->DelaySignalEntityDeferred(Context, Fixture.SignalName, Fixture.Entity, /*DelayInSeconds=*/0.f);

	FDroppedSignalLogCounter DroppedSignals;
	Fixture.EntityManager->FlushCommands(Fixture.CommandBuffer);
	UTEST_EQUAL(TEXT("The delayed signal deferred on an initialized subsystem is not expected to be dropped"), DroppedSignals.NumDropped, 0);
	UTEST_EQUAL(TEXT("A delayed signal is not expected to be raised before the subsystem ticks"), NumEntitiesSignaled, 0);

	// UMassSignalSubsystem::Tick is protected
	static_cast<FTickableGameObject*>(WorldSignalSubsystem)->Tick(0.f);
	UTEST_EQUAL(TEXT("The delayed signal is expected to be raised by the subsystem it was deferred on"), NumEntitiesSignaled, 1);
	return true;
}

} // namespace UE::Mass::Signals::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
