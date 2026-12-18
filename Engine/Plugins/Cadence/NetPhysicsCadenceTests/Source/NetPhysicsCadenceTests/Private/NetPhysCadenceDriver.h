// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CadenceTestWorlds.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "Engine/EngineBaseTypes.h"
#include "Misc/Optional.h"
#include "NetPhysTestDriver.h"
#include "Templates/SubclassOf.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

class UPlayerInput;
class UWorld;

/**
 * The Cadence drivers of the networked physics tests: the worlds of a case ticked by the Cadence test fixture's own
 * tick, with Cadence idle, in Fixed Tick or in Variable Tick, on the console variables that fixture sets for the mode.
 */
namespace UE::NetPhysics::Tests
{

/** The Cadence test fixture's tick with Cadence idle: a diagnostic driver that splits a difference between the kit's own tick and a Cadence driver into the tick and Cadence. */
FName GetCadenceOffDriverName();
/** Cadence Fixed Tick: sub-ticks of one physics step each, stepped inline, and the physics resimulation stepped by Cadence. */
FName GetCadenceFixedDriverName();
/** Cadence Variable Tick: one world tick per engine frame over the solver's own fixed step and its own resimulation. */
FName GetCadenceVariableDriverName();

class FNetPhysCadenceDriver : public IDriver
{
public:
	explicit FNetPhysCadenceDriver(UE::Cadence::Tests::ECadenceMode InMode);
	virtual ~FNetPhysCadenceDriver() override;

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

	static FNetPhysDriverCapabilities GetCapabilitiesOf(UE::Cadence::Tests::ECadenceMode Mode);

	/** The clients the Cadence test fixture ticks: its client and its observer. */
	static constexpr int32 MaxClients = 2;

private:
	/** What the Cadence test fixture cannot do with a frame the kit asks for. */
	enum class EUnsupported : uint8
	{
		ServerTickCount,
		ClientTickCount,
		ClientFrameSeconds,
		StepsLeftInFlight,
		Num,
	};

	/** Fails the running case once per kind with what the fixture lacks; the frame still ticks as near to what was asked as the fixture can. */
	void ReportUnsupported(EUnsupported Kind, const FString& What);
	void ReportUnsupportedFrame(const FNetPhysFrameTimes& Times, int32 NumClientSlots);
	/** Points the fixture's client and observer slots at the clients that tick this frame, and returns the frame time they share. */
	float AdoptClientSlots(const FNetPhysWorlds& Worlds, const FNetPhysFrameTimes& Times);
	/** Takes the worlds and the tick hook away from the fixture; the worlds themselves stay with the driver that made them. */
	void ReleaseFixtureWorlds();
	void RestorePlayerInputClass();
	/** Runs the hooks the frame carries for World as its tick begins, after the hooks that end the tick of the world before it. */
	void HandleWorldTickStart(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	void EndHookedWorldTick();

	const UE::Cadence::Tests::ECadenceMode Mode;
	/** Makes and destroys the worlds as the kit's own driver does, so only the tick differs from it. */
	TUniquePtr<IDriver> WorldsDriver;
	/** The fixture's settings scope, which outlives the driver: the one owner of every console variable the driver sets. */
	FScopedNetPhysicsSettings* ConfiguredSettings = nullptr;
	UE::Cadence::Tests::FFixture CadenceFixture;
	TOptional<TSubclassOf<UPlayerInput>> SavedPlayerInputClass;
	FDelegateHandle WorldTickStartHandle;
	/** The frame being ticked when one of its worlds carries a hook: the server, then each client; empty otherwise. */
	TArray<FNetPhysWorldFrame, TInlineAllocator<3>> HookedWorldFrames;
	/** The world whose tick the hooks are inside, as an index into HookedWorldFrames; INDEX_NONE for none. */
	int32 HookedWorldIndex = INDEX_NONE;
	bool bReported[static_cast<int32>(EUnsupported::Num)] = {};
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
