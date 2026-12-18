// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "NetPhysTestDriver.h"
#include "Templates/UniquePtr.h"
#include "Tests/NetTestHelpers.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests
{

/** Async fixed-step physics stepped by the solver's own loop, each step run inline where the world dispatches it so a run repeats. */
class FNetPhysStockDriver : public IDriver
{
public:
	virtual FName GetName() const override;
	virtual FNetPhysDriverCapabilities GetCapabilities() const override;
	virtual void Configure(FScopedNetPhysicsSettings& Settings) override;
	virtual bool CreateWorlds(const FNetPhysWorldOptions& Options, FNetPhysWorlds& OutWorlds, FString& OutError) override;
	virtual bool BeginConnectClient(FNetPhysWorlds& Worlds, FString& OutError) override;
	virtual bool IsClientConnected(const FNetPhysWorlds& Worlds, int32 ClientIndex) const override;
	virtual void FinishConnectClient(FNetPhysWorlds& Worlds, int32 ClientIndex) override;
	virtual void TickFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times) override;
	virtual void SettlePhysics(const UWorld* World) override;
	virtual void DestroyWorlds(FNetPhysWorlds& Worlds) override;

	virtual bool SupportsWorldFrameRatio() const override
	{
		return true;
	}

protected:
	/** Makes the world's solver run every step it dispatches at once, on the dispatching thread. */
	virtual void SetUpSolverThreading(const UWorld* World);

private:
	/** One engine frame in which the worlds with more than TickIndex ticks in this fixture frame tick once. */
	void TickEngineFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times, int32 TickIndex);
	/** Puts a standalone world with one local player where the server world stands. False with OutError set when it could not. */
	bool ReplaceServerWithStandaloneWorld(const FNetPhysWorldOptions& Options, FString& OutError);

	TUniquePtr<UE::Net::FTestWorlds> TestWorlds;
	EReplicationSystem ReplicationSystem = EReplicationSystem::Iris;
	bool bStandalone = false;
	bool bSetAppDeltaTime = false;
};

/** The stock setup with every physics step on a worker thread, joined after each world tick: a step races the game-thread code of its own tick, so only invariants repeat. */
class FNetPhysStockThreadedDriver : public FNetPhysStockDriver
{
public:
	virtual FName GetName() const override;

	/** A step on a worker thread can outlast its world's tick and would read the ratio of another world. */
	virtual bool SupportsWorldFrameRatio() const override
	{
		return false;
	}

protected:
	virtual void SetUpSolverThreading(const UWorld* World) override;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
