// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Net/Core/Connection/NetEnums.h"
#include "Templates/Function.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class UWorld;

namespace UE::Net
{
	struct FTestWorlds;
}

/**
 * The driver seam of the networked physics tests: who makes the server and client worlds, who ticks them and who steps
 * the physics resimulation. Cases talk to the fixture, the fixture talks to a driver, and other plugins register theirs.
 */
namespace UE::NetPhysics::Tests
{

class FScopedNetPhysicsSettings;

/** What a driver does differently, read by cases instead of driver names. */
struct FNetPhysDriverCapabilities
{
	/** The driver steps the physics resimulation itself instead of the solver's own loop. */
	bool bPhysicsResimDriven = false;
	/** Game-thread code is replayed with the resimulated steps. */
	bool bGameThreadReplay = false;
	/** The solver steps inline on the game thread. */
	bool bSolverOnGameThread = false;
	/** The driver calibrates the tick offset instead of the player controller's handshake. */
	bool bOwnsTickOffset = false;
	/** A resimulation that rewinds only the bodies near the error can run. */
	bool bSupportsBubbleResim = true;
	/** A resimulation can fold several recorded steps into one. */
	bool bSupportsAdaptiveCoalescing = true;
	/** One world tick can run more than one physics step. */
	bool bSupportsSubStepping = true;
};

/** The world options a driver needs to make the worlds. */
struct FNetPhysWorldOptions
{
	const TCHAR* MapName = TEXT("/Engine/Maps/Entry");
	const TCHAR* GameModeName = TEXT("/Script/NetPhysicsTestKit.NetPhysTestGameMode");
	EReplicationSystem ReplicationSystem = EReplicationSystem::Iris;
	/** The owner first, then the observer and any further client. */
	int32 NumClients = 2;
	FString Description;
	/** Called once the server world exists and before the first client connects. */
	TFunction<void(UE::Net::FTestWorlds&)> OnServerWorldCreated;
	/** True: one standalone world with a local player and its player controller stands in the place of the server, and no client connects whatever NumClients says. */
	bool bStandalone = false;
	/** True: around each world tick the application's delta time is that world's frame time, as in a process of its own; false: it is what the editor's own frame left. */
	bool bSetAppDeltaTime = false;
};

/** The worlds of one fixture. The driver owns them; a client is named by its position in ClientIds. */
struct FNetPhysWorlds
{
	UE::Net::FTestWorlds* TestWorlds = nullptr;
	TArray<int32, TInlineAllocator<4>> ClientIds;
};

/** How one world ticks in one engine frame. */
struct FNetPhysWorldFrame
{
	float Seconds = 1.0f / 30.0f;
	/** World ticks of Seconds each in this engine frame; 0 leaves the world out of the frame. */
	int32 NumTicks = 1;
	/** Ticks of this world the packets it sends are held back. */
	uint32 SendDelayFrames = 0;
	/** Every packet this world sends in the tick is lost. */
	bool bDropPackets = false;
	/** True: the driver does not wait for the physics steps this tick dispatched, so a step that takes long is still in flight when the world ticks next. */
	bool bLeaveStepsInFlight = false;
	/** Called right before this world's tick and right after it and its physics steps: how a fixture gives one world a setting of its own while it ticks. */
	TFunction<void()> OnBeforeTick;
	TFunction<void()> OnAfterTick;
};

/** One engine frame: the server and each client, in the order of FNetPhysWorlds::ClientIds. */
struct FNetPhysFrameTimes
{
	FNetPhysWorldFrame Server;
	TArray<FNetPhysWorldFrame, TInlineAllocator<4>> Clients;
};

class IDriver
{
public:
	virtual ~IDriver() = default;

	virtual FName GetName() const = 0;
	virtual FNetPhysDriverCapabilities GetCapabilities() const = 0;

	/** Sets what the driver needs on top of the baseline, before the worlds exist. */
	virtual void Configure(FScopedNetPhysicsSettings& Settings) = 0;

	/** Makes the server world and connects the clients. False with OutError set when it could not. */
	virtual bool CreateWorlds(const FNetPhysWorldOptions& Options, FNetPhysWorlds& OutWorlds, FString& OutError) = 0;

	/** Starts connecting one more client and adds it to Worlds; it connects over the frames ticked after this. False with OutError set when it could not start. */
	virtual bool BeginConnectClient(FNetPhysWorlds& Worlds, FString& OutError) = 0;

	/** True once the client of that position has its own player controller. */
	virtual bool IsClientConnected(const FNetPhysWorlds& Worlds, int32 ClientIndex) const = 0;

	/** Called once for a client BeginConnectClient added, when IsClientConnected holds. */
	virtual void FinishConnectClient(FNetPhysWorlds& Worlds, int32 ClientIndex) = 0;

	/** One engine frame: the server world, then each client, each under its own GWorld. */
	virtual void TickFrame(FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times) = 0;

	/** Returns once no physics step of World is in flight, so a recorder read sees every step that was dispatched. */
	virtual void SettlePhysics(const UWorld* World) = 0;

	/** True when a world can step at a client physics frame ratio of its own: every physics step of a world runs between the two calls a fixture gets around that world's tick. */
	virtual bool SupportsWorldFrameRatio() const
	{
		return false;
	}

	virtual void DestroyWorlds(FNetPhysWorlds& Worlds) = 0;
};

/** The drivers a spec defines its cases for. A driver registers when its module starts and unregisters when it shuts down. */
class FNetPhysDriverRegistry
{
public:
	NETPHYSICSTESTKIT_API static FNetPhysDriverRegistry& Get();

	NETPHYSICSTESTKIT_API void Register(FName Name, TFunction<TUniquePtr<IDriver>()> Factory);
	/** Registers a driver that only the specs naming it define cases for. */
	NETPHYSICSTESTKIT_API void RegisterOnRequest(FName Name, TFunction<TUniquePtr<IDriver>()> Factory);
	NETPHYSICSTESTKIT_API void Unregister(FName Name);

	/** In registration order, without the drivers registered on request, except those a run names with -NetPhysicsTestDrivers=A,B on the command line. */
	NETPHYSICSTESTKIT_API TArray<FName> GetNames() const;

	NETPHYSICSTESTKIT_API bool IsRegistered(FName Name) const;

	/** Null for a name that is not registered. */
	NETPHYSICSTESTKIT_API TUniquePtr<IDriver> Create(FName Name) const;

	/** Changes with every Register and Unregister: a spec defined under another generation defines its cases again. */
	uint32 GetGeneration() const
	{
		return Generation;
	}

private:
	struct FEntry
	{
		FName Name;
		TFunction<TUniquePtr<IDriver>()> Factory;
		bool bOnRequest = false;
	};

	TArray<FEntry> Entries;
	uint32 Generation = 0;
};

/** The name of the kit's own driver: async fixed-step physics stepped by the solver's own loop. */
NETPHYSICSTESTKIT_API FName GetStockDriverName();

/** The name of the kit's driver registered on request: the stock setup with every physics step on a worker thread, where a step races the game-thread code of its own world tick. */
NETPHYSICSTESTKIT_API FName GetStockThreadedDriverName();

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
