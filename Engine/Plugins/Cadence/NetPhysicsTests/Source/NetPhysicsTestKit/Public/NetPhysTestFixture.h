// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/EngineBaseTypes.h"
#include "Math/Vector.h"
#include "Misc/Optional.h"
#include "NetPhysTestDriver.h"
#include "NetPhysTestFrames.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSettings.h"
#include "Templates/FunctionFwd.h"
#include "Templates/UniquePtr.h"
#include "Tests/NetTestHelpers.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class APlayerController;
class UWorld;

/**
 * One server and its clients for a networked physics case, ticked one engine frame at a time by a driver, on settings
 * the fixture pins itself. Set-up runs inside the case body and reports through checks; TearDown is safe at any point.
 */
namespace UE::NetPhysics::Tests
{

class INetPhysChecks;

/** Points GWorld and the PIE instance at World for the scope, the way the engine does around a world's tick. */
struct FNetPhysScopedGWorld
{
	NETPHYSICSTESTKIT_API explicit FNetPhysScopedGWorld(UWorld* World);

private:
	UE::Net::FScopedNetTestPIERestoration Restore;
};

struct FNetPhysCVarOverride
{
	FString Name;
	FString Value;
};

struct FNetPhysFixtureOptions
{
	/** NAME_None: the kit's own driver. */
	FName Driver;
	/** NAME_None: no host; the case spawns no body. */
	FName Host;
	FNetPhysWorldOptions Worlds;
	FNetPhysPhysicsSettings PhysicsSettings;
	/** Set after the baseline and the driver's own, through the strict setter. */
	TArray<FNetPhysCVarOverride> CVars;
	/** Frames each side holds back the packets it sends. */
	uint32 LagFrames = 3;
	/** The engine frame time of every world; 0 means the physics step, one step per frame. */
	float FrameSeconds = 0.0f;
	/** Whether the solvers are expected to step with a fixed step; unset: as the physics settings ask. For a case that turns the fixed step off by a console variable. */
	TOptional<bool> bExpectFixedStep;
	/** The client physics frame ratio of each client, by client index; a client without an entry steps at the server's rate. Above 1 only under a driver whose worlds can differ in it (check Setup.FrameRatio). */
	TArray<int32, TInlineAllocator<4>> ClientFrameRatios;
};

/** What the process-wide client physics frame ratio read on the game thread as the ticks of one world began and ended. */
struct FNetPhysFrameRatioReads
{
	int32 NumReads = 0;
	/** Of those: the reads that were not the ratio the world steps at. */
	int32 NumOtherThanWorldRatio = 0;
	int32 LastRatioRead = 0;
};

class FNetPhysFixture
{
public:
	NETPHYSICSTESTKIT_API FNetPhysFixture();
	NETPHYSICSTESTKIT_API ~FNetPhysFixture();

	FNetPhysFixture(const FNetPhysFixture&) = delete;
	FNetPhysFixture& operator=(const FNetPhysFixture&) = delete;

	/** Pins the settings, makes the worlds and checks they are what was asked for (checks Setup.*). False when no worlds could be made. */
	NETPHYSICSTESTKIT_API bool SetUp(INetPhysChecks& InChecks, const FNetPhysFixtureOptions& Options);

	/** Destroys the worlds and puts every setting back. Safe when SetUp failed or never ran. */
	NETPHYSICSTESTKIT_API void TearDown();

	NETPHYSICSTESTKIT_API void TickFrames(int32 NumEngineFrames = 1);

	/** The engine frame time of one world, from the next tick on. */
	NETPHYSICSTESTKIT_API void SetFrameSeconds(int32 WorldIndex, float Seconds);
	NETPHYSICSTESTKIT_API float GetFrameSeconds(int32 WorldIndex) const;

	/** One world ticks TicksPerFrame times on every FramePeriod-th engine frame and not at all on the others: a client whose frame rate is not the server's. */
	NETPHYSICSTESTKIT_API void SetTickCadence(int32 WorldIndex, int32 TicksPerFrame, int32 FramePeriod);

	/** The engine frame of every FramePeriod a world with a tick cadence ticks on, 0 to FramePeriod - 1; a call of SetTickCadence puts it back to 0. */
	NETPHYSICSTESTKIT_API void SetTickCadencePhase(int32 WorldIndex, int32 Phase);

	/** How many of its own ticks one world holds back the packets it sends, from the next tick on. */
	NETPHYSICSTESTKIT_API void SetLagFrames(int32 WorldIndex, uint32 NumFrames);

	/** Whether every packet one world sends is lost, from the next tick on. */
	NETPHYSICSTESTKIT_API void SetDropPackets(int32 WorldIndex, bool bDropPackets);

	/** Whether every packet one world receives is lost, from the next tick on: what one client misses while the others get it. */
	NETPHYSICSTESTKIT_API void SetDropIncomingPackets(int32 WorldIndex, bool bDropPackets);

	/** Whether the driver leaves the physics steps one world dispatches in flight, from the next tick on: a step that takes long is then still running when that world ticks next. */
	NETPHYSICSTESTKIT_API void SetLeaveStepsInFlight(int32 WorldIndex, bool bLeave);

	/** From the next tick on an integer or boolean console variable holds Value while the world of WorldIndex ticks and steps, and at every other time what it held when the variable was first given to a world: a setting that differs between machines, for a variable read while a world ticks (check Setup.WorldCVar). */
	NETPHYSICSTESTKIT_API void SetWorldCVar(int32 WorldIndex, const TCHAR* Name, const TCHAR* Value);

	/** One world steps its physics Ratio server steps at a time, as a machine of its own would: its solver's fixed step is Ratio server steps, the process-wide frame ratio holds Ratio while that world ticks and steps and 1 at every other time, and the world ticks one step at a time as often as keeps it level with the server (check Setup.FrameRatio). Call it before the world's tick offset handshake. False when it could not. */
	NETPHYSICSTESTKIT_API bool SetWorldFrameRatio(int32 WorldIndex, int32 Ratio);
	/** 1 for a world that was not given a ratio. */
	NETPHYSICSTESTKIT_API int32 GetWorldFrameRatio(int32 WorldIndex) const;

	/** The fixed step of one world's solver: the server's step times the world's frame ratio. */
	NETPHYSICSTESTKIT_API float GetWorldStepSeconds(int32 WorldIndex) const;

	/** Runs Body now, on the game thread, as code of one world's machine: the process-wide frame ratio holds that world's for the call. */
	NETPHYSICSTESTKIT_API void RunAsWorld(int32 WorldIndex, TFunctionRef<void()> Body);

	/** What the game thread read of the process-wide frame ratio inside the ticks of one world since a world of the fixture was first given a ratio. */
	NETPHYSICSTESTKIT_API FNetPhysFrameRatioReads GetFrameRatioReads(int32 WorldIndex) const;

	/** A fault a control plants: the frame ratio a world ticked with stays in place after its tick, so a world without a ratio of its own reads the ratio of the world that ticked before it. */
	void SetLeaveFrameRatioAfterTick(bool bLeave)
	{
		bLeaveFrameRatioAfterTick = bLeave;
	}

	/** Connects one more client under the fixture's own ticks, lag included (check Setup.Join). Returns its client index, INDEX_NONE when it did not connect. */
	NETPHYSICSTESTKIT_API int32 AddClient(int32 MaxEngineFrames = 120);

	/** Ticks until Predicate holds, checking it after every frame. False after MaxEngineFrames. */
	NETPHYSICSTESTKIT_API bool TickUntil(TFunctionRef<bool()> Predicate, int32 MaxEngineFrames);

	/** Ticks until the server solver ran NumServerSteps more steps (check Setup.Steps). */
	NETPHYSICSTESTKIT_API bool TickPhysicsFrames(int32 NumServerSteps);

	/** Ticks until every client has its tick offset (check Setup.Synced). */
	NETPHYSICSTESTKIT_API bool TickUntilSynced(int32 MaxEngineFrames = 600);

	/** Ticks until every body the host spawned has a physics object in every world (check Setup.Bodies). */
	NETPHYSICSTESTKIT_API bool TickUntilBodiesReplicated(int32 MaxEngineFrames = 120);

	NETPHYSICSTESTKIT_API UWorld* GetServerWorld() const;
	/** Client 0 is the owner, client 1 the observer. Null for a client the fixture does not have. */
	NETPHYSICSTESTKIT_API UWorld* GetClientWorld(int32 ClientIndex) const;
	NETPHYSICSTESTKIT_API int32 NumClients() const;

	/** World 0 is the server, world 1 + N is client N: the index the frame reader and the recorder know a world by. */
	NETPHYSICSTESTKIT_API UWorld* GetWorld(int32 WorldIndex) const;
	NETPHYSICSTESTKIT_API int32 NumWorlds() const;

	static constexpr int32 ServerWorldIndex = 0;
	static int32 GetClientWorldIndex(int32 ClientIndex)
	{
		return 1 + ClientIndex;
	}

	/** The worlds as the driver made them, for a host that resolves a server object on a client. */
	UE::Net::FTestWorlds* GetTestWorlds() const
	{
		return Worlds.TestWorlds;
	}

	/** The id FTestWorlds knows a client by; INDEX_NONE for a client the fixture does not have. */
	NETPHYSICSTESTKIT_API int32 GetClientId(int32 ClientIndex) const;

	/** The client's own player controller, in its world. */
	NETPHYSICSTESTKIT_API APlayerController* GetClientPlayerController(int32 ClientIndex) const;
	/** The player controller the server holds for a client. */
	NETPHYSICSTESTKIT_API APlayerController* GetServerPlayerController(int32 ClientIndex) const;
	NETPHYSICSTESTKIT_API bool IsTickOffsetAssigned(int32 ClientIndex) const;

	/** The first player controller of a world that has a local player: a client's own, or the one of a standalone world; null on a dedicated server. */
	NETPHYSICSTESTKIT_API APlayerController* GetLocalPlayerController(int32 WorldIndex) const;

	/** True when the options asked for one standalone world: world 0 is that world and there is no client. */
	bool IsStandalone() const
	{
		return bStandalone;
	}

	NETPHYSICSTESTKIT_API static bool HasRewindCallback(const UWorld* World);
	NETPHYSICSTESTKIT_API static bool HasRewindData(const UWorld* World);
	NETPHYSICSTESTKIT_API static bool UsesFixedStep(const UWorld* World);
	/** The local step World's solver simulates next. */
	NETPHYSICSTESTKIT_API static int32 GetSolverFrame(const UWorld* World);
	/** How many frames the rewind history of World's solver holds; 0 without rewind data. */
	NETPHYSICSTESTKIT_API static int32 GetRewindCapacity(const UWorld* World);

	/** The server frame the world of WorldIndex simulates next: its solver frame times its frame ratio plus, on a client, its tick offset. */
	NETPHYSICSTESTKIT_API int32 GetUpcomingServerFrame(int32 WorldIndex) const;

	/** The tick offset of one world's own player controller, in server frames; 0 on the server. */
	NETPHYSICSTESTKIT_API int32 GetTickOffset(int32 WorldIndex) const;

	/** The first server frame a local frame of one world covers. */
	NETPHYSICSTESTKIT_API int32 LocalToServerFrame(int32 WorldIndex, int32 LocalFrame) const;

	/** The local frame of one world that covers a server frame. */
	NETPHYSICSTESTKIT_API int32 ServerToLocalFrame(int32 WorldIndex, int32 ServerFrame) const;

	/** Moves a body by Delta in one client world only, before that world's next step. */
	NETPHYSICSTESTKIT_API void DisplaceOnClient(FNetPhysBodyId Body, int32 ClientIndex, const FVector& Delta);

	/** Changes a body's pose and velocities in one client world only, before that world's next step. */
	NETPHYSICSTESTKIT_API void PerturbOnClient(FNetPhysBodyId Body, int32 ClientIndex, const FNetPhysPerturbation& Perturbation);

	/** What the body's status on a client was over the ticks since the last ResetStatusSummaries. */
	NETPHYSICSTESTKIT_API FNetPhysBodyStatusSummary GetStatusSummary(FNetPhysBodyId Body, int32 ClientIndex) const;
	NETPHYSICSTESTKIT_API void ResetStatusSummaries();

	/** Asks one client's rewind data to resimulate the last Depth frames it simulated, on behalf of a body. */
	NETPHYSICSTESTKIT_API void RequestResim(FNetPhysBodyId Body, int32 ClientIndex, int32 Depth);

	/** Closes one client's connection from the client's side and leaves its world out of every frame ticked after this: the client is gone, its index stays taken. */
	NETPHYSICSTESTKIT_API void DisconnectClient(int32 ClientIndex);

	/** The host of the case; only valid when the options named one. */
	IHost& GetHost()
	{
		return *Host;
	}

	bool HasHost() const
	{
		return Host.IsValid();
	}

	FNetPhysRecorder& GetRecorder()
	{
		return Recorder;
	}

	const FNetPhysRecorder& GetRecorder() const
	{
		return Recorder;
	}

	FNetPhysFrameReader& GetFrames()
	{
		return Frames;
	}

	const FNetPhysFrameReader& GetFrames() const
	{
		return Frames;
	}

	FScopedNetPhysicsSettings& GetSettings()
	{
		return Settings;
	}

	NETPHYSICSTESTKIT_API FNetPhysDriverCapabilities GetDriverCapabilities() const;

	/** Fixture ticks since SetUp. */
	int32 GetEngineFrame() const
	{
		return EngineFrame;
	}

	float GetStepSeconds() const
	{
		return StepSeconds;
	}

	uint32 GetLagFrames() const
	{
		return LagFrames;
	}

	/** True when a client had its tick offset before the first fixture tick. */
	bool WasTickOffsetAssignedDuringConnect() const
	{
		return bTickOffsetAssignedDuringConnect;
	}

private:
	bool Report(const TCHAR* Id, bool bCondition, const FString& Message);
	void CheckWorldsAreAsAsked(const FNetPhysFixtureOptions& Options);
	/** Hands the recorder the physics object of every body in every world, so a body is recorded from the step after it appears. */
	void TrackBodies();
	bool AreBodiesReplicated() const;
	/** Adds the default ticking of one more world: the options' frame time and lag. */
	void AddWorldFrame();
	/** Reads every body's status on every client and logs each change. */
	void PollStatuses();
	/** Sets the console variables one world has a value of its own for: that value as its tick begins, the other as it ends. */
	void ApplyWorldCVars(int32 WorldIndex, bool bTickBegins);
	/** What a world with a setting of its own gets right before its tick, and right after its tick and physics steps. */
	void BeginWorldTick(int32 WorldIndex);
	void EndWorldTick(int32 WorldIndex);
	void InstallWorldTickHooks(int32 WorldIndex);
	/** Gives the solver of a world its fixed step where it has another, as after the world travelled. */
	void ApplyWorldStep(int32 WorldIndex);
	void ReadFrameRatioInTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);

	FScopedNetPhysicsSettings Settings;
	FNetPhysFrameReader Frames;
	FNetPhysRecorder Recorder;
	TUniquePtr<IDriver> Driver;
	TUniquePtr<IHost> Host;
	/** Indexed by client, then by body. */
	TArray<TArray<FNetPhysBodyStatusSummary>> StatusSummaries;
	FNetPhysWorlds Worlds;
	struct FTickCadence
	{
		int32 TicksPerFrame = 1;
		int32 FramePeriod = 1;
		int32 Phase = 0;
	};

	/** How each world ticks, indexed by world. */
	TArray<FNetPhysWorldFrame, TInlineAllocator<5>> WorldFrames;
	TArray<FTickCadence, TInlineAllocator<5>> TickCadences;
	struct FWorldCVar
	{
		int32 WorldIndex = INDEX_NONE;
		FString Name;
		FString Value;
		FString ValueElsewhere;
	};

	TArray<FWorldCVar> WorldCVars;
	/** The frame ratio of each world, indexed by world; empty while no world was given one. */
	TArray<int32, TInlineAllocator<5>> WorldFrameRatios;
	/** Indexed by world. */
	TArray<FNetPhysFrameRatioReads, TInlineAllocator<5>> FrameRatioReads;
	FDelegateHandle WorldTickStartHandle;
	FDelegateHandle WorldTickEndHandle;
	bool bLeaveFrameRatioAfterTick = false;
	INetPhysChecks* Checks = nullptr;
	int32 EngineFrame = 0;
	float StepSeconds = 1.0f / 30.0f;
	float FrameSeconds = 1.0f / 30.0f;
	uint32 LagFrames = 0;
	bool bTickOffsetAssignedDuringConnect = false;
	bool bStandalone = false;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
