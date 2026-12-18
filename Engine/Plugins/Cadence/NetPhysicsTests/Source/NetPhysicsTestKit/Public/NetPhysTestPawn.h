// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Chaos/SimCallbackInput.h"
#include "Chaos/SimCallbackObject.h"
#include "Components/ActorComponent.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "GameFramework/Pawn.h"
#include "HAL/CriticalSection.h"
#include "Math/Vector2D.h"
#include "NetPhysTestPawnFlow.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"

#include <atomic>

#include "NetPhysTestPawn.generated.h"

class FNetPhysTestDriveAsync;
class FNetPhysTestDrivePayloadExternalHandler;
class FNetPhysTestDrivePayloadHandler;
class UBoxComponent;

/** A callback of the pawn's drive. The first six values are in the order the callbacks run within one physics step; the ones after them have no place in that order. */
enum class ENetPhysPawnCallback : uint8
{
	ApplyState,
	ApplyInput,
	ProcessInputs,
	BuildInput,
	Simulate,
	BuildState,
	/** The server validates a received input, before the step that consumes it: logged by the payload model only. */
	ValidateInput,
};

/** Which data model of the network physics component a pawn's drive registers. */
enum class ENetPhysPawnModel : uint8
{
	/** FNetworkPhysicsData structs with the drive component as their consumer. */
	Legacy,
	/** FNetworkPhysicsPayload structs with an implementation interface as their consumer. */
	Payload,
	/** The legacy input struct alone: no state type, no state history. */
	LegacyInputOnly,
};

/** When a pawn's drive registers its data types with the network physics component by itself. */
enum class ENetPhysDriveRegistration : uint8
{
	/** When the drive initializes: after the components registered, before any begins play. */
	AtInitialize,
	/** When the drive registers: before any component initializes, so before the network physics component has its physics thread half. */
	AtRegister,
	/** Never: a case does it. */
	None,
};

/** One callback as the physics thread ran it: the fixed row of the pawn's callback log. */
struct FNetPhysPawnCallbackRow
{
	ENetPhysPawnCallback Kind = ENetPhysPawnCallback::Simulate;
	int32 LocalFrame = 0;
	int32 ServerFrame = 0;
	bool bIsResim = false;
	/** 0 for a forward step; the ordinal of the resimulation, from 1, for a resimulated step. */
	int32 Pass = 0;
	/** Of the data the callback was given: bit 0 received, bit 1 altered, bit 2 important; bit 3 is set when the callback came through the payload model's implementation interface. */
	uint8 Flags = 0;
	static constexpr uint8 PayloadModelFlag = 8;
	/** The move input along X for an input row, the charge for a state row, the move the step simulates with for the others. */
	float Value = 0.0f;
	/** The server frame the data the callback was given is stamped with; the row's own server frame for a callback without data. */
	int32 DataServerFrame = 0;
	/** Bit 4 of Flags: the game thread made the call, outside a physics step. */
	static constexpr uint8 GameThreadFlag = 16;
	/** What the merge, interpolation and decay callbacks did to the input the callback was given. */
	FNetPhysPawnDataMarks Marks;
};

/** How the inputs the server applied compare with the inputs the owner built for the same server frames. */
struct FNetPhysInputComparison
{
	/** Server frames of the range on which the server applied an input in a forward step. */
	int32 NumServerFrames = 0;
	/** Of those: the owner built the same value for the frame. */
	int32 NumEqual = 0;
	/** Of those: the owner built another value for the frame. */
	int32 NumDifferent = 0;
	/** Of those: the owner built no input for the frame. */
	int32 NumWithoutOwnerInput = 0;
	/** Of those: the data the server applied did not carry the received flag. */
	int32 NumNotReceived = 0;
	int32 FirstDifferentServerFrame = INDEX_NONE;
};

/** Holds the server's applied inputs of the frames [FromServerFrame, ToServerFrame] against the owner's forward-built inputs; the owner's last build of a frame counts. */
NETPHYSICSTESTKIT_API FNetPhysInputComparison CompareAppliedInputs(TConstArrayView<FNetPhysPawnCallbackRow> ServerRows, TConstArrayView<FNetPhysPawnCallbackRow> OwnerRows, int32 FromServerFrame, int32 ToServerFrame);

/** The callback log of one pawn in one world, written by the physics thread and read by the game thread between steps. */
struct FNetPhysPawnCallbackLog
{
	FCriticalSection Lock;
	TArray<FNetPhysPawnCallbackRow> Rows;
	int32 NumFirstResimSteps = 0;
	/** Callbacks the network physics component made after the drive uninitialized. */
	int32 NumCallbacksAfterShutdown = 0;
	/** Above 0: the size the validation of a received input clamps each axis of its move to. */
	std::atomic<float> ValidationClamp{ 0.0f };
	/** True: a validation of a legacy input logs a row. */
	std::atomic<bool> bLogsLegacyValidation{ false };
	/** Taken by the next input the drive builds: how many server frames its stamp is moved ahead. */
	std::atomic<int32> NumFramesToStampAhead{ 0 };
	/** True: a legacy state the drive builds is compared by its charge when a server state arrives for its frame. */
	std::atomic<bool> bStateComparesCharge{ false };
};

/** The input of the test pawn on the legacy network physics data model. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestPawnInput : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	FVector2f Move = FVector2f::ZeroVector;

	virtual void ApplyData(UActorComponent* NetworkComponent) const override;
	virtual void BuildData(const UActorComponent* NetworkComponent) override;
	virtual void InterpolateData(const FNetworkPhysicsData& MinData, const FNetworkPhysicsData& MaxData) override;
	virtual void MergeData(const FNetworkPhysicsData& FromData) override;
	virtual void DecayData(float DecayAmount) override;
	virtual bool CompareData(const FNetworkPhysicsData& PredictedData) override;
	virtual void ValidateData(const UActorComponent* NetworkComponent) override;

	bool NetSerialize(FArchive& Ar, class UPackageMap* Map, bool& bOutSuccess);

	/** Not sent: what the data callbacks did to this input on this machine. */
	FNetPhysPawnDataMarks Marks;
};

template<>
struct TStructOpsTypeTraits<FNetPhysTestPawnInput> : public TStructOpsTypeTraitsBase2<FNetPhysTestPawnInput>
{
	enum
	{
		WithNetSerializer = true,
	};
};

/** The state of the test pawn on the legacy network physics data model: a charge that scales the drive force, so a state that is not applied shows. */
USTRUCT()
struct NETPHYSICSTESTKIT_API FNetPhysTestPawnState : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	float Charge = 0.0f;

	virtual void ApplyData(UActorComponent* NetworkComponent) const override;
	virtual void BuildData(const UActorComponent* NetworkComponent) override;
	virtual bool CompareData(const FNetworkPhysicsData& PredictedData) override;

	bool NetSerialize(FArchive& Ar, class UPackageMap* Map, bool& bOutSuccess);

	/** Not sent: set on a state this machine built for a drive that compares the charge; a received state is compared with it only then. */
	bool bComparesCharge = false;
};

template<>
struct TStructOpsTypeTraits<FNetPhysTestPawnState> : public TStructOpsTypeTraitsBase2<FNetPhysTestPawnState>
{
	enum
	{
		WithNetSerializer = true,
	};
};

struct FNetPhysTestPawnTraits
{
	using InputsType = FNetPhysTestPawnInput;
	using StatesType = FNetPhysTestPawnState;
};

/** The legacy input under a second type: what a second registration with other types registers. */
USTRUCT()
struct FNetPhysTestPawnOtherInput : public FNetPhysTestPawnInput
{
	GENERATED_BODY()
};

template<>
struct TStructOpsTypeTraits<FNetPhysTestPawnOtherInput> : public TStructOpsTypeTraitsBase2<FNetPhysTestPawnOtherInput>
{
	enum
	{
		WithNetSerializer = true,
	};
};

/** The legacy state under a second type. */
USTRUCT()
struct FNetPhysTestPawnOtherState : public FNetPhysTestPawnState
{
	GENERATED_BODY()
};

template<>
struct TStructOpsTypeTraits<FNetPhysTestPawnOtherState> : public TStructOpsTypeTraitsBase2<FNetPhysTestPawnOtherState>
{
	enum
	{
		WithNetSerializer = true,
	};
};

struct FNetPhysTestPawnOtherTraits
{
	using InputsType = FNetPhysTestPawnOtherInput;
	using StatesType = FNetPhysTestPawnOtherState;
};

/** Turns the pawn's move input into a force on its body, on the physics thread, and logs every callback the network physics component makes. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API UNetPhysTestDriveComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UNetPhysTestDriveComponent(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void OnRegister() override;
	virtual void InitializeComponent() override;
	virtual void UninitializeComponent() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** The move input the locally controlling side feeds the drive until it is set again. */
	void SetMoveInput(const FVector2D& InMoveInput)
	{
		MoveInput = InMoveInput;
	}

	/** A copy of the rows logged so far. */
	TArray<FNetPhysPawnCallbackRow> CopyCallbackRows() const;
	int32 GetNumFirstResimSteps() const;
	int32 GetNumCallbacksAfterShutdown() const;

	/** The log outlives the drive for whoever holds it. */
	TSharedPtr<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> GetCallbackLog() const
	{
		return CallbackLog;
	}

	/** Called by the owning actor's constructor: what the drive does when it initializes, which a replicated property would tell a client's copy too late. */
	void SetStructure(ENetPhysPawnModel InModel, ENetPhysDriveRegistration InRegistration, bool bInAddComponentAtInitialize)
	{
		Model = InModel;
		Registration = InRegistration;
		bAddComponentAtInitialize = bInAddComponentAtInitialize;
	}

	ENetPhysPawnModel GetModel() const
	{
		return Model;
	}

	/** Called by the owning actor's constructor: the body the drive pushes and its network physics component is for, in place of the actor's root. */
	void SetDrivenBody(UPrimitiveComponent* InDrivenBody)
	{
		DrivenBody = InDrivenBody;
	}

	/** Plants importance: the inputs and states this drive builds on a server frame the period divides are flagged important; 0 flags none. */
	void SetImportantFramePeriod(int32 Period);

	/** Null for a drive that was built without one and has not added one. */
	UNetworkPhysicsComponent* GetNetworkPhysicsComponent() const
	{
		return NetworkPhysicsComponent;
	}

	/** Adds a network physics component the way a consumer does at runtime: a new object with a stable name, net addressable, replicated, registered; bRegisterDataFirst registers the data of InModel before the component registers. */
	void AddNetworkPhysicsComponent(bool bRegisterDataFirst, ENetPhysPawnModel InModel);

	/** Registers the input and state types of one data model with the network physics component. */
	void RegisterDataHistory(ENetPhysPawnModel InModel);

	/** Registers the second pair of legacy types: a registration with other types than the first. */
	void RegisterOtherLegacyData();

	/** Registers the pawn's data types of one model on any network physics component, with no consumer: for a component that has no drive. */
	static void RegisterDataWithoutConsumer(UNetworkPhysicsComponent& Component, ENetPhysPawnModel InModel);

	/** A fault a case plants: the drive writes its game thread input on every machine, whoever controls the actor. */
	void SetFeedsInputOnEveryRole(bool bInFeedsInputOnEveryRole)
	{
		bFeedsInputOnEveryRole = bInFeedsInputOnEveryRole;
	}

	/** A fault a case plants: the physics thread half takes the game thread's input in a resimulated step too. */
	void SetReadsInputInResim(bool bInReadsInputInResim);

	/** What the validation of a received input does on this machine: logs a row on the legacy model, and clamps each axis of the move to ClampLimit when that is above 0. */
	void SetValidation(bool bLogLegacyValidation, float ClampLimit);

	/** Called before the drive initializes: its payload registration then names a game thread half of the consumer too. */
	void SetRegistersExternalHandler(bool bInRegistersExternalHandler)
	{
		bRegistersExternalHandler = bInRegistersExternalHandler;
	}

	/** The next input the drive builds is stamped NumFrames server frames ahead of its step. */
	void StampNextInputAhead(int32 NumFrames);

	/** Whether a legacy state the drive builds is compared by its charge when a server state arrives for its frame; off, the engine's answer stands: equal. */
	void SetStateComparesCharge(bool bInStateComparesCharge);

	/** True while the drive feeds its move input to the physics thread: its network physics component is locally controlled or, without one, its pawn is. */
	bool IsFeedingInput() const;

	/** Counts a callback that reached a data struct after the drive uninitialized. */
	void CountCallbackAfterShutdown() const;

	/** Only for the data structs, on the physics thread. */
	FNetPhysTestDriveAsync* GetAsync() const
	{
		return Async;
	}

private:
	/** The callback log and the payload consumer exist from the first registration or from the initialization, whichever comes first. */
	TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> GetOrCreateCallbackLog();

	UPROPERTY()
	TObjectPtr<UNetworkPhysicsComponent> NetworkPhysicsComponent;

	/** Null: the root of the owning actor. */
	UPROPERTY()
	TObjectPtr<UPrimitiveComponent> DrivenBody;

	FNetPhysTestDriveAsync* Async = nullptr;
	TSharedPtr<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> CallbackLog;
	/** The consumer of the payload model; the network physics component holds it by raw pointer, so it lives as long as the log does. */
	TSharedPtr<FNetPhysTestDrivePayloadHandler, ESPMode::ThreadSafe> PayloadHandler;
	FVector2D MoveInput = FVector2D::ZeroVector;
	ENetPhysPawnModel Model = ENetPhysPawnModel::Legacy;
	ENetPhysDriveRegistration Registration = ENetPhysDriveRegistration::AtInitialize;
	bool bAddComponentAtInitialize = false;
	bool bHasRegisteredAtRegister = false;
	bool bHasFedInput = false;
	bool bFeedsInputOnEveryRole = false;
	/** The game thread half of the payload consumer, made when a registration names it. */
	TSharedPtr<FNetPhysTestDrivePayloadExternalHandler, ESPMode::ThreadSafe> PayloadExternalHandler;
	bool bRegistersExternalHandler = false;
};

/** What a pawn is told when it spawns and applies on every machine when it begins play. */
USTRUCT()
struct FNetPhysTestPawnSetup
{
	GENERATED_BODY()

	/** True: the three flags below replace what the network physics component took from the console variables when it was constructed. */
	UPROPERTY()
	bool bSetCompareFlags = false;

	UPROPERTY()
	bool bCompareInput = false;

	UPROPERTY()
	bool bCompareState = false;

	UPROPERTY()
	bool bCompareStateIncludeSimProxies = false;

	/** True: the pawn replicates its movement with two decimals and short rotation components, the levels per-step quantization takes hold of. */
	UPROPERTY()
	bool bRaiseQuantization = false;
};

/** A replicated pawn whose root is one simulated box in Resimulation mode, driven by UNetPhysTestDriveComponent. */
UCLASS(NotPlaceable, Transient)
class NETPHYSICSTESTKIT_API ANetPhysTestPawn : public APawn
{
	GENERATED_BODY()

public:
	ANetPhysTestPawn(const FObjectInitializer& ObjectInitializer = FObjectInitializer::Get());

	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	virtual void BeginPlay() override;

	UBoxComponent* GetBox() const
	{
		return Box;
	}

	UNetPhysTestDriveComponent* GetDrive() const
	{
		return Drive;
	}

	static constexpr float HalfExtent = 50.0f;
	static constexpr float MassKg = 100.0f;

	UPROPERTY(Replicated)
	FNetPhysTestPawnSetup Setup;

private:
	UPROPERTY()
	TObjectPtr<UBoxComponent> Box;

	UPROPERTY()
	TObjectPtr<UNetPhysTestDriveComponent> Drive;
};

/** The game thread's input to the drive's physics thread half. */
struct FNetPhysTestDriveAsyncInput : public Chaos::FSimCallbackInput
{
	FVector2f Move = FVector2f::ZeroVector;
	bool bIsLocallyControlled = false;

	void Reset()
	{
		Move = FVector2f::ZeroVector;
		bIsLocallyControlled = false;
	}
};

/** The physics thread half of the drive: holds the move and the charge the step simulates with. */
class FNetPhysTestDriveAsync : public Chaos::TSimCallbackObject<FNetPhysTestDriveAsyncInput, Chaos::FSimCallbackNoOutput, (Chaos::ESimCallbackOptions::Presimulate | Chaos::ESimCallbackOptions::Rewind)>
{
public:
	FNetPhysTestDriveAsync(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog, Chaos::FConstPhysicsObjectHandle InPhysicsObject);

	virtual FName GetFNameForStatId() const override;
	virtual void ProcessInputs_Internal(int32 PhysicsStep) override;
	virtual void FirstPreResimStep_Internal(int32 PhysicsStep) override;

	/** Appends one row for the step the solver is on; DataServerFrame is the stamp of the data the callback was given, INDEX_NONE without data. */
	void LogCallback(ENetPhysPawnCallback Kind, uint8 Flags, float Value, int32 DataServerFrame = INDEX_NONE, const FNetPhysPawnDataMarks& Marks = FNetPhysPawnDataMarks());

	/** The log the drive, its data structs and its consumers share. */
	FNetPhysPawnCallbackLog& GetLog() const
	{
		return CallbackLog.Get();
	}

	FVector2f Move = FVector2f::ZeroVector;
	float Charge = 0.0f;
	/** A planted fault: a resimulated step takes the game thread's input as a forward step does. */
	std::atomic<bool> bReadsInputInResim{ false };
	/** Planted importance: data built on a server frame this divides is flagged important; 0 flags none. */
	std::atomic<int32> ImportantFramePeriod{ 0 };

	/** Force per unit of move input, as an acceleration in cm/s^2, and the charge a full second of driving builds up. */
	static constexpr float DriveAcceleration = 2000.0f;
	static constexpr float MaxCharge = 30.0f;

private:
	virtual void OnPreSimulate_Internal() override;

	const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe> CallbackLog;
	Chaos::FConstPhysicsObjectHandle PhysicsObject;
	int32 NumResims = 0;
};
